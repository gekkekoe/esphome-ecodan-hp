#include "asgard_lfs.h"
#include "asgard_dashboard.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "esphome/core/defines.h"
#include "freertos/task.h"
#include <esp_flash.h>
#include <esp_littlefs.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <cerrno>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sys/stat.h>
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
        hdr.max_records > 0) {
        const uint32_t max_records = hdr.max_records;
        head_out  = hdr.head % max_records;
        count_out = std::min((size_t)hdr.count, (size_t)max_records);
        max_out   = max_records;
        // A ring this build cannot fill still holds every record it has: run it at its own size.
        ESP_LOGI(TAG_LFS, "LFS: %s restored (max=%lu, head=%zu, count=%zu)%s",
                 path, (unsigned long)max_records, head_out, count_out,
                 max_records > target_max ? " — larger than this build asks for, kept as it is" : "");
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
void repair_head(const char* path, size_t max_records, size_t record_size,
                 size_t& head, size_t& count) {
    FILE* f = fopen(path, "rb");
    if (!f) return;

    auto ts_at = [&](size_t idx) -> uint32_t {
        uint32_t ts = 0;
        if (fseek(f, (long)(LFS_DATA_OFFSET + idx * record_size), SEEK_SET) != 0) return 0;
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

void repair_daily_ring(const char* path, size_t max_records, size_t& head, size_t& count) {
    if (max_records == 0) return;
    FILE* f = fopen(path, "r+b");
    if (!f) return;

    std::vector<DailyPerfRecord> all(max_records);
    fseek(f, LFS_DATA_OFFSET, SEEK_SET);
    const size_t read = fread(all.data(), sizeof(DailyPerfRecord), max_records, f);
    if (read == 0) { fclose(f); return; }

    // Only slots a day was written into count: a fresh ring is zero-filled.
    std::vector<DailyPerfRecord> keep;
    for (size_t i = 0; i < read; i++)
        if (all[i].day_ts != 0) keep.push_back(all[i]);
    std::sort(keep.begin(), keep.end(),
              [](const DailyPerfRecord& a, const DailyPerfRecord& b) { return a.day_ts < b.day_ts; });
    const size_t k = keep.size();

    bool laid_out = (k == count);
    for (size_t i = 1; laid_out && i <= k; i++) {   // i-th newest of both must agree
        const size_t slot = (head + max_records - i) % max_records;
        if (memcmp(&all[slot], &keep[k - i], sizeof(DailyPerfRecord)) != 0) laid_out = false;
    }
    if (laid_out) { fclose(f); return; }

    fseek(f, LFS_DATA_OFFSET, SEEK_SET);
    fwrite(keep.data(), sizeof(DailyPerfRecord), k, f);
    CircularFileHeader hdr{};
    fseek(f, 0, SEEK_SET);
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 && hdr.max_records > 0) {
        hdr.head  = (uint32_t)(k % hdr.max_records);
        hdr.count = (uint32_t)k;
        fseek(f, 0, SEEK_SET);
        fwrite(&hdr, sizeof(hdr), 1, f);
    }
    fclose(f);

    head  = k % max_records;
    count = k;
    ESP_LOGW(TAG_LFS, "LFS: %s held %zu dated day(s) among %zu slots - head and count re-anchored",
             path, k, max_records);
}

// ── Minute dump container: oldest-first records behind a ring header, stamped in reserved[] ──
void tag_minute_dump(CircularFileHeader& hdr) {
    uint32_t tag = MINUTE_DUMP_TAG;
    memcpy(hdr.reserved, &tag, sizeof(tag));
}

bool minute_dump_header_ok(const CircularFileHeader& hdr) {
    uint32_t tag = 0;
    memcpy(&tag, hdr.reserved, sizeof(tag));
    return tag == MINUTE_DUMP_TAG &&
           hdr.magic == HISTORY_MAGIC &&
           (hdr.version == HISTORY_VERSION || hdr.version == 1) &&
           hdr.record_size == sizeof(MinuteRecord) &&
           hdr.max_records > 0 && hdr.max_records <= MAX_MINUTES &&
           hdr.count > 0 && hdr.count <= hdr.max_records &&
           hdr.head == hdr.count;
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
    // A cut-off attempt leaves the records in the copy and only a header in the ring, so the
    // copy has to be looked at before anything decides the ring is already grown.
    CircularFileHeader bak_hdr{};
    if (read_file(bak_path.c_str(), &bak_hdr, sizeof(bak_hdr)) &&
        bak_hdr.magic == HISTORY_MAGIC && bak_hdr.record_size == record_size &&
        bak_hdr.max_records > 0 && bak_hdr.count > old_hdr.count) {
        ESP_LOGW(TAG_LFS, "LFS: resuming an interrupted migration from %s (%lu records)",
                 bak_path.c_str(), (unsigned long)bak_hdr.count);
        remove(path);
        if (rename(bak_path.c_str(), path) != 0) {
            log_fs_failure("restore", bak_path.c_str(), -7);
            return -7;
        }
        old_hdr = bak_hdr;
    } else if (remove(bak_path.c_str()) == 0) {
        ESP_LOGI(TAG_LFS, "LFS: reclaimed %s left behind by an interrupted migration", bak_path.c_str());
    }

    // Any smaller ring is growable, whichever version stamped it: a restore adopts the
    // geometry in force, which can be a small one.
    if (old_hdr.max_records == 0 || old_hdr.max_records >= target_max) {
        if (old_hdr.max_records >= target_max) return 1;
        ESP_LOGE(TAG_LFS, "LFS: %s is version %u with %lu slots — not a growable ring, left untouched",
                 path, (unsigned)old_hdr.version, (unsigned long)old_hdr.max_records);
        return -1;
    }
    ESP_LOGI(TAG_LFS, "LFS: growing the minute ring %lu → %lu records (%lu stored)",
             (unsigned long)old_hdr.max_records, (unsigned long)target_max, (unsigned long)old_hdr.count);

    size_t head  = old_hdr.head % old_hdr.max_records;
    size_t count = std::min((size_t)old_hdr.count, (size_t)old_hdr.max_records);
    repair_head(path, old_hdr.max_records, record_size, head, count);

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

// The table as it is in flash: without this a field report says nothing about why history is off.
static void log_partition_table() {
    ESP_LOGW(TAG_LFS, "LFS: partition table in flash:");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    while (it != nullptr) {
        const esp_partition_t* p = esp_partition_get(it);
        if (p != nullptr)
            ESP_LOGW(TAG_LFS, "LFS:   %-10s type %u subtype %u  0x%06lx + 0x%lu KB",
                     p->label, (unsigned)p->type, (unsigned)p->subtype,
                     (unsigned long)p->address, (unsigned long)(p->size / 1024));
        it = esp_partition_next(it);
    }
    esp_partition_iterator_release(it);
}

// An OTA never rewrites the table at 0x8000, so old-table devices still lack the row: claim the area the csv names.
static const esp_partition_t* claim_reserved_history(char* why, size_t n) {
    log_partition_table();

    uint32_t flash_size = 0, chip_size = 0;
    esp_flash_get_physical_size(nullptr, &chip_size);
    if (esp_flash_get_size(nullptr, &flash_size) != ESP_OK || flash_size <= LFS_RESERVED_OFFSET) {
        snprintf(why, n, "addressable %lu MB of a %lu MB chip, nothing above 0x%lx",
                 (unsigned long)(flash_size >> 20), (unsigned long)(chip_size >> 20),
                 (unsigned long)LFS_RESERVED_OFFSET);
        ESP_LOGE(TAG_LFS, "LFS: no history partition and %s — history stays off", why);
        return nullptr;
    }
    const uint32_t spare = flash_size - LFS_RESERVED_OFFSET;
    if (spare < LFS_RESERVED_MIN) {
        snprintf(why, n, "only %lu KB free above 0x%lx, needs %lu KB",
                 (unsigned long)(spare / 1024), (unsigned long)LFS_RESERVED_OFFSET,
                 (unsigned long)(LFS_RESERVED_MIN / 1024));
        ESP_LOGE(TAG_LFS, "LFS: %s — history stays off", why);
        return nullptr;
    }

    const esp_partition_t* reserved = nullptr;
    const esp_err_t err = esp_partition_register_external(nullptr, LFS_RESERVED_OFFSET,
                                std::min(LFS_RESERVED_SIZE, spare), "history",
                                ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, &reserved);
    if (err != ESP_OK || reserved == nullptr) {
        snprintf(why, n, "refused (%s): overlaps a partition", esp_err_to_name(err));
        ESP_LOGE(TAG_LFS, "LFS: 0x%lx could not be claimed for history — %s",
                 (unsigned long)LFS_RESERVED_OFFSET, esp_err_to_name(err));
        return nullptr;
    }
    ESP_LOGW(TAG_LFS, "LFS: history on the reserved area 0x%lx (%lu KB) — table has no history row, flash over USB to formalise it",
             (unsigned long)reserved->address, (unsigned long)(reserved->size / 1024));
    return reserved;
}

// Mount by handle: serves the table's row and a claimed area alike, label lookups still work.
static bool mount_history(const esp_partition_t* part) {
    esp_vfs_littlefs_conf_t conf = {
        .base_path              = "/lfs",
        .partition_label        = nullptr,
        .partition              = part,
        .format_if_mount_failed = true,   // a damaged filesystem is rewritten here
        .dont_mount             = false,
    };
    if (esp_vfs_littlefs_register(&conf) == ESP_OK) return true;
    ESP_LOGE(TAG_LFS, "LFS: no filesystem on %s at 0x%lx (%lu KB)", part->label,
             (unsigned long)part->address, (unsigned long)(part->size / 1024));
    return false;
}

// ── LittleFS mount + file initialisation ─────────────────────────────────────
void EcodanDashboard::setup_lfs() {
    esp_flash_get_size(nullptr, &this->lfs_flash_size_);
    esp_flash_get_physical_size(nullptr, &this->lfs_flash_chip_);

    const esp_partition_t* row = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "history");
    if (row != nullptr) {
        this->lfs_row_addr_ = row->address;
        this->lfs_row_size_ = row->size;
    }

    char why[64] = {};
    const esp_partition_t* part = row;
    bool claimed = false;
    if (part == nullptr) {
        ESP_LOGE(TAG_LFS, "Partition 'history' NOT FOUND in the table — claiming the reserved area instead");
        part    = claim_reserved_history(why, sizeof(why));
        claimed = part != nullptr;
    }

    const esp_partition_t* mounted = nullptr;
    // A row that will not mount even after formatting is the second case worth saving.
    if (part != nullptr && mount_history(part)) {
        mounted = part;
    } else if (!claimed) {
        why[0] = '\0';
        const esp_partition_t* reserved = claim_reserved_history(why, sizeof(why));
        if (reserved != nullptr && mount_history(reserved)) mounted = reserved;
    }

    if (mounted == nullptr) {
        if (row == nullptr)
            snprintf(this->lfs_reason_, sizeof(this->lfs_reason_),
                     "no history row in the partition table; reserved 0x%lx %s",
                     (unsigned long)LFS_RESERVED_OFFSET, why[0] ? why : "not attempted");
        else
            snprintf(this->lfs_reason_, sizeof(this->lfs_reason_),
                     "history row 0x%lx (%lu KB) will not mount, reserved 0x%lx %s",
                     (unsigned long)this->lfs_row_addr_, (unsigned long)(this->lfs_row_size_ / 1024),
                     (unsigned long)LFS_RESERVED_OFFSET, why[0] ? why : "not attempted");
        ESP_LOGE(TAG_LFS, "LFS disabled: %s", this->lfs_reason_);
        return;
    }
    this->lfs_mounted_   = true;
    this->lfs_used_addr_ = mounted->address;
    this->lfs_used_size_ = mounted->size;
    this->lfs_reserved_  = (mounted != row);
    snprintf(this->lfs_reason_, sizeof(this->lfs_reason_), "history on %s 0x%lx (%lu KB)",
             this->lfs_reserved_ ? "reserved area" : "table row",
             (unsigned long)mounted->address, (unsigned long)(mounted->size / 1024));

    // Only a power cut between the two renames of a restore leaves the predecessor behind.
    {
        struct stat st {};
        if (stat(LFS_MINUTES_OLD_PATH, &st) == 0) {
            if (stat(LFS_MINUTES_PATH, &st) != 0) {
                rename(LFS_MINUTES_OLD_PATH, LFS_MINUTES_PATH);
                ESP_LOGW(TAG_LFS, "LFS: a restore was interrupted — the previous ring is back");
            } else {
                remove(LFS_MINUTES_OLD_PATH);
                ESP_LOGW(TAG_LFS, "LFS: dropped the ring a finished restore left behind");
            }
        }
        // An upload cut off before its swap holds the blocks the ring growth asks for.
        if (remove(LFS_MINUTES_IMPORT_PATH) == 0)
            ESP_LOGW(TAG_LFS, "LFS: dropped a minute restore that never finished uploading");
    }

    lfs_helper::init_circular_file(LFS_MINUTES_PATH, sizeof(MinuteRecord),
                                   MAX_MINUTES, history_max_, history_head_, history_count_);

    // The head/count bookmark is written at most once an hour (see the flush
    // task), so records flushed after it are newer than it knows. Find the real
    // head before anything reads or writes: resuming at the bookmark would
    // overwrite the newest records of the last hour instead of the oldest.
    lfs_helper::repair_head(LFS_MINUTES_PATH, history_max_, sizeof(MinuteRecord),
                            history_head_, history_count_);

    lfs_helper::init_circular_file(LFS_DAILY_PATH, sizeof(DailyPerfRecord),
                                   MAX_DAILY, daily_max_, daily_head_, daily_count_);
    // repair_head strides by minute records: on 28-byte days it read floats as timestamps.
    lfs_helper::repair_daily_ring(LFS_DAILY_PATH, daily_max_, daily_head_, daily_count_);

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
    this->lfs_resizing_ = true;   // the ring is renamed away for as long as this runs
    const int res = lfs_helper::migrate_v1_to_v2(LFS_MINUTES_PATH, sizeof(MinuteRecord), MAX_MINUTES);
    this->lfs_resizing_ = false;

    if (res == 3) {
        // Adopt the geometry under the append mutex; RAM-buffered records ride on the end.
        CircularFileHeader hdr{};
        if (!lfs_helper::read_file(LFS_MINUTES_PATH, &hdr, sizeof(hdr))) {
            ESP_LOGE(TAG_LFS, "LFS: ring grew but its header cannot be read — geometry still the old one, retrying");
        } else if (this->history_mutex_ == NULL ||
                   xSemaphoreTake(this->history_mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
            ESP_LOGE(TAG_LFS, "LFS: history_mutex_ busy while adopting the grown ring — retrying");
        } else {
            // Records already snapshotted for the file belong at the sealed head too.
            const size_t buffered = this->lfs_write_buf_count_;
            const size_t snap     = this->lfs_flush_snap_count_;
            this->history_max_   = hdr.max_records;
            this->history_head_  = (hdr.head + snap + buffered) % this->history_max_;
            this->history_count_ = std::min((size_t)hdr.count + snap + buffered, this->history_max_);
            this->lfs_flush_write_pos_ = hdr.head % this->history_max_;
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

        // The ring's only writer carries out a requested restore.
        if (self->minute_import_.apply_requested) self->apply_minute_import_();

        // Snapshot the flush parameters under history_mutex_ to avoid a race
        // with record_history_() on the main task: it updates these shared fields
        // every LFS_FLUSH_COUNT minutes, potentially before we finish the write.
        size_t pos   = 0;
        size_t count = 0;
        uint32_t snap_gen = 0;
        if (self->history_mutex_ != NULL &&
            xSemaphoreTake(self->history_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            pos   = self->lfs_flush_write_pos_;
            count = self->lfs_flush_snap_count_;
            snap_gen = self->lfs_flush_gen_;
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

            // Landed, so no longer pending; a newer generation is a flush to come.
            if (xSemaphoreTake(self->history_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
                if (self->lfs_flush_gen_ == snap_gen) self->lfs_flush_snap_count_ = 0;
                xSemaphoreGive(self->history_mutex_);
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

// ── Minute-archive restore (POST /dashboard/import/minutes) ─────────────────
// Staged in a sibling file so a cut-off upload cannot touch the live ring.

void EcodanDashboard::feed_minute_import_(const uint8_t *data, size_t len, size_t index) {
    MinuteImport &imp = this->minute_import_;

    if (index == 0) {  // a fresh transfer drops whatever the last one left
        if (imp.staging != nullptr) { fclose(imp.staging); imp.staging = nullptr; }
        imp.failed = false;  imp.fail_msg = nullptr;
        imp.hdr = {};        imp.hdr_have = 0;
        imp.part_len = 0;    imp.batch_len = 0;
        imp.keep = imp.skip = imp.seen = imp.staged = 0;
        imp.active = false;
        imp.apply_requested = imp.apply_ok = false;
        imp.apply_written = 0; imp.apply_fail = nullptr;
        remove(LFS_MINUTES_IMPORT_PATH);
    }
    if (imp.failed) return;

    // 1. The container header decides what the body is.
    while (imp.hdr_have < sizeof(CircularFileHeader) && len > 0) {
        const size_t n = std::min(len, sizeof(CircularFileHeader) - imp.hdr_have);
        memcpy(reinterpret_cast<uint8_t *>(&imp.hdr) + imp.hdr_have, data, n);
        imp.hdr_have += n; data += n; len -= n;
        if (imp.hdr_have == sizeof(CircularFileHeader) && !begin_minute_import_()) return;
    }
    if (imp.failed || len == 0) return;

    // 2. The record stream. The framework hands over 1460-byte chunks, which end
    // mid-record, so the remainder rides over in part — and riding over means
    // those bytes are consumed, otherwise the next pass reads them a second time
    // and the stream gains a record per chunk.
    if (imp.part_len > 0) {
        const size_t n = std::min(len, sizeof(imp.part) - imp.part_len);
        memcpy(imp.part + imp.part_len, data, n);
        imp.part_len += n; data += n; len -= n;
        if (imp.part_len < sizeof(MinuteRecord)) return;  // next chunk completes it
        MinuteRecord rec;
        memcpy(&rec, imp.part, sizeof(rec));
        imp.part_len = 0;
        if (!stage_minute_record_(rec)) return;
    }
    while (len >= sizeof(MinuteRecord)) {
        MinuteRecord rec;
        memcpy(&rec, data, sizeof(rec));
        data += sizeof(MinuteRecord); len -= sizeof(MinuteRecord);
        if (!stage_minute_record_(rec)) return;
    }
    if (len > 0) { memcpy(imp.part, data, len); imp.part_len = len; }
}

// Header landed: validate it, size the transfer to the ring in force, open the
// staging file.
bool EcodanDashboard::begin_minute_import_() {
    MinuteImport &imp = this->minute_import_;
    auto refuse = [this](const char *why) -> bool {
        this->minute_import_.failed = true;
        this->minute_import_.fail_msg = why;
        this->minute_import_.active = false;
        ESP_LOGW(TAG_LFS, "minute restore: refused — %s", why);
        return false;
    };

    if (!this->lfs_mounted_)        return refuse(this->lfs_reason_);
    if (this->history_max_ == 0)    return refuse("the minute ring is not initialised");
    if (this->lfs_resizing_)        return refuse("the minute ring is being resized");
    if (!lfs_helper::minute_dump_header_ok(imp.hdr))
        return refuse("the file is not an Asgard minute backup");

    // A file from a bigger ring keeps its newest records.
    imp.keep = std::min((size_t)imp.hdr.count, this->history_max_);
    imp.skip = (size_t)imp.hdr.count - imp.keep;

    size_t total = 0, used = 0;
    if (esp_littlefs_info("history", &total, &used) == ESP_OK) {
        // The upload becomes the ring in place of the old one, so flash only has
        // to hold both archives during the swap — and a swap of two renamed files
        // costs no blocks at all.
        const size_t upload = imp.keep * sizeof(MinuteRecord);
        const size_t need = upload + 32 * 1024;
        ESP_LOGI(TAG_LFS, "minute restore: %zu KB free, %zu KB needed for the upload",
                 (total - used) / 1024, need / 1024);
        if (total - used < need) {
            ESP_LOGE(TAG_LFS, "minute restore: %zu KB free < %zu KB needed",
                     (total - used) / 1024, need / 1024);
            return refuse("not enough free history space");
        }
    } else {
        ESP_LOGW(TAG_LFS, "minute restore: free space unknown — attempting the upload anyway");
    }

    imp.batch.reset(new (std::nothrow) uint8_t[MINUTE_IMPORT_BATCH * sizeof(MinuteRecord)]);
    if (imp.batch == nullptr) return refuse("out of memory for the upload buffer");

    imp.staging = fopen(LFS_MINUTES_IMPORT_PATH, "wb");
    if (imp.staging == nullptr) {
        imp.batch.reset();
        return refuse("the staging file could not be created");
    }
    // The container header goes in as it arrived: the staging file is the upload,
    // record for record, so apply only has to rewrite that header and rename the
    // file into the ring's place.
    if (fwrite(&imp.hdr, sizeof(imp.hdr), 1, imp.staging) != 1) {
        fclose(imp.staging);
        imp.staging = nullptr;
        imp.batch.reset();
        return refuse("the staging file could not be written");
    }

    imp.active = true;
    ESP_LOGI(TAG_LFS, "minute restore: %lu records declared, %zu staged, %zu oldest do not fit",
             (unsigned long)imp.hdr.count, imp.keep, imp.skip);
    return true;
}

bool EcodanDashboard::flush_minute_batch_() {
    MinuteImport &imp = this->minute_import_;
    if (imp.batch_len == 0) return true;
    if (imp.staging == nullptr ||
        fwrite(imp.batch.get(), 1, imp.batch_len, imp.staging) != imp.batch_len) {
        imp.failed = true;
        imp.fail_msg = "the staged upload could not be written";
        ESP_LOGE(TAG_LFS, "minute restore: staging write failed at record %zu — %s (errno %d)",
                 imp.staged, strerror(errno), errno);
        return false;
    }
    imp.batch_len = 0;
    return true;
}

bool EcodanDashboard::stage_minute_record_(const MinuteRecord &rec) {
    MinuteImport &imp = this->minute_import_;
    imp.seen++;
    if (imp.seen > imp.skip + imp.keep) {
        imp.failed = true;
        imp.fail_msg = "the file holds more records than its header declares";
        return false;
    }
    if (imp.seen <= imp.skip) return true;  // oldest surplus, dropped on arrival

    memcpy(imp.batch.get() + imp.batch_len, &rec, sizeof(rec));
    imp.batch_len += sizeof(rec);
    imp.staged++;
    if (imp.batch_len == MINUTE_IMPORT_BATCH * sizeof(MinuteRecord) && !flush_minute_batch_())
        return false;
    return true;
}

// Give up on the transfer; the live ring was never touched.
void EcodanDashboard::abort_minute_import_() {
    MinuteImport &imp = this->minute_import_;
    if (imp.staging != nullptr) { fclose(imp.staging); imp.staging = nullptr; }
    imp.batch.reset();
    if (imp.active) remove(LFS_MINUTES_IMPORT_PATH);
    imp.active = false;
    imp.apply_requested = false;
}

// Replace the ring with the staged upload. history_mutex_ is held for the swap
// because the appends that move the head are gated on it.
void EcodanDashboard::apply_minute_import_() {
    MinuteImport &imp = this->minute_import_;
    imp.apply_requested = false;
    imp.apply_ok   = false;
    imp.apply_fail = nullptr;
    imp.apply_written = 0;

    const uint32_t t0 = millis();
    struct stat staged {};
    if (stat(LFS_MINUTES_IMPORT_PATH, &staged) != 0) {
        imp.apply_fail = "the staged upload is gone";
    } else if (this->history_mutex_ == NULL ||
               xSemaphoreTake(this->history_mutex_, pdMS_TO_TICKS(5000)) != pdTRUE) {
        imp.apply_fail = "the minute archive is busy";
    } else {
        if (imp.staged > this->history_max_) {
            imp.apply_fail = "the minute ring is smaller than the upload";
        } else {
            // The upload is copied into the ring file rather than written into
            // it: rewriting a few hundred kilobytes of the preallocated 30-day
            // ring fills that file's own metadata pair, and LittleFS answers
            // ENOSPC while the partition still has blocks to spare. The staged
            // file already holds every record oldest first, so it gets a ring
            // header and both files are renamed — the old ring only leaves the
            // partition once the restored one is where the ring belongs.
            bool ok = true;
            FILE *staging = fopen(LFS_MINUTES_IMPORT_PATH, "r+b");
            if (staging == nullptr) {
                ok = false;
            } else {
                CircularFileHeader hdr {};
                if (fread(&hdr, sizeof(hdr), 1, staging) != 1) {
                    fclose(staging);
                    ok = false;
                } else {
                    hdr.max_records = (uint32_t) this->history_max_;
                    hdr.head        = (uint32_t) imp.staged;  // oldest first: the
                    hdr.count       = (uint32_t) imp.staged;  // length is the head
                    memset(hdr.reserved, 0, sizeof(hdr.reserved));  // a ring, not a dump
                    fseek(staging, 0, SEEK_SET);
                    ok = (fwrite(&hdr, sizeof(hdr), 1, staging) == 1);
                    // A header that claims records the file does not hold is
                    // worse than a refused restore, so the write has to be real.
                    if (fflush(staging) != 0 || ferror(staging) != 0) ok = false;
                    if (fclose(staging) != 0) ok = false;
                }
            }

            if (ok && rename(LFS_MINUTES_PATH, LFS_MINUTES_OLD_PATH) != 0) {
                ESP_LOGE(TAG_LFS, "minute restore: the old ring could not be set aside — %s (errno %d)",
                         strerror(errno), errno);
                ok = false;
            }
            if (ok && rename(LFS_MINUTES_IMPORT_PATH, LFS_MINUTES_PATH) != 0) {
                ESP_LOGE(TAG_LFS, "minute restore: the restored archive could not take the ring's place — %s (errno %d)",
                         strerror(errno), errno);
                rename(LFS_MINUTES_OLD_PATH, LFS_MINUTES_PATH);  // back the way it was
                ok = false;
            }

            if (ok) {
                remove(LFS_MINUTES_OLD_PATH);  // best effort; what is left of a
                                               // cut-off swap is cleared at boot
                this->history_head_  = imp.staged % this->history_max_;
                this->history_count_ = imp.staged;
                this->lfs_write_buf_count_  = 0;  // pre-restore minutes are
                this->lfs_flush_snap_count_ = 0;  // history now
                this->lfs_flush_gen_++;
                this->last_header_persist_ms_ = millis();
                imp.apply_ok      = true;
                imp.apply_written = imp.staged;
                ESP_LOGI(TAG_LFS, "minute restore: ring replaced with %zu records (head=%zu) — %lu ms",
                         imp.staged, this->history_head_, (unsigned long)(millis() - t0));
            } else {
                size_t ftot = 0, fused = 0;
                esp_littlefs_info("history", &ftot, &fused);
                imp.apply_fail = "the minute ring could not be written";
                ESP_LOGE(TAG_LFS, "minute restore: restore failed — %s (errno %d), history uses %zu of %zu KB",
                         strerror(errno), errno, fused / 1024, ftot / 1024);
            }
        }
        xSemaphoreGive(this->history_mutex_);
    }

    remove(LFS_MINUTES_IMPORT_PATH);  // renamed away already when the swap held
    imp.batch.reset();
    imp.active = false;
    if (this->minute_import_done_ != NULL) xSemaphoreGive(this->minute_import_done_);
}


} // namespace asgard_dashboard
} // namespace esphome
