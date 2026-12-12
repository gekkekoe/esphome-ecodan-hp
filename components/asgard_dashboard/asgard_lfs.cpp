#include "asgard_lfs.h"
#include "asgard_dashboard.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "esphome/core/defines.h"
#include "freertos/task.h"
#include <esp_littlefs.h>
#include <esp_system.h>
#include <cerrno>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#if defined(USE_ESP32) && defined(USE_OTA_ROLLBACK)
#include <esp_ota_ops.h>
#endif

namespace esphome {
namespace asgard_dashboard {

static const char* const TAG_LFS = "ecodan.trace";


// ── Low-level helpers ─────────────────────────────────────────────────────────

namespace lfs_helper {

bool write_file(const char* path, const void* data, size_t size) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    bool ok = (fwrite(data, 1, size, f) == size);
    fclose(f);
    return ok;
}

bool read_file(const char* path, void* data, size_t size) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    bool ok = (fread(data, 1, size, f) == size);
    fclose(f);
    return ok;
}

bool append_file(const char* path, const void* data, size_t size) {
    FILE* f = fopen(path, "ab");
    if (!f) return false;
    bool ok = (fwrite(data, 1, size, f) == size);
    fclose(f);
    return ok;
}

bool update_header(const char* path, const void* header, size_t header_size) {
    FILE* f = fopen(path, "r+b");
    if (!f) return false;
    bool ok = (fwrite(header, header_size, 1, f) == 1);
    fclose(f);
    return ok;
}

bool write_circular(const char* path, size_t offset, size_t max_records,
                    size_t record_size, size_t write_pos,
                    const void* data, size_t count) {
    if (count == 0) return true;

    FILE* f = fopen(path, "r+b");
    if (!f) return false;

    const size_t space_to_end = max_records - write_pos;
    fseek(f, offset + write_pos * record_size, SEEK_SET);

    bool ok;
    if (count <= space_to_end) {
        ok = (fwrite(data, record_size, count, f) == count);
    } else {
        ok = (fwrite(data, record_size, space_to_end, f) == space_to_end);
        if (ok) {
            fseek(f, offset, SEEK_SET);
            ok = (fwrite(static_cast<const uint8_t*>(data) + space_to_end * record_size,
                         record_size, count - space_to_end, f) == count - space_to_end);
        }
    }
    fclose(f);
    return ok;
}

bool init_circular_file(const char* path, uint16_t record_size, uint32_t target_max,
                        size_t& max_out, size_t& head_out, size_t& count_out) {
    // Attempt to restore from an existing valid file
    CircularFileHeader hdr{};
    if (read_file(path, &hdr, sizeof(hdr)) &&
        hdr.magic       == HISTORY_MAGIC &&
        (hdr.version == HISTORY_VERSION || hdr.version == 1) &&
        hdr.record_size == record_size   &&
        hdr.max_records > 0 && hdr.max_records <= target_max) {
        const uint32_t max_records = hdr.max_records;
        head_out  = hdr.head % max_records;
        count_out = std::min((size_t)hdr.count, (size_t)max_records);
        max_out   = max_records;
        ESP_LOGI(TAG_LFS, "LFS: %s restored (max=%lu, head=%zu, count=%zu)",
                 path, (unsigned long)max_records, head_out, count_out);
        return true;
    }

    ESP_LOGW(TAG_LFS, "LFS: %s missing or stale — (re)creating", path);

    FILE* f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG_LFS, "LFS: failed to create %s", path);
        head_out = count_out = 0;
        return false;
    }

    hdr = {};
    hdr.magic       = HISTORY_MAGIC;
    hdr.version     = HISTORY_VERSION;
    hdr.record_size = record_size;
    hdr.max_records = target_max;
    fwrite(&hdr, sizeof(hdr), 1, f);

    // Zero-fill all record slots in batches to reduce fwrite call count.
    // Yield to watchdog roughly every 1000 records.
    constexpr size_t FILL_BATCH = 64;
    std::vector<uint8_t> empty(record_size * FILL_BATCH, 0);
    uint32_t remaining = target_max;
    uint32_t written   = 0;
    uint32_t next_yield = 1000; // Setup yield threshold

    while (remaining > 0) {
        uint32_t chunk = std::min((uint32_t)FILL_BATCH, remaining);
        fwrite(empty.data(), record_size, chunk, f);
        remaining -= chunk;
        written   += chunk;
        
        if (written >= next_yield) {
            vTaskDelay(pdMS_TO_TICKS(10));
            next_yield += 1000;
        }
    }
    fclose(f);

    max_out   = target_max;
    head_out  = count_out = 0;
    return false; // new file, not restored
}

// Re-sync head/count with the data area; see the declaration in asgard_lfs.h.
void repair_head(const char* path, size_t max_records,
                 size_t& head, size_t& count) {
    FILE* f = fopen(path, "rb");
    if (!f) return;

    auto ts_at = [&](size_t idx) -> uint32_t {
        uint32_t ts = 0;
        if (fseek(f, (long)(LFS_DATA_OFFSET + idx * sizeof(MinuteRecord)), SEEK_SET) != 0) return 0;
        if (fread(&ts, sizeof(ts), 1, f) != 1) return 0;
        return ts;
    };

    // What the bookmark believes is newest, and the newest record inside the
    // window the bookmark can have missed.
    const uint32_t newest_per_header = ts_at((head + max_records - 1) % max_records);
    uint32_t best_ts = 0;
    size_t   best    = 0;
    bool     found   = false;
    for (size_t j = 0; j < LFS_HEAD_REPAIR_SCAN; j++) {
        const size_t idx = (head + j) % max_records;
        const uint32_t ts = ts_at(idx);
        if (ts > best_ts) { best_ts = ts; best = idx; found = true; }
    }
    fclose(f);

    if (!found || best_ts <= newest_per_header) return;
    const size_t advance = (best + max_records - head) % max_records + 1;
    if (advance >= LFS_HEAD_REPAIR_SCAN) return;

    head = (best + 1) % max_records;
    if (count < max_records) {
        count += advance;
        if (count > max_records) count = max_records;
    }
    ESP_LOGI(TAG_LFS, "LFS: %s bookmark was %zu record(s) stale, head corrected", path, advance);
}

// errno is only valid right after the failing call.
static void log_fs_failure(const char* step, const char* path, int code) {
    ESP_LOGE(TAG_LFS, "LFS: minute-ring %s failed on %s — %s (errno %d), result %d",
             step, path, strerror(errno), errno, code);
}

int migrate_v1_to_v2(const char* path, uint16_t record_size, uint32_t target_max) {
    const std::string bak_path = std::string(path) + LFS_MINUTES_BAK_SUFFIX;
    const uint32_t t0 = millis();

    CircularFileHeader old_hdr{};
    if (!read_file(path, &old_hdr, sizeof(old_hdr)) ||
        old_hdr.magic != HISTORY_MAGIC || old_hdr.record_size != record_size) {
        ESP_LOGW(TAG_LFS, "LFS: %s is not a readable minute ring (magic=0x%08lx, record_size=%u) — nothing to migrate",
                 path, (unsigned long)old_hdr.magic, (unsigned)old_hdr.record_size);
        return 0;
    }
    if (old_hdr.version == HISTORY_VERSION && old_hdr.max_records >= target_max) {
        // Already grown; a leftover copy here is only wasted space.
        if (remove(bak_path.c_str()) == 0)
            ESP_LOGI(TAG_LFS, "LFS: reclaimed %s left behind by an interrupted migration", bak_path.c_str());
        return 1;
    }
    if (old_hdr.version != 1 || old_hdr.max_records == 0 || old_hdr.max_records >= target_max) {
        ESP_LOGE(TAG_LFS, "LFS: %s is version %u with %lu slots — not a growable v1 ring, left untouched",
                 path, (unsigned)old_hdr.version, (unsigned long)old_hdr.max_records);
        return -1;
    }
    ESP_LOGI(TAG_LFS, "LFS: growing the minute ring %lu → %lu records (%lu stored)",
             (unsigned long)old_hdr.max_records, (unsigned long)target_max, (unsigned long)old_hdr.count);

    // A leftover copy means the previous attempt died before its seal.
    CircularFileHeader bak_hdr{};
    if (read_file(bak_path.c_str(), &bak_hdr, sizeof(bak_hdr))) {
        ESP_LOGW(TAG_LFS, "LFS: resuming an interrupted migration from %s (%lu records)",
                 bak_path.c_str(), (unsigned long)bak_hdr.count);
        remove(path);
        if (rename(bak_path.c_str(), path) != 0) {
            log_fs_failure("restore", bak_path.c_str(), -7);
            return -7;
        }
        old_hdr = bak_hdr;
    }

    size_t head  = old_hdr.head % old_hdr.max_records;
    size_t count = std::min((size_t)old_hdr.count, (size_t)old_hdr.max_records);
    repair_head(path, old_hdr.max_records, head, count);

    size_t total_bytes = 0, used_bytes = 0;
    if (esp_littlefs_info("history", &total_bytes, &used_bytes) != ESP_OK ||
        total_bytes - used_bytes < LFS_DATA_OFFSET + (size_t)target_max * record_size) {
        ESP_LOGW(TAG_LFS, "LFS: no room for %lu minute records — free %d of %lu, keeping the %lu-record ring",
                 (unsigned long)target_max,
                 (int)(total_bytes > used_bytes ? total_bytes - used_bytes : 0),
                 (unsigned long)total_bytes, (unsigned long)old_hdr.max_records);
        return -2;
    }

    if (rename(path, bak_path.c_str()) != 0) {
        log_fs_failure("rename", path, -3);
        return -3;
    }

    int res = -6;
    bool ok = false;
    FILE* out = fopen(path, "wb");
    if (!out) {
        log_fs_failure("create", path, -6);
    } else {
        CircularFileHeader nhdr{};
        nhdr.magic       = HISTORY_MAGIC;
        nhdr.version     = HISTORY_VERSION;
        nhdr.record_size = record_size;
        nhdr.max_records = target_max;
        ok = fwrite(&nhdr, sizeof(nhdr), 1, out) == 1;
        if (!ok) log_fs_failure("header write", path, -6);
        fclose(out);
    }

    size_t copied = 0;
    if (ok) {
        res = -4;
        FILE* in = fopen(bak_path.c_str(), "rb");
        out = fopen(path, "r+b");
        if (!in || !out) {
            log_fs_failure("open for copy", in ? path : bak_path.c_str(), -4);
            ok = false;
        } else {
            const uint32_t old_max = old_hdr.max_records;
            const size_t oldest = (head + old_max - count) % old_max;
            const size_t run1   = std::min(count, (size_t)old_max - oldest);
            const size_t CHUNK  = 128;
            std::vector<uint8_t> buf(CHUNK * record_size);
            auto copy_run = [&](size_t src_pos, size_t n) -> bool {
                while (n > 0) {
                    const size_t chunk = std::min(n, CHUNK);
                    if (fseek(in,  (long)(LFS_DATA_OFFSET + src_pos * record_size), SEEK_SET) != 0 ||
                        fread(buf.data(), record_size, chunk, in) != chunk ||
                        fseek(out, (long)(LFS_DATA_OFFSET + copied * record_size), SEEK_SET) != 0 ||
                        fwrite(buf.data(), record_size, chunk, out) != chunk) {
                        return false;
                    }
                    copied += chunk; src_pos += chunk; n -= chunk;
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
                return true;
            };
            ok = copy_run(oldest, run1) && copy_run(0, count - run1);
            if (!ok)
                ESP_LOGE(TAG_LFS, "LFS: minute-ring copy stopped after %zu of %zu records", copied, count);

            // Batched zero writes: littlefs fills a past-EOF gap one byte per write.
            if (ok) {
                std::vector<uint8_t> zeros(LFS_GROW_BATCH * record_size, 0);
                size_t remaining = target_max - copied;
                // Seek explicitly: without a carry-over the handle is still at offset 0.
                ok = fseek(out, (long)(LFS_DATA_OFFSET + copied * record_size), SEEK_SET) == 0;
                if (!ok) log_fs_failure("seek for grow", path, -4);
                while (ok && remaining > 0) {
                    const size_t chunk = std::min(remaining, LFS_GROW_BATCH);
                    if (fwrite(zeros.data(), record_size, chunk, out) != chunk) {
                        log_fs_failure("grow", path, -4);
                        ok = false;
                    }
                    remaining -= chunk;
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
            }
            if (ok) fflush(out);
            fclose(in);
            fclose(out);
        }
    }
    if (!ok) {
        remove(path);
        if (rename(bak_path.c_str(), path) != 0)
            log_fs_failure("restore after failure", bak_path.c_str(), res);
        ESP_LOGE(TAG_LFS, "LFS: minute-ring migration failed (result %d) — old ring restored", res);
        return res;
    }

    CircularFileHeader hdr{};
    bool sealed = read_file(path, &hdr, sizeof(hdr)) && hdr.magic == HISTORY_MAGIC;
    if (sealed) {
        hdr.head  = (uint32_t)count;
        hdr.count = (uint32_t)count;
        sealed    = update_header(path, &hdr, sizeof(hdr));
    }
    if (!sealed) {
        remove(path);
        if (rename(bak_path.c_str(), path) != 0)
            log_fs_failure("restore after seal failure", bak_path.c_str(), -5);
        ESP_LOGE(TAG_LFS, "LFS: minute-ring seal failed — old ring restored");
        return -5;
    }
    remove(bak_path.c_str());
    ESP_LOGI(TAG_LFS, "LFS: minute ring grew %lu → %lu records (%zu carried over) in %lu ms",
             (unsigned long)old_hdr.max_records, (unsigned long)target_max, count,
             (unsigned long)(millis() - t0));
    return 3;
}

} // namespace lfs_helper

static void log_ota_boot_state();

// ── LittleFS mount + file initialisation ─────────────────────────────────────
void EcodanDashboard::setup_lfs() {
    // Check if LFS partition exists
    const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "history");
    
    if (part == nullptr) {
        ESP_LOGE(TAG_LFS, "Partition 'history' NOT FOUND in partition table!");
        ESP_LOGE(TAG_LFS, "LFS is disabled. Please flash the device via USB to update the partition table.");
        return;
    }

    esp_vfs_littlefs_conf_t conf = {
        .base_path             = "/lfs",
        .partition_label       = "history",
        .format_if_mount_failed = true,
        .dont_mount            = false,
    };
    
    if (esp_vfs_littlefs_register(&conf) != ESP_OK) {
        ESP_LOGE(TAG_LFS, "LittleFS mount failed — history disabled");
        return;  // lfs_mounted_ stays false
    }
    this->lfs_mounted_ = true;

    lfs_helper::init_circular_file(LFS_MINUTES_PATH, sizeof(MinuteRecord),
                                   MAX_MINUTES, history_max_, history_head_, history_count_);

    // The head/count bookmark is written at most once an hour (see the flush
    // task), so records flushed after it are newer than it knows. Find the real
    // head before anything reads or writes: resuming at the bookmark would
    // overwrite the newest records of the last hour instead of the oldest.
    lfs_helper::repair_head(LFS_MINUTES_PATH, history_max_, history_head_, history_count_);

    lfs_helper::init_circular_file(LFS_DAILY_PATH, sizeof(DailyPerfRecord),
                                   MAX_DAILY, daily_max_, daily_head_, daily_count_);
    lfs_helper::repair_head(LFS_DAILY_PATH, daily_max_, daily_head_, daily_count_);

    // Deferred to lfs_task_: an upgrade must never roll back over the growth.
    this->lfs_boot_ms_ = millis();
    this->lfs_deferred_pending_ = true;

    if (history_max_ < MAX_MINUTES)
        ESP_LOGI(TAG_LFS, "LFS: minute ring is still %zu of %zu records — it grows %lu s after boot",
                 history_max_, MAX_MINUTES, (unsigned long)(LFS_GROW_AFTER_MS / 1000));

    log_ota_boot_state();
}

// OTA image state at boot, so a rollback can be read from the log.
static void log_ota_boot_state() {
#if defined(USE_ESP32) && defined(USE_OTA_ROLLBACK)
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running == nullptr) return;
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err != ESP_OK) {
        ESP_LOGI(TAG_LFS, "Boot: running '%s', no OTA image state (%s) — nothing pending, no rollback armed",
                 running->label, esp_err_to_name(err));
        return;
    }
    const char* name = "unknown";
    switch (state) {
        case ESP_OTA_IMG_NEW:            name = "new"; break;
        case ESP_OTA_IMG_PENDING_VERIFY: name = "pending verify"; break;
        case ESP_OTA_IMG_VALID:          name = "confirmed"; break;
        case ESP_OTA_IMG_INVALID:        name = "invalid"; break;
        case ESP_OTA_IMG_ABORTED:        name = "aborted by the bootloader after a failed first boot"; break;
        case ESP_OTA_IMG_UNDEFINED:      name = "undefined (rollback not armed)"; break;
    }
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
    ESP_LOGI(TAG_LFS, "Boot: running '%s', next OTA slot '%s', image %s%s",
             running->label, next ? next->label : "none", name,
             state == ESP_OTA_IMG_PENDING_VERIFY
                 ? " — any reboot now rolls back to the previous image until the boot is confirmed" : "");
#else
    ESP_LOGI(TAG_LFS, "Boot: this build has no OTA rollback to wait for");
#endif
}

// ── Work deferred out of setup() (see setup_lfs) ─────────────────────────────
// Runs on lfs_task_, which is not on the task watchdog.
void EcodanDashboard::run_deferred_lfs_work_() {
    if (!this->lfs_deferred_pending_) return;
    if (millis() - this->lfs_boot_ms_ < LFS_GROW_AFTER_MS) return;

    if (!this->lfs_hourly_reclaimed_) {
        this->lfs_hourly_reclaimed_ = true;
        if (remove("/lfs/history_hour.bin") == 0)
            ESP_LOGI(TAG_LFS, "LFS: reclaimed the retired hourly archive");
    }

    const uint32_t t0 = millis();
    const uint32_t heap_before = esp_get_free_heap_size();
    const int res = lfs_helper::migrate_v1_to_v2(LFS_MINUTES_PATH, sizeof(MinuteRecord), MAX_MINUTES);

    if (res == 2 || res == 3) {
        // Adopt the geometry under the append mutex; RAM-buffered records ride on the end.
        CircularFileHeader hdr{};
        if (!lfs_helper::read_file(LFS_MINUTES_PATH, &hdr, sizeof(hdr))) {
            ESP_LOGE(TAG_LFS, "LFS: ring grew but its header cannot be read — geometry still the old one, retrying");
        } else if (this->history_mutex_ == NULL ||
                   xSemaphoreTake(this->history_mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
            ESP_LOGE(TAG_LFS, "LFS: history_mutex_ busy while adopting the grown ring — retrying");
        } else {
            const size_t buffered = this->lfs_write_buf_count_;
            this->history_max_   = hdr.max_records;
            this->history_head_  = (hdr.head + buffered) % this->history_max_;
            this->history_count_ = std::min((size_t)hdr.count + buffered, this->history_max_);
            xSemaphoreGive(this->history_mutex_);
            this->lfs_deferred_pending_ = false;
            ESP_LOGI(TAG_LFS, "LFS: %lu days of minute history active (%zu records, head=%zu) — %lu ms, heap %lu → %lu",
                     (unsigned long)(this->history_max_ / 1440), this->history_count_, this->history_head_,
                     (unsigned long)(millis() - t0), (unsigned long)heap_before,
                     (unsigned long)esp_get_free_heap_size());
        }
        // The file has grown, so keep retrying until the RAM geometry matches it.
        return;
    } else if (res == 0 || res == 1) {
        this->lfs_deferred_pending_ = false;   // nothing to do, or already grown
        return;
    } else if (res == -1) {
        this->lfs_deferred_pending_ = false;   // not a v1 ring; retrying cannot change that
        ESP_LOGE(TAG_LFS, "LFS: minute history stays at %zu records — the 30-day archive is NOT active",
                 this->history_max_);
        return;
    }

    // Usually transient: retry a few times, then give up once.
    if (++this->lfs_grow_attempts_ >= LFS_GROW_MAX_ATTEMPTS) {
        this->lfs_deferred_pending_ = false;
        ESP_LOGE(TAG_LFS, "LFS: minute-ring growth abandoned after %u attempts (last result %d) — history stays at %zu records",
                 (unsigned)this->lfs_grow_attempts_, res, this->history_max_);
    } else {
        ESP_LOGW(TAG_LFS, "LFS: minute-ring growth deferred again (result %d, attempt %u of %u)",
                 res, (unsigned)this->lfs_grow_attempts_, (unsigned)LFS_GROW_MAX_ATTEMPTS);
    }
}

// ── History flush task (minute records) ──────────────────────────────────────

void EcodanDashboard::lfs_task_(void* arg) {
    auto* self = static_cast<EcodanDashboard*>(arg);

    // Allocated once on the heap — keeps it off the task stack for every iteration.
    auto local_snap = std::make_unique<MinuteRecord[]>(LFS_FLUSH_COUNT);

    while (true) {
        // 2 s wait so the deferred boot work can run between flushes.
        if (xSemaphoreTake(self->lfs_trigger_, pdMS_TO_TICKS(2000)) != pdTRUE) {
            self->run_deferred_lfs_work_();
            continue;
        }

        // Snapshot the flush parameters under history_mutex_ to avoid a race
        // with record_history_() on the main task: it updates these shared fields
        // every LFS_FLUSH_COUNT minutes, potentially before we finish the write.
        size_t pos   = 0;
        size_t count = 0;
        if (self->history_mutex_ != NULL &&
            xSemaphoreTake(self->history_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            pos   = self->lfs_flush_write_pos_;
            count = self->lfs_flush_snap_count_;
            if (count > 0)
                memcpy(local_snap.get(), self->lfs_flush_snap_, count * sizeof(MinuteRecord));
            xSemaphoreGive(self->history_mutex_);
        } else {
            ESP_LOGW(TAG_LFS, "lfs_task_: failed to acquire history_mutex_, skipping flush");
            continue;
        }

        FILE* f = fopen(LFS_MINUTES_PATH, "r+b");
        if (!f) continue;

        const size_t space_to_end  = self->history_max_ - pos;

        if (count > 0) {
            fseek(f, LFS_DATA_OFFSET + pos * sizeof(MinuteRecord), SEEK_SET);
            if (count <= space_to_end) {
                fwrite(local_snap.get(), sizeof(MinuteRecord), count, f);
            } else {
                fwrite(local_snap.get(), sizeof(MinuteRecord), space_to_end, f);
                fseek(f, LFS_DATA_OFFSET, SEEK_SET);
                fwrite(local_snap.get() + space_to_end,
                       sizeof(MinuteRecord), count - space_to_end, f);
            }
        }

        // Persist the head/count bookmark, but at most once per interval
        const uint32_t now_ms = millis();
        if (now_ms - self->last_header_persist_ms_ < LFS_HEADER_PERSIST_MS) {
            fclose(f);
            continue;
        }
        size_t cur_head = 0, cur_count = 0;
        if (self->history_mutex_ == NULL ||
            xSemaphoreTake(self->history_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
            // Never persist a zeroed bookmark, and take the write again next
            // flush rather than store a head that was never read.
            fclose(f);
            continue;
        }
        cur_head  = self->history_head_;
        cur_count = self->history_count_;
        xSemaphoreGive(self->history_mutex_);
        CircularFileHeader hdr{};
        fseek(f, 0, SEEK_SET);
        if (fread(&hdr, sizeof(hdr), 1, f) == 1) {
            hdr.head  = cur_head;
            hdr.count = cur_count;
            fseek(f, 0, SEEK_SET);
            if (fwrite(&hdr, sizeof(hdr), 1, f) == 1) self->last_header_persist_ms_ = now_ms;
        }
        fclose(f);
    }
}


} // namespace asgard_dashboard
} // namespace esphome
