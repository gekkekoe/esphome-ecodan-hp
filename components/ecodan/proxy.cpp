#include "ecodan.h"

namespace esphome {
namespace ecodan 
{ 
    void EcodanHeatpump::proxy_ping() {
        this->last_proxy_activity_.store(std::chrono::steady_clock::now());
    } 

    bool EcodanHeatpump::proxy_available() {
        auto now = std::chrono::steady_clock::now();
        auto timeout = now - this->last_proxy_activity_.load() > std::chrono::seconds(60);
        return this->proxy_uart_ && this->slaveDetected && !timeout;
    } 
    
    // ---- MITM bus arbiter -------------------------------------------------
    //
    // While the proxy owns status polling we still issue our own service code
    // requests. The half-duplex bus answers one request at a time, so from
    // the moment we send until our answer arrives (or the retry deadline
    // passes) proxy queries are answered from the response cache instead of
    // reaching the slave.

    void EcodanHeatpump::mark_request_pending(Message& msg, bool from_slave)
    {
        uint8_t res_type = 0;
        switch (msg.type())
        {
        case MsgType::GET_CMD:
            res_type = static_cast<uint8_t>(MsgType::GET_RES);
            break;
        case MsgType::SET_CMD:
            res_type = static_cast<uint8_t>(MsgType::SET_RES);
            break;
        default:
            pending_from_slave_.store(0);
            clear_request_pending();
            return;
        }

        pending_from_slave_.store(from_slave ? 1 : 0);
        pending_payload_type_.store(msg.payload_type<uint8_t>());

        pending_sent_ms_.store(millis());
        pending_res_type_.store(res_type);  // publish last: window opens here
    }

    void EcodanHeatpump::clear_request_pending()
    {
        pending_res_type_.store(0);
    }

    bool EcodanHeatpump::request_in_flight()
    {
        if (pending_res_type_.load() == 0)
            return false;
        if (millis() - pending_sent_ms_.load() >= PENDING_TIMEOUT_MS)
        {
            clear_request_pending();
            return false;
        }
        return true;
    }

    // With the proxy as master we never connect ourselves; distinct answers
    // passing through the cache prove the slave is alive and let the service
    // code scheduler run.
    bool EcodanHeatpump::shadow_connected()
    {
        if (connected && initialCmdCompleted())
            return true;
        return proxy_available() && response_cache_.distinct_types() >= 8;
    }

    // Is anyone on the FTC bus answering: our own session, or snooped answers proving the unit replies.
    bool EcodanHeatpump::bus_usable()
    {
        return connected || shadow_connected();
    }

    // ---- slave request routing --------------------------------------------
    //
    // The serial task never writes to the FTC. GET misses and SETs are
    // parked here and replayed on the main loop, which pushes them through
    // the existing cmdQueue. One sender, one transaction at a time, so a
    // service-code exchange is no longer interrupted by forwarded slave
    // traffic, and every SET_RES belongs to a command we actually sent.

    static constexpr int SLAVE_CMD_RETRIES = 5;   // slow units answer late

    bool EcodanHeatpump::enqueue_proxy_msg(Message& msg) {
        if (this->proxy_msg_queue_ == nullptr || uxQueueSpacesAvailable(this->proxy_msg_queue_) == 0)
            return false;
        return xQueueSend(this->proxy_msg_queue_, &msg, (TickType_t)0) == pdTRUE;
    }

    void EcodanHeatpump::handle_proxy_message(Message& msg) {
        const bool is_set = msg.type() == MsgType::SET_CMD;
        if (!is_set && msg.type() != MsgType::GET_CMD && msg.type() != MsgType::GET_CONFIGURATION) {
            ESP_LOGW(TAG, "unexpected queued proxy frame 0x%02X, dropped",
                     static_cast<uint8_t>(msg.type()));
            return;
        }

        // A GET miss that is already being fetched must not consume the
        // queue on every adapter retry (dedup window). SETs are actions:
        // never deduped, just capped like everything else.
        if (!is_set) {
            static struct { uint8_t type; uint16_t sub; uint32_t ms; } recent[6] = {};
            static size_t recentIdx = 0;
            const uint8_t type = msg.payload_type<uint8_t>();
            const uint16_t sub = (type == static_cast<uint8_t>(GetType::SERVICE_REQUEST_CODE))
                ? static_cast<uint16_t>((msg[1] << 8) | msg[2])
                : 0;
            const uint32_t now = millis();
            for (auto& r : recent) {
                if (r.type == type && r.sub == sub && now - r.ms < 3000)
                    return;
            }
            recent[recentIdx].type = type;
            recent[recentIdx].sub = sub;
            recent[recentIdx].ms = now;
            recentIdx = (recentIdx + 1) % (sizeof(recent) / sizeof(recent[0]));
        }

        if (cmdQueue.size() >= 16) {
            ESP_LOGW(TAG, "cmd queue full, dropping slave %s 0x%02X",
                     is_set ? "SET" : "GET", msg.payload_type<uint8_t>());
            return;
        }
        // The adapter retries every few hundred ms: a request already waiting
        // in the queue is the same question, so a second copy only eats a slot.
        if (!is_set) {
            const uint8_t ptype = msg.payload_type<uint8_t>();
            for (auto& q : cmdQueue)
                if (q.message.type() == msg.type() && q.message.payload_type<uint8_t>() == ptype)
                    return;
        }
        // SET frames are already valid commands: they go out byte-identical
        // through the queue, so every SET_RES belongs to a command we actually
        // sent (#499) and the mirror acks the slave. GET answers arrive as our
        // own GET_RES, fill the cache and are replayed on the next attempt.
        // Slave frames outrank our own polling, but never the command whose answer is still on the wire.
        // Parking is not sending: dispatch_next_cmd() holds these back while the pump has no session with us.
        const int ahead = (!cmdQueue.empty() && cmdQueue.front().last_sent_time != 0) ? 1 : 0;
        cmdQueue.insert(cmdQueue.begin() + ahead,
                        QueuedCommand{std::move(msg), 0, 0, SLAVE_CMD_RETRIES, true, millis()});
    }

} // namespace ecodan
} // namespace esphome
