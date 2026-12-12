#pragma once

#include <functional>
#include <string>
#include <chrono>
#include <optional>
#include <atomic>
#include <queue>

#include "esphome.h"
#include "esphome/core/component.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/climate/climate.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/select/select.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h" 
#include "freertos/semphr.h"

#if defined(USE_MDNS) && defined(USE_ESP32)
#include <cstring>
#include <mdns.h>
#endif

#include "proto.h"
#include "status.h"
#include "cache.h"

namespace esphome {
namespace ecodan 
{    
    static constexpr const char *TAG = "ecodan.component";

    struct QueuedCommand {
        Message message;
        int retries = 0;
        unsigned long last_sent_time = 0; 
    };

    class EcodanHeatpump : public PollingComponent {
    public:        
        EcodanHeatpump();
        void setup() override;
        void update() override;
        void loop() override;
        void dump_config() override;    
    
        void register_sensor(sensor::Sensor *obj, const std::string& key) {
            if (obj != nullptr)
                sensors[key] = obj;
        }

        void register_textSensor(text_sensor::TextSensor *obj, const std::string& key) {
            if (obj != nullptr) 
                textSensors[key] = obj;
        }

        void register_binarySensor(binary_sensor::BinarySensor *obj, const std::string& key) {
            if (obj != nullptr) {
                obj->publish_state(false);
                binarySensors[key] = obj;
            }
        }

        void register_select(const std::string &key, select::Select *obj) {
            if (obj != nullptr) 
                this->selects[key] = obj;
        }

        void enable_request_code_sensors() {
            hasRequestCodeSensors = true;
        }

        void enable_request_codes(bool enable) {
            requestCodesEnabled = enable;
        }

        // exposed as external component commands
        void set_ignore_slave_cmd(bool ignoreCmds) { ignoreSlaveCMDs = ignoreCmds; };
        void set_room_temperature(float value, esphome::ecodan::Zone zone);
        void set_flow_target_temperature(float value, esphome::ecodan::Zone zone);
        void set_dhw_target_temperature(float value);
        void set_dhw_mode(Status::DhwMode dhwMode);
        void set_dhw_force(bool on);
        void set_holiday(bool on);
        void set_power_mode(bool on);
        void set_hp_mode(uint8_t mode, esphome::ecodan::Zone zone);
        void set_controller_mode(CONTROLLER_FLAG flag, bool on);
        void set_mrc_mode(Status::MRC_FLAG flag);
        void set_svc_state_before_lockout(CONTROLLER_FLAG flag) { serverControlFlagBeforeLockout = flag; }
        void reset_svc_state_before_lockout() { serverControlFlagBeforeLockout.reset(); }
        void set_specific_heat_constant(float newConstant) { specificHeatConstantOverride = newConstant; }
        float get_specific_heat_constant() const { return specificHeatConstantOverride; }
        void set_polling_interval(uint32_t ms) { this->set_update_interval(ms); }
        void set_uart_parent(uart::UARTComponent *uart) { this->uart_ = uart; }
        void set_proxy_uart(uart::UARTComponent *uart) { this->proxy_uart_ = uart; }
        // proxy bus master: false = MELCloud master (passthrough), true = Asgard master (bridge).
        // At runtime (select) the main loop applies it between transactions.
        void set_proxy_bridge_mode(bool bridge);
        // Asgard master: true while another controller (ODIN) owns the flow
        // setpoint; slave flow target changes are then ignored.
        void set_flow_owned_externally(std::function<bool()> check) { this->flowOwnedExternally = check; }
        void set_dallas_zone_feed_temperature(esphome::ecodan::Zone zone, float value) {
            if (zone == esphome::ecodan::Zone::ZONE_2) status.Z2DallasFeedTemperature = value;
            else status.Z1DallasFeedTemperature = value;
        }
        void set_dallas_zone_return_temperature(esphome::ecodan::Zone zone, float value) {
            if (zone == esphome::ecodan::Zone::ZONE_2) status.Z2DallasReturnTemperature = value;
            else status.Z1DallasReturnTemperature = value;
        }
        void set_dallas_hp_feed_temperature(float value) { status.HpDallasFeedTemperature = value; }
        void set_dallas_hp_return_temperature(float value) { status.HpDallasReturnTemperature = value; }
        const Status& get_status() const { return status; }
        std::optional<CONTROLLER_FLAG> get_svc_state_before_lockout() { return serverControlFlagBeforeLockout; }

    protected:
        std::map<std::string, sensor::Sensor*> sensors;
        std::map<std::string, text_sensor::TextSensor*> textSensors;
        std::map<std::string, binary_sensor::BinarySensor*> binarySensors;
        std::map<std::string, select::Select*> selects;

        // publish func
        void publish_state(const std::string& sensorKey, float sensorValue);
        void publish_state(const std::string& sensorKey, const std::string& sensorValue);
        void publish_state(const std::string& sensorKey, bool sensorValue);

        bool begin_connect();

        bool initialize();
        void handle_loop();
        bool is_connected();        
    
    private:
        uart::UARTComponent *uart_ = nullptr;
        uart::UARTComponent *proxy_uart_ = nullptr;
        uint8_t initialCount = 0;
        bool slaveDetected = false;
        bool ignoreSlaveCMDs = false;
        std::atomic<bool> proxyBridgeMode{false};  // applied mode; written by the main loop, read by the serial task
        bool requestedBridgeMode = false;

        Status status;
        float temperatureStep = 0.5f;
        float specificHeatConstantOverride {NAN};
        bool connected = false;
        bool heatpumpInitialized = false;
        
        bool hasRequestCodeSensors = false;
        bool requestCodesEnabled = true;
        Status::REQUEST_CODE activeRequestCode = Status::REQUEST_CODE::NONE;
        uint8_t activeRequestCodeRetries = 0;

        std::optional<CONTROLLER_FLAG> serverControlFlagBeforeLockout = {};
        std::queue<QueuedCommand> cmdQueue;

        std::atomic<std::chrono::steady_clock::time_point> last_proxy_activity_;

        static constexpr uint32_t PENDING_TIMEOUT_MS = 1000;
        std::atomic<uint8_t> pending_res_type_{0};
        std::atomic<uint8_t> pending_payload_type_{0};
        std::atomic<uint32_t> pending_sent_ms_{0};
        ResponseCache response_cache_;
        // Our WP session is always (re)established by handle_loop; the slave
        // connecting to us needs no separate trigger.
        std::atomic<bool> last_session_cmd_connect_{false};
        TaskHandle_t serial_io_task_handle_ = nullptr;
        std::atomic<bool> io_pause_{false};
        std::atomic<bool> io_paused_ack_{false};
        QueueHandle_t rx_message_queue_ = nullptr;
        SemaphoreHandle_t uart_tx_mutex_ = nullptr;

        // ---- Asgard master (bridge) ----
        // The main loop is the only sender to the heat pump: one transaction
        // at a time (send, then wait for the matching answer or a timeout).
        // Writes (cmdQueue) pause reads and go one by one; reads resume
        // BRIDGE_SETTLE_MS after the last write. The slave is answered by the
        // serial task from the response cache; its SETs are decoded and
        // applied through our own setters (slave_set.h).
        static constexpr uint32_t BRIDGE_STALE_MS = 120 * 1000;         // cached answers served up to this old
        static constexpr uint32_t BRIDGE_LATE_ANSWER_MS = 2000;         // a still waiting slave gets the relayed answer
        static constexpr uint32_t BRIDGE_ANSWER_TIMEOUT_MS = 1000;
        static constexpr uint32_t BRIDGE_SETTLE_MS = 2000;
        static constexpr uint32_t BRIDGE_RELAY_MAX_AGE_MS = 5000;       // relayed GETs nobody waits for anymore
        static constexpr int BRIDGE_MAX_WRITE_RETRIES = 30;             // as dispatch_next_cmd
        static constexpr uint32_t BRIDGE_SVC_DEADLINE_MS = 30 * 1000;   // a service code exchange ends by then
        static constexpr size_t BRIDGE_MAX_RELAYED_GETS = 4;
        static constexpr size_t BRIDGE_SLAVE_SET_QUEUE_CAP = 8;  // slave SETs are dropped while cmdQueue holds this many
        static constexpr uint32_t BRIDGE_SLAVE_SET_DEDUPE_MS = 2000;
        QueueHandle_t relay_queue_ = nullptr;  // serial task -> main loop: slave GET misses and SETs
        std::function<bool()> flowOwnedExternally = nullptr;
        // main loop only
        bool bridgeWaiting = false;
        uint32_t bridgeSentMs = 0;
        uint8_t bridgeResType = 0;
        uint8_t bridgePayloadType = 0;
        bool bridgeWriteWaiting = false;  // the transaction in flight is our cmdQueue front
        bool bridgeWritePhase = false;
        bool bridgeSettling = false;  // after a write phase: no reads until BRIDGE_SETTLE_MS passed
        uint32_t bridgeSettleStart = 0;
        bool bridgeReadDue = false;
        bool bridgeRelayCredit = false;
        Status::REQUEST_CODE bridgeSvcCode = Status::REQUEST_CODE::NONE;  // exchange being timed
        uint32_t bridgeSvcStart = 0;
        uint32_t slaveRoomTargetCount = 0;  // counts applied slave room targets, so repeats still publish
        Message lastSlaveSet;               // last applied slave SET, for dropping an immediate repeat
        uint32_t lastSlaveSetMs = 0;        // 0 = none, or a command of ours came after it
        bool applyingSlaveSet = false;      // schedule_cmd() called for a slave SET
        struct RelayedGet {
            Message message;
            uint32_t queued_ms = 0;
            bool valid = false;
        };
        RelayedGet relayedGets[BRIDGE_MAX_RELAYED_GETS];
        // serial task only: the slave's last GET we could not answer yet
        uint8_t slaveWaitResType = 0;
        uint8_t slaveWaitType = 0;
        uint16_t slaveWaitSub = 0;
        uint32_t slaveWaitMs = 0;

        void on_shutdown() override;
        bool serial_tx(Message& msg);
        
        bool disconnect();
        void reset_connection() {
            if (proxy_owns_bus())
                return;

            connected = false;
            initialCount = 0;
            // Commands queued for the closed session are dead weight: their
            // acks can never arrive, so drop them instead of burning retries.
            while (!cmdQueue.empty())
                cmdQueue.pop();
            disconnect();
        };
        bool initialCmdCompleted() { return initialCount == 3; };

        bool dispatch_next_status_cmd();
        bool dispatch_next_cmd();
        bool schedule_cmd(Message& cmd);
        bool handle_active_request_codes();
        
        void handle_response(Message& res);
        void handle_get_response(Message& res);
        void handle_set_response(Message& res);
        void handle_connect_response(Message& res);

        void proxy_ping();
        bool proxy_available();
        // MELCloud master with a live slave: the slave is bus master, we only snoop
        bool proxy_owns_bus() { return !proxyBridgeMode.load() && proxy_available(); }
        void bridge_loop();
        void bridge_apply_mode(uint32_t now);
        void bridge_drain_relay_queue(uint32_t now);
        void bridge_expect(Message& msg);
        void bridge_on_answer(Message& res);
        void bridge_send_write();
        bool bridge_send_relay(uint32_t now);
        void bridge_apply_slave_set(Message& msg);
        void bridge_handle_slave_frame(Message& buffer);
        void bridge_late_answer(Message& buffer);
        void mark_request_pending(Message& msg);
        void clear_request_pending();
        bool request_in_flight();
        bool shadow_connected();
        void serial_io_task();
        void process_serial_byte(uint8_t byte, Message& buffer, bool is_proxy_message);
        
        static void serial_io_task_trampoline(void *arg) {
            static_cast<EcodanHeatpump*>(arg)->serial_io_task();
        };
    };

    class EcodanClimate : public climate::Climate, public PollingComponent  {
    public:
        EcodanClimate() { }
        void setup() override;
        void update() override;
        void control(const climate::ClimateCall &call) override;
        climate::ClimateTraits traits() override;

        // set fuctions for thermostat
        void set_target_temp_func(std::function<void(float)> target_temp_func) { set_target_temp = target_temp_func; };
        void set_get_current_temp_func(std::function<float(void)> current_temp_func) { get_current_temp = current_temp_func; };
        void set_get_target_temp_func(std::function<float(void)> target_temp_func) { get_target_temp = target_temp_func; };
        void set_status(std::function<const ecodan::Status& (void)> get_status_func) { get_status = get_status_func; };
        void set_dhw_climate_mode(bool mode) { this->dhw_climate_mode = mode; }
        void set_thermostat_climate_mode(bool mode) { this->thermostat_climate_mode = mode; }
        void set_zone_identifier(uint8_t zone_identifier) { this->climate_zone_identifier = static_cast<ClimateZoneIdentifier>(zone_identifier); }
    private:
        std::function<void(float)> set_target_temp = nullptr;
        std::function<float(void)> get_current_temp = nullptr;
        std::function<float(void)> get_target_temp = nullptr;
        std::function<const ecodan::Status& (void)> get_status = nullptr;
        bool dhw_climate_mode = false;
        bool thermostat_climate_mode = false;
        ClimateZoneIdentifier climate_zone_identifier = ClimateZoneIdentifier::SINGLE_ZONE;

        void refresh();
        void validate_target_temperature();
        void get_current_limits(float &min_limit, float &max_limit);
        std::chrono::time_point<std::chrono::steady_clock> last_update;
    };


} // namespace ecodan
} // namespace esphome
