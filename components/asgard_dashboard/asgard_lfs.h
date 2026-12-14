#pragma once
#include "asgard_lfs_types.h"

namespace esphome {
namespace asgard_dashboard {
namespace lfs_helper {

// ── Low-level file helpers ────────────────────────────────────────────────────

bool write_file(const char* path, const void* data, size_t size);
bool read_file (const char* path, void*       data, size_t size);
bool append_file(const char* path, const void* data, size_t size);

// Overwrite the header portion (first header_size bytes) of an existing file.
bool update_header(const char* path, const void* header, size_t header_size);

// Write `count` records of `record_size` bytes into a circular file at the
// given `write_pos`, wrapping around at `max_records`. Data area starts at
// `offset` bytes from the beginning of the file.
bool write_circular(const char* path, size_t offset, size_t max_records,
                    size_t record_size, size_t write_pos,
                    const void* data, size_t count);

// Validate and restore an existing circular-buffer file, or create a fresh one
// at `target_max` records; max_out reports the ring size actually in force.
bool init_circular_file(const char* path, uint16_t record_size, uint32_t target_max,
                        size_t& max_out, size_t& head_out, size_t& count_out);

// Grow any minute ring smaller than the compile-time target without losing records, resuming
// an interrupted attempt first; on every failure the old ring is left in place.
int migrate_v1_to_v2(const char* path, uint16_t record_size, uint32_t target_max);

void repair_head(const char* path, size_t max_records,
                 size_t& head, size_t& count);
// Re-anchor a day ring's head and count on the records that carry a day.
void repair_daily_ring(const char* path, size_t max_records,
                       size_t& head, size_t& count);

// Stamp an export container as an Asgard minute dump (see MINUTE_DUMP_TAG).
void tag_minute_dump(CircularFileHeader& hdr);

// True for a stamped, well-formed Asgard minute container.
bool minute_dump_header_ok(const CircularFileHeader& hdr);

} // namespace lfs_helper
} // namespace asgard_dashboard
} // namespace esphome
