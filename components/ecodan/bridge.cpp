#include "ecodan.h"
#include "slave_set.h"

namespace esphome {
namespace ecodan
{
    // ---- Asgard master: the main loop sequencer -----------------------------
    //
    // The only sender to the heat pump. One transaction at a time: a request
    // goes out (serial_tx -> bridge_expect) and nothing else follows until
    // its answer arrives (bridge_on_answer) or BRIDGE_ANSWER_TIMEOUT_MS passes.
    // Writes are cmdQueue commands only (slave SETs are decoded into our own
    // setters, bridge_apply_slave_set); they pause reads and go one at a
    // time; any SET_RES while a write waits is that write's. After the last
    // write the bus settles for BRIDGE_SETTLE_MS, then reads resume: one step
    // of our status poll / service code rotation per update interval, and one
    // relayed slave GET per poll step.

    void EcodanHeatpump::bridge_loop()
    {
        const uint32_t now = millis();

        // a requested mode change is applied between transactions only
        if (requestedBridgeMode != proxyBridgeMode.load() && !bridgeWaiting)
            bridge_apply_mode(now);
        if (!proxyBridgeMode.load())
            return;

        bridge_drain_relay_queue(now);

        if (bridgeWaiting) {
            if (now - bridgeSentMs < BRIDGE_ANSWER_TIMEOUT_MS)
                return;
            bridgeWaiting = false;  // no answer: a write is retried, a read moves on
            bridgeWriteWaiting = false;
        }
        // A service code exchange blocks relays (bridge_send_relay), so it must
        // end: it is dropped when codes are switched off, and after
        // BRIDGE_SVC_DEADLINE_MS from its start whatever delayed its asks
        // (writes and their settle pause them but do not extend the deadline).
        if (activeRequestCode == Status::REQUEST_CODE::NONE) {
            bridgeSvcCode = Status::REQUEST_CODE::NONE;
        } else if (activeRequestCode != bridgeSvcCode) {
            bridgeSvcCode = activeRequestCode;
            bridgeSvcStart = now;
        } else if (!requestCodesEnabled || now - bridgeSvcStart >= BRIDGE_SVC_DEADLINE_MS) {
            if (requestCodesEnabled)
                ESP_LOGW(TAG, "Service request code %d aborted after %u s.", static_cast<int16_t>(activeRequestCode),
                         static_cast<unsigned>(BRIDGE_SVC_DEADLINE_MS / 1000));
            activeRequestCode = Status::REQUEST_CODE::NONE;
            activeRequestCodeRetries = 0;
            bridgeSvcCode = Status::REQUEST_CODE::NONE;
        }

        if (!heatpumpInitialized || !is_connected())
            return;

        if (!cmdQueue.empty()) {
            bridgeWritePhase = true;
            bridge_send_write();
            return;
        }
        if (bridgeWritePhase) {
            bridgeWritePhase = false;
            bridgeSettling = true;
            bridgeSettleStart = now;
        }
        if (bridgeSettling) {
            if (now - bridgeSettleStart < BRIDGE_SETTLE_MS)
                return;
            bridgeSettling = false;
        }

        if (bridgeReadDue) {
            bridgeReadDue = false;
            bridgeRelayCredit = true;
            dispatch_next_status_cmd();
            if (bridgeWaiting)
                return;
        }
        if (bridgeRelayCredit && bridge_send_relay(now))
            bridgeRelayCredit = false;
    }

    void EcodanHeatpump::bridge_apply_mode(uint32_t now)
    {
        const bool bridge = requestedBridgeMode;
        // the serial task forwards slave frames under this mutex, re-checking the mode
        if (uart_tx_mutex_ == nullptr || xSemaphoreTake(uart_tx_mutex_, (TickType_t)100) != pdTRUE)
            return;
        proxyBridgeMode.store(bridge);
        xSemaphoreGive(uart_tx_mutex_);

        if (relay_queue_ != nullptr)
            xQueueReset(relay_queue_);
        for (auto& pending : relayedGets)
            pending.valid = false;
        activeRequestCode = Status::REQUEST_CODE::NONE;
        activeRequestCodeRetries = 0;
        bridgeWriteWaiting = false;
        bridgeWritePhase = false;
        bridgeSettling = false;
        bridgeSvcCode = Status::REQUEST_CODE::NONE;
        bridgeReadDue = false;
        bridgeRelayCredit = false;
        // let a slave transaction forwarded just before the switch finish first
        bridgeWaiting = bridge;
        bridgeSentMs = now;
        bridgeResType = 0;
        ESP_LOGI(TAG, "proxy bus master: %s", bridge ? "Asgard" : "MELCloud");
    }

    void EcodanHeatpump::bridge_drain_relay_queue(uint32_t now)
    {
        if (relay_queue_ == nullptr)
            return;
        static Message msg;
        while (xQueueReceive(relay_queue_, &msg, (TickType_t)0) == pdTRUE) {
            if (msg.type() == MsgType::SET_CMD) {
                bridge_apply_slave_set(msg);
                continue;
            }

            // GET miss: one pending relay per (type, code)
            uint8_t type, pending_type;
            uint16_t sub, pending_sub;
            ResponseCache::key(msg.buffer(), msg.get_write_offset(), &type, &sub);
            RelayedGet* slot = nullptr;
            for (auto& pending : relayedGets) {
                if (pending.valid) {
                    ResponseCache::key(pending.message.buffer(), pending.message.get_write_offset(), &pending_type, &pending_sub);
                    if (pending.message.type() == msg.type() && pending_type == type && pending_sub == sub) {
                        slot = &pending;
                        break;
                    }
                } else if (slot == nullptr) {
                    slot = &pending;
                }
            }
            if (slot == nullptr) {
                slot = &relayedGets[0];  // full: replace the oldest
                for (auto& pending : relayedGets)
                    if (static_cast<int32_t>(pending.queued_ms - slot->queued_ms) < 0)
                        slot = &pending;
            }
            slot->message = std::move(msg);
            slot->queued_ms = now;
            slot->valid = true;
        }
    }

    // serial_tx() in Asgard master: the request is on the bus, wait for its answer.
    void EcodanHeatpump::bridge_expect(Message& msg)
    {
        switch (msg.type())
        {
        case MsgType::GET_CMD:
            bridgeResType = static_cast<uint8_t>(MsgType::GET_RES);
            break;
        case MsgType::GET_CONFIGURATION:
            bridgeResType = static_cast<uint8_t>(MsgType::CONFIGURATION_RES);
            break;
        case MsgType::SET_CMD:
            bridgeResType = static_cast<uint8_t>(MsgType::SET_RES);
            break;
        case MsgType::CONNECT_CMD:
            bridgeResType = static_cast<uint8_t>(MsgType::CONNECT_RES);
            break;
        default:
            return;
        }
        bridgePayloadType = msg.payload_type<uint8_t>();
        bridgeSentMs = millis();
        bridgeWaiting = true;
    }

    // Every frame from the heat pump, in Asgard master, before handle_response().
    void EcodanHeatpump::bridge_on_answer(Message& res)
    {
        if (!bridgeWaiting || static_cast<uint8_t>(res.type()) != bridgeResType)
            return;
        // GET answers echo the payload type; SET and CONNECT answers do not
        if ((res.type() == MsgType::GET_RES || res.type() == MsgType::CONFIGURATION_RES) &&
            res.payload_type<uint8_t>() != bridgePayloadType)
            return;
        bridgeWaiting = false;
        if (res.type() == MsgType::SET_RES && bridgeWriteWaiting && !cmdQueue.empty())
            cmdQueue.pop();
        bridgeWriteWaiting = false;
    }

    // Next write: our front command. Retried on each timeout up to
    // BRIDGE_MAX_WRITE_RETRIES, then skipped.
    void EcodanHeatpump::bridge_send_write()
    {
        QueuedCommand& cmd = cmdQueue.front();
        if (cmd.retries >= BRIDGE_MAX_WRITE_RETRIES) {
            ESP_LOGE(TAG, "Command failed after %d retries. Discarding.", BRIDGE_MAX_WRITE_RETRIES);
            cmdQueue.pop();
            return;
        }
        if (cmd.retries > 0)
            ESP_LOGW(TAG, "Command timed out. Retrying (attempt %d/%d)...[%d]", cmd.retries + 1, BRIDGE_MAX_WRITE_RETRIES, cmdQueue.size());
        if (!serial_tx(cmd.message)) {
            reset_connection();
            return;
        }
        cmd.retries++;
        cmd.last_sent_time = millis();
        bridgeWriteWaiting = bridgeWaiting;
    }

    // A slave SET (already acked to the slave): decode it and apply it through
    // our own setters, so only commands we build reach the heat pump and our
    // status follows. Undecodable frames are dropped.
    void EcodanHeatpump::bridge_apply_slave_set(Message& msg)
    {
        const uint32_t now = millis();
        // the same frame again right away (a slave retry): applied once
        if (lastSlaveSetMs != 0 && now - lastSlaveSetMs < BRIDGE_SLAVE_SET_DEDUPE_MS &&
            lastSlaveSet.get_write_offset() == msg.get_write_offset() &&
            memcmp(lastSlaveSet.buffer(), msg.buffer(), msg.get_write_offset()) == 0) {
            ESP_LOGD(TAG, "bridge: repeated slave SET ignored");
            return;
        }
        // a flood of slave SETs must not grow cmdQueue without bound; our own
        // commands are never dropped (they do not pass here)
        if (cmdQueue.size() >= BRIDGE_SLAVE_SET_QUEUE_CAP) {
            ESP_LOGW(TAG, "bridge: %u commands queued, slave SET dropped: %s",
                     static_cast<unsigned>(cmdQueue.size()), msg.debug_dump_packet().c_str());
            return;
        }

        SlaveSetDecode set;
        if (!decode_slave_set(msg, set)) {
            ESP_LOGW(TAG, "bridge: slave SET not decodable, dropped: %s", msg.debug_dump_packet().c_str());
            return;
        }
        lastSlaveSet = std::move(msg);
        lastSlaveSetMs = now != 0 ? now : 1;
        Message& frame = lastSlaveSet;
        applyingSlaveSet = true;
        if (set.unknown_flags != 0)
            ESP_LOGW(TAG, "bridge: slave SET flags 0x%04X not decodable, ignored: %s", set.unknown_flags, frame.debug_dump_packet().c_str());

        if (set.power)
            set_power_mode(set.power_on);
        if (set.hp_mode_z1 && set.hp_mode_z2 && set.hp_mode_z1_value == set.hp_mode_z2_value) {
            set_hp_mode(set.hp_mode_z1_value, Zone::BOTH);
        } else {
            if (set.hp_mode_z1)
                set_hp_mode(set.hp_mode_z1_value, Zone::ZONE_1);
            if (set.hp_mode_z2)
                set_hp_mode(set.hp_mode_z2_value, Zone::ZONE_2);
        }
        if (set.dhw_mode)
            set_dhw_mode(static_cast<Status::DhwMode>(set.dhw_mode_value));
        if (set.dhw_temp)
            set_dhw_target_temperature(set.dhw_temp_value);
        if (set.flow_z1 || set.flow_z2) {
            if (flowOwnedExternally && flowOwnedExternally()) {
                ESP_LOGI(TAG, "bridge: slave flow target ignored, the flow setpoint is owned by ODIN");
            } else {
                if (set.flow_z1)
                    set_flow_target_temperature(set.flow_z1_value, Zone::ZONE_1);
                if (set.flow_z2)
                    set_flow_target_temperature(set.flow_z2_value, Zone::ZONE_2);
            }
        }
        if (set.mrc)
            set_mrc_mode(static_cast<Status::MRC_FLAG>(set.mrc_value));
        // HA learns that the slave (not us) asked for a room target
        auto apply_room = [this](float target, Zone zone, int zone_number) {
            set_room_temperature(target, zone);
            if (textSensors.count("proxy_melcloud_room_target")) {
                char text[24];
                snprintf(text, sizeof(text), "%d:%.1f #%u", zone_number, target, static_cast<unsigned>(++slaveRoomTargetCount));
                publish_state("proxy_melcloud_room_target", std::string(text));
            }
        };
        if (set.room_z1)
            apply_room(set.room_z1_value, Zone::ZONE_1, 1);
        if (set.room_z2)
            apply_room(set.room_z2_value, Zone::ZONE_2, 2);
        if (set.controller_on)
            set_controller_mode(static_cast<CONTROLLER_FLAG>(set.controller_on), true);
        if (set.controller_off)
            set_controller_mode(static_cast<CONTROLLER_FLAG>(set.controller_off), false);
        if (set.server_control)
            set_controller_mode(CONTROLLER_FLAG::SERVER_CONTROL, set.server_control_on);
        applyingSlaveSet = false;
        ESP_LOGD(TAG, "bridge: slave SET 0x%02X applied", static_cast<uint8_t>(frame.payload_type<uint8_t>()));
    }

    // Oldest relayed slave GET that is still wanted. Nothing is relayed while
    // one of our service codes runs: the heat pump drops its outdoor unit
    // fetch when another request comes in between the asks (as upstream
    // without a slave, only that code's asks go out until it completes).
    bool EcodanHeatpump::bridge_send_relay(uint32_t now)
    {
        if (activeRequestCode != Status::REQUEST_CODE::NONE)
            return false;
        RelayedGet* next = nullptr;
        for (auto& pending : relayedGets) {
            if (!pending.valid)
                continue;
            if (now - pending.queued_ms >= BRIDGE_RELAY_MAX_AGE_MS) {
                pending.valid = false;
                continue;
            }
            if (next == nullptr || static_cast<int32_t>(pending.queued_ms - next->queued_ms) < 0)
                next = &pending;
        }
        if (next == nullptr)
            return false;
        next->valid = false;
        if (!serial_tx(next->message)) {
            reset_connection();
            return false;
        }
        return bridgeWaiting;
    }

} // namespace ecodan
} // namespace esphome
