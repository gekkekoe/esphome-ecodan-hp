#include "ecodan.h"

#include "esphome.h"

#include <functional>
#include <queue>

namespace esphome {
namespace ecodan 
{
    void EcodanHeatpump::set_room_temperature(float newTemp, esphome::ecodan::Zone zone)
    {
        Message cmd{MsgType::SET_CMD, SetType::ROOM_SETTINGS};

        if (zone == Zone::ZONE_1) {
            cmd[1] = 0x02;
            cmd.set_float16(newTemp, 4);
        }
        else if (zone == Zone::ZONE_2) {
            cmd[1] = 0x08;
            cmd.set_float16(newTemp, 6);
        }

        cmd[3]= status.HeatingCoolingMode == Status::HpMode::COOL_ROOM_TEMP || status.HeatingCoolingMode == Status::HpMode::COOL_FLOW_TEMP 
            ? 1 : 0;

        // cmd[1] = SET_SETTINGS_FLAG_ZONE_TEMPERATURE;


        // auto flag = status.HeatingCoolingMode == Status::HpMode::COOL_ROOM_TEMP
        //     ? static_cast<uint8_t>(Status::HpMode::COOL_ROOM_TEMP) : static_cast<uint8_t>(Status::HpMode::HEAT_ROOM_TEMP);

        // if (zone == Zone::BOTH || zone == Zone::ZONE_1) {
        //     cmd[6] = flag;
        //     cmd.set_float16(newTemp, 10);
        // }
            
        // if (zone == Zone::BOTH || zone == Zone::ZONE_2) {
        //     cmd[7] = flag;
        //     cmd.set_float16(newTemp, 12);
        // }
        //ESP_LOGE(TAG, cmd.debug_dump_packet().c_str());

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_flow_target_temperature(float newTemp, esphome::ecodan::Zone zone)
    {

        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
        
        uint8_t flag = 0;
        switch (status.HeatingCoolingMode)
        {
        case Status::HpMode::HEAT_FLOW_TEMP:
        case Status::HpMode::HEAT_ROOM_TEMP:
            flag = 1;
            break;
        case Status::HpMode::COOL_ROOM_TEMP:
            flag = 3;
            break;
        case Status::HpMode::COOL_FLOW_TEMP:
            flag = 4;
            break;
        default:
            flag = 0;
            break;
        }

        if (zone == Zone::ZONE_1) {
            cmd[1] = 0x80;
            cmd[6] = flag;
            cmd.set_float16(newTemp, 10);
        }
        else if (zone == Zone::ZONE_2) {
            cmd[2] = 0x02;
            cmd[7] = flag;
            cmd.set_float16(newTemp, 12);
        }
        
        // ESP_LOGW(TAG, cmd.debug_dump_packet().c_str());
        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_dhw_target_temperature(float newTemp)
    {
        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
        cmd[1] = SET_SETTINGS_FLAG_DHW_TEMPERATURE;
        cmd.set_float16(newTemp, 8);

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_dhw_mode(Status::DhwMode dhwMode)
    {
        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
        cmd[1] = SET_SETTINGS_FLAG_DHW_MODE;
        cmd[5] = static_cast<uint8_t>(dhwMode);

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_dhw_force(bool on)
    {   
        Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING};
        cmd[1] = SET_SETTINGS_FLAG_MODE_TOGGLE;
        cmd[3] = on ? 1 : 0; // bit[3] of payload is DHW force, bit[2] is Holiday mode.

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_holiday(bool on)
    {   
        Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING};
        cmd[1] = SET_SETTINGS_FLAG_HOLIDAY_MODE_TOGGLE;
        cmd[4] = on ? 1 : 0;

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_power_mode(bool on)
    {
        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
        cmd[1] = SET_SETTINGS_FLAG_MODE_TOGGLE;
        cmd[3] = on ? 1 : 0;

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_hp_mode(uint8_t mode, esphome::ecodan::Zone zone)
    {
        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};

        if (zone == Zone::ZONE_1) {
            cmd[1] = SET_SETTINGS_FLAG_HP_MODE_ZONE1;
            cmd[6] = mode;
        }
        else if (zone == Zone::ZONE_2) {
            cmd[1] = SET_SETTINGS_FLAG_HP_MODE_ZONE2;
            cmd[7] = mode;
        }
        else {
            cmd[1] = SET_SETTINGS_FLAG_HP_MODE_ZONE1 | SET_SETTINGS_FLAG_HP_MODE_ZONE2;
            cmd[6] = mode;
            cmd[7] = mode;
        }

        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_controller_mode(CONTROLLER_FLAG flag, bool on)
    {
        Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING};
        cmd[1] = static_cast<uint8_t>(flag);
        cmd[2] = 0;

        uint8_t value = on ? 1 : 0;

        if ((flag & CONTROLLER_FLAG::FORCED_DHW) == CONTROLLER_FLAG::FORCED_DHW)
            cmd[3] = value;

        if ((flag & CONTROLLER_FLAG::HOLIDAY_MODE) == CONTROLLER_FLAG::HOLIDAY_MODE)
            cmd[4] = value;

        if ((flag & CONTROLLER_FLAG::PROHIBIT_DHW) == CONTROLLER_FLAG::PROHIBIT_DHW)
            cmd[5] = value;

        if ((flag & CONTROLLER_FLAG::PROHIBIT_Z1_HEATING) == CONTROLLER_FLAG::PROHIBIT_Z1_HEATING)
            cmd[6] = value;

        if ((flag & CONTROLLER_FLAG::PROHIBIT_Z1_COOLING) == CONTROLLER_FLAG::PROHIBIT_Z1_COOLING)
            cmd[7] = value;

        if ((flag & CONTROLLER_FLAG::PROHIBIT_Z2_HEATING) == CONTROLLER_FLAG::PROHIBIT_Z2_HEATING)
            cmd[8] = value;

        if ((flag & CONTROLLER_FLAG::PROHIBIT_Z2_COOLING) == CONTROLLER_FLAG::PROHIBIT_Z2_COOLING)
            cmd[9] = value;

        if ((flag & CONTROLLER_FLAG::SERVER_CONTROL) == CONTROLLER_FLAG::SERVER_CONTROL) {
            // when we enter SCM, we need to explicitly set all the prohibit flags (0xFC as flag)
            cmd[1] = static_cast<uint8_t>(flag | CONTROLLER_FLAG::PROHIBIT_DHW | CONTROLLER_FLAG::PROHIBIT_Z1_HEATING | CONTROLLER_FLAG::PROHIBIT_Z1_COOLING | CONTROLLER_FLAG::PROHIBIT_Z2_HEATING | CONTROLLER_FLAG::PROHIBIT_Z2_COOLING);
            cmd[10] = value;
        }

        ESP_LOGD(TAG, "controller SET flag=0x%02X on=%d queued", static_cast<uint8_t>(flag), (int)on);
        //ESP_LOGW(TAG, cmd.debug_dump_packet().c_str());
        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_mrc_mode(Status::MRC_FLAG flag)
    {
        Message cmd{MsgType::SET_CMD, SetType::BASIC_SETTINGS};
        cmd[1] = 0;
        cmd[2] = 0x08; // MRC prohibit flag

        cmd[14] = static_cast<uint8_t>(flag);

        //ESP_LOGE(TAG, cmd.debug_dump_packet().c_str());
        schedule_cmd(cmd);
    }

    uint8_t EcodanHeatpump::normalize_capacity_limit_(uint8_t percent)
    {
        if (percent == 0) return 0;
        if (percent >= 100) return 100;
        if (percent < 10) return 10;
        return static_cast<uint8_t>((percent / 10) * 10);
    }

    uint8_t EcodanHeatpump::capacity_limit_index_(uint8_t percent)
    {
        if (percent >= 100) return 0;
        if (percent == 0) return 10;
        return percent / 10;
    }

    uint8_t EcodanHeatpump::get_active_capacity_limit() const
    {
        const uint8_t index = status.CapacityLimitActiveIndex;
        if (index == 0) return 100;
        if (index >= 10) return 0;
        return static_cast<uint8_t>(index * 10);
    }

    void EcodanHeatpump::load_capacity_limit_()
    {
        if (global_preferences == nullptr) return;
        auto pref = global_preferences->make_preference<uint8_t>(CAPACITY_LIMIT_PREF_KEY, true);
        uint8_t stored = capacity_limit_percent_;
        if (pref.load(&stored)) {
            capacity_limit_percent_ = normalize_capacity_limit_(stored);
        }
    }

    void EcodanHeatpump::save_capacity_limit_()
    {
        if (global_preferences == nullptr) return;
        auto pref = global_preferences->make_preference<uint8_t>(CAPACITY_LIMIT_PREF_KEY, true);
        pref.save(&capacity_limit_percent_);
    }

    void EcodanHeatpump::send_capacity_limit_()
    {
        const uint8_t index = capacity_limit_index_(capacity_limit_percent_);
        Message cmd{MsgType::SET_CMD, SetType::CONTROLLER_SETTING};
        cmd[1] = 0;
        cmd[2] = static_cast<uint8_t>(CONTROLLER_FLAG2::CAPACITY_LIMIT);
        cmd[13] = index;

        ESP_LOGD(TAG, "capacity limit SET %u %% (index %u) queued", (unsigned) capacity_limit_percent_, (unsigned) index);
        schedule_cmd(cmd);
    }

    void EcodanHeatpump::set_capacity_limit(uint8_t percent)
    {
        const uint8_t requested = normalize_capacity_limit_(percent);
        const bool changed = requested != capacity_limit_percent_;
        capacity_limit_percent_ = requested;
        if (changed) save_capacity_limit_();
        send_capacity_limit_();
    }

    bool EcodanHeatpump::schedule_cmd(Message& cmd)
    {   
        cmdQueue.push_back(QueuedCommand{std::move(cmd), 0, 0});
        return dispatch_next_cmd();
    }

    #define MAX_INITIAL_CMD_SIZE 2
    Message initialCmdQueue[MAX_INITIAL_CMD_SIZE] = {
        Message{MsgType::GET_CONFIGURATION, GetType::HARDWARE_CONFIGURATION},
        Message{MsgType::GET_CMD, GetType::DIP_SWITCHES}
    };

    #define MAX_STATUS_CMD_SIZE 21
    Message statusCmdQueue[MAX_STATUS_CMD_SIZE] = {
        Message{MsgType::GET_CMD, GetType::DATETIME_FIRMWARE},
        Message{MsgType::GET_CMD, GetType::DEFROST_STATE},
        Message{MsgType::GET_CMD, GetType::ERROR_STATE},
        Message{MsgType::GET_CMD, GetType::COMPRESSOR_FREQUENCY},
        Message{MsgType::GET_CMD, GetType::DHW_STATE},
        Message{MsgType::GET_CMD, GetType::HEATING_POWER},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_CONFIG},
        Message{MsgType::GET_CMD, GetType::SH_TEMPERATURE_STATE},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_A},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_B},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_C},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_D},
        Message{MsgType::GET_CMD, GetType::EXTERNAL_STATE},
        Message{MsgType::GET_CMD, GetType::ACTIVE_TIME},
        Message{MsgType::GET_CMD, GetType::PUMP_STATUS_A},
        Message{MsgType::GET_CMD, GetType::PUMP_STATUS_B},
        Message{MsgType::GET_CMD, GetType::FLOW_RATE},
        Message{MsgType::GET_CMD, GetType::MODE_FLAGS_A},
        Message{MsgType::GET_CMD, GetType::MODE_FLAGS_B},
        Message{MsgType::GET_CMD, GetType::ENERGY_USAGE},
        Message{MsgType::GET_CMD, GetType::ENERGY_DELIVERY}
    };

    // Our status list plus every remaining payload type a Procon adapter asks for.
    #define MAX_PROXY_STATUS_CMD_SIZE 35
    Message proxyStatusCmdQueue[MAX_PROXY_STATUS_CMD_SIZE] = {
        Message{MsgType::GET_CMD, GetType::DATETIME_FIRMWARE},
        Message{MsgType::GET_CMD, GetType::DEFROST_STATE},
        Message{MsgType::GET_CMD, GetType::ERROR_STATE},
        Message{MsgType::GET_CMD, GetType::COMPRESSOR_FREQUENCY},
        Message{MsgType::GET_CMD, GetType::DHW_STATE},
        Message{MsgType::GET_CMD, GetType::HEATING_POWER},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_CONFIG},
        Message{MsgType::GET_CMD, GetType::SH_TEMPERATURE_STATE},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_A},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_B},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_C},
        Message{MsgType::GET_CMD, GetType::TEMPERATURE_STATE_D},
        Message{MsgType::GET_CMD, GetType::EXTERNAL_STATE},
        Message{MsgType::GET_CMD, GetType::ACTIVE_TIME},
        Message{MsgType::GET_CMD, GetType::PUMP_STATUS_A},
        Message{MsgType::GET_CMD, GetType::PUMP_STATUS_B},
        Message{MsgType::GET_CMD, GetType::FLOW_RATE},
        Message{MsgType::GET_CMD, GetType::MODE_FLAGS_A},
        Message{MsgType::GET_CMD, GetType::MODE_FLAGS_B},
        Message{MsgType::GET_CMD, GetType::ENERGY_USAGE},
        Message{MsgType::GET_CMD, GetType::ENERGY_DELIVERY},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x06},
        Message{MsgType::GET_CMD, GetType::DIP_SWITCHES},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x17},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x18},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x19},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1A},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1B},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1C},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1D},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1E},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x1F},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x20},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x27},
        Message{MsgType::GET_CMD, GetType::UNKNOWN_0x29}
    };

    struct ServiceCodeRuntime {
        Status::REQUEST_CODE Request;
        bool IsOutdoorExtendedThermistor{false};
        uint32_t SecondsBetweenCalls{0};
        std::chrono::time_point<std::chrono::steady_clock> LastAttempt{};
        // When the unit last ignored this code: asking again sooner only burns
        // seconds the attached adapter is waiting for.
        std::chrono::time_point<std::chrono::steady_clock> LastSilence{};
    };

    #define MAX_SERVICE_CODE_CMD_SIZE 6
    ServiceCodeRuntime serviceCodeCmdQueue[MAX_SERVICE_CODE_CMD_SIZE] = {
        ServiceCodeRuntime{Status::REQUEST_CODE::COMPRESSOR_STARTS, false, 60*60, std::chrono::steady_clock::now() - std::chrono::seconds(60*60)},
        ServiceCodeRuntime{Status::REQUEST_CODE::TH4_DISCHARGE_TEMP, true, 0, std::chrono::steady_clock::time_point{}},
        ServiceCodeRuntime{Status::REQUEST_CODE::TH3_LIQUID_PIPE1_TEMP, true, 0, std::chrono::steady_clock::time_point{}},
        ServiceCodeRuntime{Status::REQUEST_CODE::TH6_2_PHASE_PIPE_TEMP, true, 0, std::chrono::steady_clock::time_point{}},
        //ServiceCodeRuntime{Status::REQUEST_CODE::TH32_SUCTION_PIPE_TEMP, true, 0, std::chrono::steady_clock::time_point{}},
        //ServiceCodeRuntime{Status::REQUEST_CODE::TH8_HEAT_SINK_TEMP, true, 0, std::chrono::steady_clock::time_point{}},
        ServiceCodeRuntime{Status::REQUEST_CODE::DISCHARGE_SUPERHEAT, true, 0, std::chrono::steady_clock::time_point{}},
        //ServiceCodeRuntime{Status::REQUEST_CODE::SUB_COOL, true, 0, std::chrono::steady_clock::time_point{}},
        ServiceCodeRuntime{Status::REQUEST_CODE::FAN_SPEED, false, 2*60, std::chrono::steady_clock::time_point{}}
    };

    bool EcodanHeatpump::dispatch_next_status_cmd()
    {
        // A poll on top of the CONNECT exchange is what stops the handshake from ever completing.
        if (handshake_in_flight())
            return true;

        if (!handle_active_request_codes())
            return false;

        // The service code rotation below runs in proxy mode too and feeds
        // activeRequestCode, dispatched via handle_active_request_codes() above.
        
        auto static cmdIndex = 0;
        auto static serviceCodeCmdIndex = 0;
        auto static loopIndex = 0;

        loopIndex = (loopIndex + 1) % MAX_STATUS_CMD_SIZE;

        // An attached adapter outranks a service code: dispatch_next_cmd() holds
        // its requests for the whole exchange, and a code the unit ignores costs
        // the adapter its command timeout.
        if (proxy_available() && !cmdQueue.empty())
            return true;

        // only execute when we have sensors and a ftc version is known, since ftc7 gets a lot for free
        if (hasRequestCodeSensors && requestCodesEnabled && this->shadow_connected() && loopIndex == 0) {
            int counter = 0;
            while (counter <= MAX_SERVICE_CODE_CMD_SIZE && activeRequestCode == Status::REQUEST_CODE::NONE) {
                counter++;
                serviceCodeCmdIndex = (serviceCodeCmdIndex + 1) % MAX_SERVICE_CODE_CMD_SIZE;
                auto& request = serviceCodeCmdQueue[serviceCodeCmdIndex];

                // check if svc code should be executed
                if (status.ReportsExtendedOutdoorUnitThermistors && request.IsOutdoorExtendedThermistor)
                    continue;

                // A minute of quiet before asking a code the unit ignored.
                if (std::chrono::steady_clock::now() - request.LastSilence < std::chrono::seconds(60))
                    continue;

                if (request.SecondsBetweenCalls > 0) {
                    auto allow_run = std::chrono::steady_clock::now() - request.LastAttempt > std::chrono::seconds(request.SecondsBetweenCalls);
                    if (!allow_run) // skip and handle next service call 
                        continue;

                    serviceCodeCmdQueue[serviceCodeCmdIndex].LastAttempt = std::chrono::steady_clock::now();
                } 
                activeRequestCode = serviceCodeCmdQueue[serviceCodeCmdIndex].Request;
                activeRequestCodeRetries = 0; 
            }
            //ESP_LOGE(TAG, "Active svc: %d", static_cast<int16_t>(activeRequestCode));
            return true;
        }
        // With the adapter attached this poll is what keeps the cache fresh: one
        // entry per interval, and never on top of traffic that owns the bus.
        const bool proxy_mode = proxy_available();
        if (proxy_mode)
        {
            if (activeRequestCode != Status::REQUEST_CODE::NONE || request_in_flight() ||
                millis() - last_proxy_status_poll_ms_ < PROXY_POLL_INTERVAL_MS)
                return true;

            last_proxy_status_poll_ms_ = millis();
        }

        const bool initial = !initialCmdCompleted();
        cmdIndex = (cmdIndex + 1) % (proxy_mode ? MAX_PROXY_STATUS_CMD_SIZE
                                                : (initial ? MAX_INITIAL_CMD_SIZE : MAX_STATUS_CMD_SIZE));
        auto& cmd = proxy_mode ? proxyStatusCmdQueue[cmdIndex]
                               : (initial ? initialCmdQueue[cmdIndex] : statusCmdQueue[cmdIndex]);
        if (!serial_tx(cmd))
        {
            ESP_LOGI(TAG, "Unable to dispatch status update request, flushing queued requests...");
            cmdIndex = 0;
            serviceCodeCmdIndex = 0;
            reset_connection();
            return false;
        }
        return true;
    }

    bool EcodanHeatpump::handle_active_request_codes() {

        const unsigned long REQUEST_RETRY_INTERVAL = 1*1000; 
        static unsigned long last_svc_request_time = 0;

        if (this->shadow_connected() && this->requestCodesEnabled && activeRequestCode != Status::REQUEST_CODE::NONE) {
            unsigned long current_time = millis();
            if (current_time - last_svc_request_time >= REQUEST_RETRY_INTERVAL) {
                
                // Abort if we have exceeded the maximum number of retries. Every
                // attempt holds a waiting adapter request for a second, so a
                // waiting frame cuts the budget to two.
                if (activeRequestCodeRetries >= (cmdQueue.empty() ? 10 : 2)) {
                    ESP_LOGW(TAG, "Service request code %d aborted after %d retries without valid data.",
                             static_cast<int16_t>(activeRequestCode), activeRequestCodeRetries);
                    for (auto& silent : serviceCodeCmdQueue)
                        if (silent.Request == activeRequestCode)
                            silent.LastSilence = std::chrono::steady_clock::now();
                    activeRequestCode = Status::REQUEST_CODE::NONE;
                    activeRequestCodeRetries = 0;
                    return true; // Unblock normal polling loop
                }

                ESP_LOGD(TAG, "Sending active service request (code %d, attempt %d)...", static_cast<int16_t>(activeRequestCode), activeRequestCodeRetries + 1);
                Message svc_cmd{MsgType::GET_CMD, GetType::SERVICE_REQUEST_CODE, static_cast<int16_t>(activeRequestCode)};
                if (!serial_tx(svc_cmd))
                {
                    ESP_LOGI(TAG, "Unable to dispatch status update request, flushing queued requests...");
                    reset_connection();
                    return false;
                }
                last_svc_request_time = current_time;
                activeRequestCodeRetries++;
            }

            return false;
        }
        return true; 
    }

    bool EcodanHeatpump::dispatch_next_cmd()
    {
        if (cmdQueue.empty())
        {
            return true;
        }

        // Nothing may be sent while the pump is answering our CONNECT.
        if (handshake_in_flight())
        {
            return true;
        }

        // A SET keeps its distance from a service-code exchange: its SET_RES is
        // attributed by ordering. Slave frames wait too, GETs included: the FTC
        // drops its outdoor unit fetch when another request comes between the
        // asks. Held frames stay queued, unsent, without spending retries.
        if (requestCodesEnabled && activeRequestCode != Status::REQUEST_CODE::NONE &&
            (cmdQueue.front().message.type() == MsgType::SET_CMD || cmdQueue.front().from_slave))
        {
            return true;
        }

        QueuedCommand& pending_cmd = cmdQueue.front();

        // Without a session there is no ack to win, and a queue of parked frames must not crowd out the handshake.
        if (pending_cmd.from_slave && !bus_usable()) {
            if (millis() - pending_cmd.queued_ms < SLAVE_CMD_TTL_MS) {
                return true;
            }
            ESP_LOGW(TAG, "No heatpump session, discarding slave %s 0x%02X",
                     pending_cmd.message.type() == MsgType::SET_CMD ? "SET" : "GET",
                     pending_cmd.message.payload_type<uint8_t>());
            cmdQueue.pop_front();
            return true;
        }

        const unsigned long CMD_TIMEOUT_MS = 1000;
        if (pending_cmd.last_sent_time != 0 && (millis() - pending_cmd.last_sent_time < CMD_TIMEOUT_MS)) {
            return true;
        }
        if (pending_cmd.retries >= pending_cmd.max_retries) {
            ESP_LOGE(TAG, "Command failed after %d retries. Discarding.", pending_cmd.max_retries);
            cmdQueue.pop_front();
            return true;
        }

        if (pending_cmd.last_sent_time != 0) {
            ESP_LOGW(TAG, "Command timed out. Retrying (attempt %d/%d)...[%d]", pending_cmd.retries + 1, pending_cmd.max_retries, cmdQueue.size());
        }


        if (!serial_tx(pending_cmd.message, pending_cmd.from_slave)) {
            ESP_LOGE(TAG, "Failed to send command to serial.");
            reset_connection();
            return false;
        }

        pending_cmd.retries++;
        pending_cmd.last_sent_time = millis();
        
        return true;
    }

    // From the moment our CONNECT leaves until its answer lands, or the window closes.
    bool EcodanHeatpump::handshake_in_flight()
    {
        if (connected || connect_sent_ms_ == 0)
            return false;
        if (millis() - connect_sent_ms_ < CONNECT_HANDSHAKE_MS)
            return true;

        connect_sent_ms_ = 0;
        return false;
    }

    bool EcodanHeatpump::begin_connect()
    {
        Message cmd{MsgType::CONNECT_CMD};
        uint8_t payload[2] = {0xCA, 0x01};
        cmd.write_payload(payload, sizeof(payload));
        last_session_cmd_connect_.store(true);

        ESP_LOGI(TAG, "Attempt to tx CONNECT_CMD!");
        if (!serial_tx(cmd))
        {
            ESP_LOGI(TAG, "Failed to tx CONNECT_CMD!");
            return false;
        }

        connect_sent_ms_ = millis();
        return true;
    }

    bool EcodanHeatpump::disconnect()
    {
        if (proxy_available())
            return true;

        Message cmd{MsgType::CONNECT_CMD};
        uint8_t payload[2] = {0xCA, 0x02};
        cmd.write_payload(payload, sizeof(payload));

        ESP_LOGI(TAG, "Attempt to tx DISCONNECT_CMD!");
        last_session_cmd_connect_.store(false);
        if (!serial_tx(cmd))
        {
            ESP_LOGI(TAG, "Failed to tx DISCONNECT_CMD!");
            return false;
        }

        return true;
    }

}}
