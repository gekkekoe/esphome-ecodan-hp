#include "ecodan.h"

namespace esphome {
namespace ecodan 
{ 
    void EcodanHeatpump::proxy_ping() {
        this->last_proxy_activity_.store(std::chrono::steady_clock::now());
    } 

    void EcodanHeatpump::set_proxy_bridge_mode(bool bridge) {
        this->requestedBridgeMode = bridge;
        if (this->serial_io_task_handle_ == nullptr)
            this->proxyBridgeMode.store(bridge);  // before setup(): nothing on the bus yet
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

    void EcodanHeatpump::mark_request_pending(Message& msg)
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
            clear_request_pending();
            return;
        }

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
        if (proxyBridgeMode.load())
            return false;  // Asgard master: only our own session counts
        return proxy_available() && response_cache_.distinct_types() >= 8;
    }

} // namespace ecodan
} // namespace esphome
