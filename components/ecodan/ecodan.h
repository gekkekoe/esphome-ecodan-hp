#pragma once

#include <functional>
#include <string>
#include <chrono>
#include <optional>
#include <atomic>
#include <deque>

#include "esphome.h"
#include "esphome/core/component.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/climate/climate.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/select/select.h"
#include "esphome/core/preferences.h"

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
        int max_retries = 30;   // slave frames give up long before our own polling
        bool from_slave = false;  // queued by handle_proxy_message
        uint32_t queued_ms = 0;   // when it arrived: parked slave frames age out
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
        // Caps the outdoor compressor (0 = stop, 10..90, 100 = none).
        void set_capacity_limit(uint8_t percent);
        uint8_t get_capacity_limit() const { return capacity_limit_percent_; }
        uint8_t get_active_capacity_limit() const;
        bool active_capacity_limit_known() const { return active_capacity_limit_known_; }
        void set_svc_state_before_lockout(CONTROLLER_FLAG flag) { serverControlFlagBeforeLockout = flag; }
        void reset_svc_state_before_lockout() { serverControlFlagBeforeLockout.reset(); }
        void set_specific_heat_constant(float newConstant) { specificHeatConstantOverride = newConstant; }
        float get_specific_heat_constant() const { return specificHeatConstantOverride; }
        void set_polling_interval(uint32_t ms) { this->set_update_interval(ms); }
        void set_uart_parent(uart::UARTComponent *uart) { this->uart_ = uart; }
        void set_proxy_uart(uart::UARTComponent *uart) { this->proxy_uart_ = uart; }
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

        Status status;
        float temperatureStep = 0.5f;
        float specificHeatConstantOverride {NAN};
        bool connected = false;
        bool heatpumpInitialized = false;
        
        bool hasRequestCodeSensors = false;
        bool requestCodesEnabled = true;
        Status::REQUEST_CODE activeRequestCode = Status::REQUEST_CODE::NONE;
        uint8_t activeRequestCodeRetries = 0;
        static constexpr uint32_t CAPACITY_LIMIT_PREF_KEY = 0x2EC0DA11;
        void load_capacity_limit_();
        void save_capacity_limit_();
        void send_capacity_limit_();
        uint8_t normalize_capacity_limit_(uint8_t percent);
        uint8_t capacity_limit_index_(uint8_t percent);

        std::optional<CONTROLLER_FLAG> serverControlFlagBeforeLockout = {};
        uint8_t capacity_limit_percent_ = 100;
        bool active_capacity_limit_known_ = false;
        std::deque<QueuedCommand> cmdQueue;

        std::atomic<std::chrono::steady_clock::time_point> last_proxy_activity_;
        // A 35-type round at this rate matches the adapter's own sweep rate.
        static constexpr uint32_t PROXY_POLL_INTERVAL_MS = 600;
        uint32_t last_proxy_status_poll_ms_ = 0;

        static constexpr uint32_t PENDING_TIMEOUT_MS = 1000;
        std::atomic<uint8_t> pending_res_type_{0};
        std::atomic<uint8_t> pending_payload_type_{0};
        std::atomic<uint32_t> pending_sent_ms_{0};
        std::atomic<uint8_t> pending_from_slave_{0};
        ResponseCache response_cache_;
        // Our WP session is always (re)established by handle_loop; the slave
        // connecting to us needs no separate trigger.
        std::atomic<bool> last_session_cmd_connect_{false};
        // CONNECT answer window: the half-duplex bus carries nothing else until it lands.
        static constexpr uint32_t CONNECT_HANDSHAKE_MS = 1500;
        uint32_t connect_sent_ms_{0};
        // A parked slave frame the adapter has stopped waiting for is dead weight.
        static constexpr uint32_t SLAVE_CMD_TTL_MS = 5000;
        TaskHandle_t serial_io_task_handle_ = nullptr;
        std::atomic<bool> io_pause_{false};
        std::atomic<bool> io_paused_ack_{false};
        QueueHandle_t rx_message_queue_ = nullptr;
        QueueHandle_t proxy_msg_queue_ = nullptr;
        SemaphoreHandle_t uart_tx_mutex_ = nullptr;

        void on_shutdown() override;
        bool serial_tx(Message& msg, bool from_slave = false);
        
        bool disconnect();
        void reset_connection() {
            // Their acks can never arrive, and a queue that never drains keeps the next handshake off the wire.
            while (!cmdQueue.empty())
                cmdQueue.pop_front();

            // The session the adapter leans on is not ours to tear down.
            if (proxy_available())
                return;

            connected = false;
            initialCount = 0;
            disconnect();
        };
        bool initialCmdCompleted() { return initialCount == 3; };

        bool bus_usable();
        bool handshake_in_flight();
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
        void mark_request_pending(Message& msg, bool from_slave);
        void clear_request_pending();
        bool request_in_flight();
        bool shadow_connected();
        void serial_io_task();
        void process_serial_byte(uint8_t byte, Message& buffer, bool is_proxy_message);
        void write_proxy(const uint8_t *data, size_t len);
        bool enqueue_proxy_msg(Message& msg);
        void handle_proxy_message(Message& msg);
        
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
