#include "cache.h"

#include "esphome.h"

namespace esphome {
namespace ecodan
{
    void ResponseCache::key(const uint8_t* buffer, uint8_t length, uint8_t* type, uint16_t* sub)
    {
        *type = 0;
        *sub = 0;

        // Only A1-framed protocol messages are cacheable; handshake (0x02) frames
        // are answered from constants and never go through the cache.
        if (buffer == nullptr || length < HEADER_SIZE_A + 1 || buffer[0] != HEADER_MAGIC_A1)
            return;

        *type = buffer[HEADER_SIZE_A];
        if (*type == static_cast<uint8_t>(GetType::SERVICE_REQUEST_CODE) && length >= HEADER_SIZE_A + 3)
            *sub = (static_cast<uint16_t>(buffer[HEADER_SIZE_A + 1]) << 8) | buffer[HEADER_SIZE_A + 2];
    }

    uint32_t ResponseCache::ttl_ms(uint8_t type)
    {
        switch (static_cast<GetType>(type))
        {
        case GetType::DATETIME_FIRMWARE:
        case GetType::HARDWARE_CONFIGURATION:
            return STATIC_TTL_MS;
        default:
            return DEFAULT_TTL_MS;
        }
    }

    void ResponseCache::fill(const uint8_t* buffer, uint8_t length)
    {
        // Cacheable answers: normal GET responses and configuration (0x7B)
        // responses. SET acks are never cached: they confirm a write and must
        // come from the real heatpump.
        if (buffer == nullptr || length < HEADER_SIZE_A + 1 || buffer[0] != HEADER_MAGIC_A1 ||
            (buffer[MSG_TYPE_OFFSET] != static_cast<uint8_t>(MsgType::GET_RES) &&
             buffer[MSG_TYPE_OFFSET] != static_cast<uint8_t>(MsgType::CONFIGURATION_RES)))
            return;

        uint8_t type;
        uint16_t sub;
        key(buffer, length, &type, &sub);

        Entry* slot = nullptr;
        Entry* oldest = nullptr;
        bool known_type = false;
        for (auto& entry : entries_)
        {
            if (!entry.valid)
            {
                slot = slot == nullptr ? &entry : slot;
                continue;
            }
            if (entry.type == type && entry.sub == sub)
            {
                slot = &entry;
                known_type = true;
                break;
            }
            if (entry.type == type)
                known_type = true;
            if (oldest == nullptr || static_cast<int32_t>(entry.seen_ms - oldest->seen_ms) < 0)
                oldest = &entry;
        }

        if (slot == nullptr)
        {
            // Cache full: evict the least recently seen entry rather than stop learning.
            if (oldest == nullptr)
                return;
            slot = oldest;
        }
        if (!known_type)
            distinct_types_++;

        slot->type = type;
        slot->sub = sub;
        slot->seen_ms = millis();
        slot->length = length <= sizeof(slot->bytes) ? length : sizeof(slot->bytes);
        memcpy(slot->bytes, buffer, slot->length);
        slot->valid = true;
    }

    const uint8_t* ResponseCache::lookup(const uint8_t* buffer, uint8_t length, uint8_t* out_length, uint32_t min_ttl_ms)
    {
        uint8_t type;
        uint16_t sub;
        key(buffer, length, &type, &sub);
        if (type == 0)
        {
            misses_++;
            return nullptr;
        }

        for (auto& entry : entries_)
        {
            if (!entry.valid || entry.type != type || entry.sub != sub)
                continue;

            const uint32_t ttl = ttl_ms(type) > min_ttl_ms ? ttl_ms(type) : min_ttl_ms;
            if (millis() - entry.seen_ms >= ttl)
                break;  // expired: never answer with stale data

            hits_++;
            *out_length = entry.length;
            return entry.bytes;
        }

        misses_++;
        return nullptr;
    }
}  // namespace ecodan
}  // namespace esphome
