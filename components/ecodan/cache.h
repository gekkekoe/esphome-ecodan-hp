#pragma once

#include <cstdint>
#include <cstddef>

#include "proto.h"

namespace esphome {
namespace ecodan
{
    // Man-in-the-middle response cache.
    //
    // Serves proxy queries from snooped slave responses; the proxy poll list keeps
    // the entries fresh. Everything observed is cached by
    // (payload type, request code) with no allow list, so commands we never
    // issue ourselves are answered from cache too once seen the first time.

    class ResponseCache {
    public:
        // 35 polled types plus service-code and configuration answers.
        static constexpr size_t MAX_ENTRIES = 48;
        // Staleness fuse, not a serving window: polled entries stay far younger.
        static constexpr uint32_t DEFAULT_TTL_MS = 60 * 1000;

        // Remember a slave response frame. Non-response or malformed frames are ignored.
        void fill(const uint8_t* buffer, uint8_t length);

        // Fresh cached answer for a request frame, or nullptr when absent/expired.
        const uint8_t* lookup(const uint8_t* buffer, uint8_t length, uint8_t* out_length);

        // Number of distinct payload types observed, used as shadow-connected evidence.
        size_t distinct_types() const { return distinct_types_; }
        uint32_t hits() const { return hits_; }
        uint32_t misses() const { return misses_; }

    private:
        struct Entry {
            bool valid = false;
            uint8_t type = 0;
            uint16_t sub = 0;  // service request code for 0xA3 answers, else 0
            uint32_t seen_ms = 0;
            uint8_t length = 0;
            uint8_t bytes[HEADER_SIZE_B + PAYLOAD_SIZE + sizeof(uint8_t)];
        };

        // (payload type, sub) of a request or response frame; type 0 marks an unusable frame.
        static void key(const uint8_t* buffer, uint8_t length, uint8_t* type, uint16_t* sub);

        Entry entries_[MAX_ENTRIES];
        size_t distinct_types_ = 0;
        uint32_t hits_ = 0;
        uint32_t misses_ = 0;
    };
}  // namespace ecodan
}  // namespace esphome
