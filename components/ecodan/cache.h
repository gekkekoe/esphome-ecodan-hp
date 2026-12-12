#pragma once

#include <cstdint>
#include <cstddef>

#include "proto.h"

namespace esphome {
namespace ecodan
{
    // Man-in-the-middle response cache.
    //
    // Serves proxy queries from snooped slave responses while one of our own
    // requests owns the half-duplex bus. Everything observed is cached by
    // (payload type, request code) with no allow list, so commands we never
    // issue ourselves are answered from cache too once seen the first time.

    class ResponseCache {
    public:
        static constexpr size_t MAX_ENTRIES = 32;
        static constexpr uint32_t DEFAULT_TTL_MS = 15 * 1000;
        static constexpr uint32_t STATIC_TTL_MS = 600 * 1000;

        // Remember a slave response frame. Non-response or malformed frames are ignored.
        void fill(const uint8_t* buffer, uint8_t length);

        // Fresh cached answer for a request frame, or nullptr when absent/expired.
        // min_ttl_ms widens the freshness window (Asgard master serves stale answers).
        const uint8_t* lookup(const uint8_t* buffer, uint8_t length, uint8_t* out_length, uint32_t min_ttl_ms = 0);

        // (payload type, sub) of a request or response frame; type 0 marks an unusable frame.
        static void key(const uint8_t* buffer, uint8_t length, uint8_t* type, uint16_t* sub);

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

        static uint32_t ttl_ms(uint8_t type);

        Entry entries_[MAX_ENTRIES];
        size_t distinct_types_ = 0;
        uint32_t hits_ = 0;
        uint32_t misses_ = 0;
    };
}  // namespace ecodan
}  // namespace esphome
