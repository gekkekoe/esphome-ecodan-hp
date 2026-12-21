#include "ecodan.h"

namespace esphome {
namespace ecodan 
{ 

    EcodanHeatpump::EcodanHeatpump() : PollingComponent() {
        // ring buffer for messages from the uart port
        this->rx_message_queue_ = xQueueCreate(10, sizeof(Message));
        if (this->rx_message_queue_ == nullptr) {
            ESP_LOGE(TAG, "Could not create rx_message_queue");
        }

        // slave requests routed to the main-loop sequencer (single bus owner)
        this->proxy_msg_queue_ = xQueueCreate(6, sizeof(Message));
        if (this->proxy_msg_queue_ == nullptr) {
            ESP_LOGE(TAG, "Could not create proxy_msg_queue");
        }

        // write mutex uart tx
        this->uart_tx_mutex_ = xSemaphoreCreateMutex();
        if (this->uart_tx_mutex_ == nullptr) {
            ESP_LOGE(TAG, "Could not create uart_tx_mutex");
        }
    }

    void EcodanHeatpump::setup() {
        load_capacity_limit_();
        heatpumpInitialized = initialize();
        this->last_proxy_activity_ = std::chrono::steady_clock::now();

        BaseType_t task_core_id;
#if CONFIG_FREERTOS_UNICORE
        task_core_id = 0;
        ESP_LOGI(TAG, "Setup: Single Core detected. Serial task pinned to Core 0.");
#else
        int main_core_id = xPortGetCoreID();
        task_core_id = 1 - main_core_id;
        ESP_LOGI(TAG, "Setup: Dual Core detected. Main running on Core %d. Serial task pinned to Core %d.", main_core_id, task_core_id);
#endif
        // background serial io handler
        xTaskCreatePinnedToCore(
            serial_io_task_trampoline,
            "serial_io_task", 4096, this,
            configMAX_PRIORITIES - 1, &this->serial_io_task_handle_,
            task_core_id // pin to other core than esphome if available
        );
    }

    void EcodanHeatpump::on_shutdown() {
        this->io_pause_.store(true);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (!this->io_paused_ack_.load() && std::chrono::steady_clock::now() < deadline)
            vTaskDelay(pdMS_TO_TICKS(2));
        if (!this->io_paused_ack_.load())
            ESP_LOGW(TAG, "on_shutdown: serial_io_task did not acknowledge pause in time");
    }


    void EcodanHeatpump::publish_state(const std::string& sensorKey, float sensorValue) {
        auto sensor_it = sensors.find(sensorKey);
        if (sensor_it != sensors.end()) {
            sensor_it->second->publish_state(sensorValue);
        } 
        else 
        {
            ESP_LOGI(TAG, "Could not publish state of sensor '%s' with value: '%f'", sensorKey.c_str(), sensorValue);
        }
    }

    void EcodanHeatpump::publish_state(const std::string& sensorKey, const std::string& sensorValue) {        
        auto textSensor_it = textSensors.find(sensorKey);
        if (textSensor_it != textSensors.end()) {
            textSensor_it->second->publish_state(sensorValue);
        }
        else 
        {
            ESP_LOGI(TAG, "Could not publish state of sensor '%s' with value: '%s'", sensorKey.c_str(), sensorValue.c_str());
        }
    }

    void EcodanHeatpump::publish_state(const std::string& sensorKey, bool sensorValue) {
        auto binarySensor_it = binarySensors.find(sensorKey);
        if (binarySensor_it != binarySensors.end()) {
            binarySensor_it->second->publish_state(sensorValue);
        }
        else 
        {
            ESP_LOGI(TAG, "Could not publish state of sensor '%s' with value: '%d'", sensorKey.c_str(), sensorValue);
        }
    }

    void EcodanHeatpump::update() {        
        if (heatpumpInitialized)
            handle_loop();            
    }

    void EcodanHeatpump::dump_config() {
        ESP_LOGI(TAG, "config"); 
    }

    bool EcodanHeatpump::initialize()
    {
        if (!uart_) {
            ESP_LOGE(TAG, "No UART configured");
            return false;
        }

        ESP_LOGI(TAG, "Initializing HeatPump using UART %p, proxy %p", uart_, proxy_uart_);
 
        if (uart_->get_baud_rate() != 2400 ||
            uart_->get_stop_bits() != 1 ||
            uart_->get_data_bits() != 8 ||
            uart_->get_parity() != uart::UART_CONFIG_PARITY_EVEN) {
            ESP_LOGI(TAG, "UART not configured for 2400 8E1. This may not work...");
        }

        if (proxy_uart_) {    
            if ((proxy_uart_->get_baud_rate() != 2400 && proxy_uart_->get_baud_rate() != 9600) ||
                proxy_uart_->get_stop_bits() != 1 ||
                proxy_uart_->get_data_bits() != 8 ||
                proxy_uart_->get_parity() != uart::UART_CONFIG_PARITY_EVEN) {
                ESP_LOGI(TAG, "Proxy UART not configured for 2400/9600 8E1. This may not work...");
            }
        }

        if (!is_connected())
            begin_connect();

        return true;
    }

    void EcodanHeatpump::loop()
    {
        static auto last_response = std::chrono::steady_clock::now();

#if defined(USE_MDNS) && defined(USE_ESP32)
        static bool mdns_alias_applied = false;
        if (!mdns_alias_applied) {
            mdns_alias_applied = true;
            static constexpr size_t MAC_SUFFIX_LEN = 7;  // '-' plus 6 hex characters
            auto name = App.get_name();
            if (App.is_name_add_mac_suffix_enabled() && name.size() > MAC_SUFFIX_LEN) {
                size_t len = name.size() - MAC_SUFFIX_LEN;
                char alias[64];
                if (len < sizeof(alias)) {
                    memcpy(alias, name.c_str(), len);
                    alias[len] = '\0';
                    mdns_hostname_set(alias);
                }
            }
        }
#endif

        static Message received_message;
        // Get messages from queue
        while (xQueueReceive(this->rx_message_queue_, &received_message, (TickType_t)0) == pdTRUE) {
            last_response = std::chrono::steady_clock::now();
            handle_response(received_message);
            received_message.reset();
        }

        // Slave requests parked by the serial task: run them through our own
        // queues here so the main loop stays the only sender to the FTC.
        while (xQueueReceive(this->proxy_msg_queue_, &received_message, (TickType_t)0) == pdTRUE) {
            handle_proxy_message(received_message);
            received_message.reset();
        }
        
        static uint32_t last_capacity_send_ms = 0;
        if (heatpumpInitialized && is_connected()) {
            const uint32_t now_ms = millis();
            const uint32_t elapsed = now_ms - last_capacity_send_ms;
            const bool keepalive = capacity_limit_percent_ < 100;
            const bool mismatch = active_capacity_limit_known_ && get_active_capacity_limit() != capacity_limit_percent_;
            if ((keepalive && elapsed >= 60000) || (mismatch && elapsed >= 5000)) {
                last_capacity_send_ms = now_ms;
                set_capacity_limit(capacity_limit_percent_);
            }
        }

        auto now = std::chrono::steady_clock::now();
        if (now - last_response > std::chrono::seconds(60*2))
        {
            last_response = now;
            reset_connection();
            ESP_LOGW(TAG, "No reply received from the heatpump in the last 2 minutes, going to reconnect...");
        }
    }

    void EcodanHeatpump::handle_loop()
    {        
        if (!is_connected() && uart_)
        {
            // We always (re)establish our own connection to the heatpump,
            // whether or not a proxy slave is present
            static auto last_attempt = std::chrono::steady_clock::now();
            auto now = std::chrono::steady_clock::now();
            if (now - last_attempt > std::chrono::seconds(5))
            {
                last_attempt = now;
                if (!begin_connect())
                {
                    ESP_LOGI(TAG, "Failed to start heatpump connection proceedure...");
                }
            }
            if (proxy_available())
            {
                // While the slave owns status polling our queue and the
                // service code scheduler must keep running; both self-gate
                // on the shadow connection (serial cache activity).
                dispatch_next_cmd();
                dispatch_next_status_cmd();
            }
        }
        else if (is_connected())
        {
            dispatch_next_cmd();
            dispatch_next_status_cmd();
        }
    }

    bool EcodanHeatpump::is_connected()
    {
        return connected;
    }

} // namespace ecodan
} // namespace esphome
