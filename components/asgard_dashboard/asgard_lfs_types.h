#pragma once
#include <cstddef>
#include <cstdint>

namespace esphome {
namespace asgard_dashboard {

// ── File paths ────────────────────────────────────────────────────────────────
inline constexpr const char* LFS_MINUTES_PATH = "/lfs/history_mins.bin";
inline constexpr const char* LFS_MINUTES_BAK_SUFFIX = ".bak";
// Where a minute restore lands before it may replace the live ring.
inline constexpr const char* LFS_MINUTES_IMPORT_PATH = "/lfs/history_mins.import.bin";
// The ring the last restore set aside; only survives on a power cut mid-swap.
inline constexpr const char* LFS_MINUTES_OLD_PATH = "/lfs/history_mins.old.bin";

// ── Magic numbers / versioning ────────────────────────────────────────────────
inline constexpr uint32_t HISTORY_MAGIC   = 0xDA741001UL;
inline constexpr uint16_t HISTORY_VERSION = 2;

// ── Buffer / capacity constants ───────────────────────────────────────────────
inline constexpr size_t MAX_MINUTES     = 43200; // 30 days × 24h × 60min
inline constexpr size_t LFS_FLUSH_COUNT = 5;    // flush every 5 minute-records
inline constexpr size_t LFS_DATA_OFFSET = 64;    // file header is exactly 64 bytes

inline constexpr uint32_t LFS_HEADER_PERSIST_MS = 3600000;  // 60 min
// Where partitions_16mb.csv declares history; a device with an older table mounts here.
inline constexpr uint32_t LFS_RESERVED_OFFSET = 0x800000;
inline constexpr uint32_t LFS_RESERVED_SIZE   = 0x800000;  // 8 MB
// 30 days of minutes need 2.7 MB, so below this the area is not worth claiming.
inline constexpr uint32_t LFS_RESERVED_MIN    = 0x400000;  // 4 MB

inline constexpr size_t LFS_HEAD_REPAIR_SCAN = 90;
// Ring growth waits for the confirmed boot; see run_deferred_lfs_work_().
inline constexpr uint32_t LFS_GROW_AFTER_MS    = 120000;
inline constexpr uint8_t  LFS_GROW_MAX_ATTEMPTS = 3;
inline constexpr size_t   LFS_GROW_BATCH        = 64;  // records per zero-fill write

// ── Minute record (64 bytes) ──────────────────────────────────────────────────
struct MinuteRecord {
    uint32_t timestamp;
    int16_t  hp_feed;
    int16_t  hp_return;
    int16_t  z1_sp;
    int16_t  z2_sp;
    int16_t  z1_curr;
    int16_t  z2_curr;
    int16_t  z1_flow;
    int16_t  z2_flow;
    int16_t  freq;
    uint16_t flags;        // bits 0-5: booleans, bits 6-9: operation mode
    int16_t  cons;
    int16_t  prod;
    int16_t  outside;
    int16_t  liquid_pipe;
    int16_t  condensing;
    int16_t  dhw;          // DHW tank temp ×10; rows written before it carry whatever the reserved slot held
    int16_t  z1_feed;      // Z1 emitter feed × 10 (the zone's own pair, not the HP loop)
    int16_t  z1_return;    // Z1 emitter return × 10
    int16_t  z2_feed;      // Z2 emitter feed × 10 (0 = no zone 2 / no probe)
    int16_t  z2_return;    // Z2 emitter return × 10
    int16_t  mix_tank;     // mixing/buffer tank (THW10) × 10, 0 = not there
    int16_t  reserved[9];  // 18 bytes reserved for future expansion
};
static_assert(sizeof(MinuteRecord) == 64, "MinuteRecord must be 64 bytes");

struct DailyPerfRecord {
    uint32_t day_ts;
    float    values[6];
};
static_assert(sizeof(DailyPerfRecord) == 28, "DailyPerfRecord must be 28 bytes");

inline constexpr const char* LFS_DAILY_PATH = "/lfs/history_day.bin";
inline constexpr size_t MAX_DAILY = 30;

// ── Circular-buffer file header (64 bytes) ────────────────────────────────────
// Describes the minute-history ring; a ring smaller than MAX_MINUTES runs at its own max_records.
struct CircularFileHeader {
    uint32_t magic;        // HISTORY_MAGIC
    uint16_t version;      // HISTORY_VERSION
    uint16_t record_size;  // sizeof(MinuteRecord)
    uint32_t max_records;  // ring size in force
    uint32_t head;         // write-head index (circular buffer)
    uint32_t count;        // number of valid records currently stored
    uint8_t  reserved[44]; // pad to exactly 64 bytes; [0..3] is the dump tag below
};
static_assert(sizeof(CircularFileHeader) == 64, "CircularFileHeader must be 64 bytes");

// Tells an Asgard minute dump from another box's 64-byte archive, whose record
// tail holds other columns (ODIN).
inline constexpr uint32_t MINUTE_DUMP_TAG = 0x4D475341UL;  // "ASGM" on the wire


} // namespace asgard_dashboard
} // namespace esphome
