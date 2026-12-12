#include "ecodan.h"

namespace esphome {
namespace ecodan 
{
    // proxy serial communicatioons
    const uint8_t connect_request[] = { 0xfc, 0x5a, 0x02, 0x7a, 0x02, 0xca, 0x01, 0x5d};
    const uint8_t connect_response[] = { 0xfc, 0x7a, 0x02, 0x7a, 0x01, 0x00, 0x09 };
    const uint8_t first_request[] = { 0x02, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x02 };
    const uint8_t expected_first_response[] = { 0x02, 0xff, 0xff, 0x80, 0x00, 0x00, 0x0a, 0x01, 0x00, 0x40, 0x00, 0x00, 0x06, 0x02, 0x7a, 0x00, 0x00, 0xb5 };
    const uint8_t second_request[] = { 0x02, 0xff, 0xff, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00 };
    const uint8_t expected_second_response[] = { 0x02, 0xff, 0xff, 0x81, 0x00, 0x00, 0x00, 0x81 };
    const uint8_t keep_alive_request[] = { 0xfc, 0x41, 0x02, 0x7a, 0x10, 0x34, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xfd };
    const uint8_t keep_alive_response[] = { 0xfc, 0x61, 0x02, 0x7a, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13 };

    const uint8_t ack_response[] = { 0xfc, 0x61, 0x02, 0x7a, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13 };

    void EcodanHeatpump::process_serial_byte(uint8_t byte, Message& buffer, bool is_proxy_message) {

        if (buffer.get_write_offset() == 0) {
            bool skip_byte = is_proxy_message ? (byte != HEADER_MAGIC_A1 && byte != HEADER_MAGIC_A2) : (byte != HEADER_MAGIC_A1);
            if (skip_byte) {
                return;
            }
            else if (is_proxy_message && !this->slaveDetected) {
                this->slaveDetected = true;
            }
        }

        buffer.append_byte(byte);

        if (buffer.get_write_offset() == buffer.header_size() && !buffer.verify_header()) {
            //ESP_LOGW(TAG, "Invalid packet header. Discarding message.");
            buffer.reset();
            return;
        }

        if (buffer.get_write_offset() == buffer.size()) {
                if (buffer.type() == MsgType::SET_CMD && is_proxy_message)
                    ESP_LOGW("ecodan.diag", "slave SET in: pt=0x%02X ignore=%d",
                             static_cast<uint8_t>(buffer.payload_type<uint8_t>()), (int)this->ignoreSlaveCMDs);
            if (buffer.verify_checksum()) {
                if (is_proxy_message) { // proxy comm

                    if (this->ignoreSlaveCMDs) {
                        switch (buffer.payload_type<SetType>())
                        {
                        case SetType::BASIC_SETTINGS:
                        case SetType::ROOM_SETTINGS:
                            // send ack and drop cmd
                            proxy_uart_->write_array(ack_response, sizeof(ack_response));
                            buffer.reset();
                            ESP_LOGW("ecodan.diag", "slave SET acked locally (dropped)");
                            //ESP_LOGD(TAG, "Dropping slave cmd");
                            return;
                        case SetType::CONTROLLER_SETTING:
                        case SetType::REMOTE_ROOM_SETTINGS:
                        default:
                            // not a slave cmd we drop -- fall through to normal proxy forwarding below
                            break;
                        }
                    }
                    

                    if (buffer.matches(first_request, sizeof(first_request))) {
                        proxy_uart_->write_array(expected_first_response, sizeof(expected_first_response));
                        //ESP_LOGD(TAG, "Handshake: First request detected, sending response.");
                        buffer.reset();
                        return;
                    }
                    if (buffer.matches(second_request, sizeof(second_request))) {
                        proxy_uart_->write_array(expected_second_response, sizeof(expected_second_response));
                        //ESP_LOGD(TAG, "Handshake: Second request detected, sending response. Handshake complete!");
                        buffer.reset();
                        return;
                    }
                    if (buffer.matches(connect_request, sizeof(connect_request))) {
                        proxy_uart_->write_array(connect_response, sizeof(connect_response));
                        //ESP_LOGD(TAG, "Connect frame from proxy interface answered locally.");
                        buffer.reset();
                        return;
                    }

                    if (buffer.matches(keep_alive_request, sizeof(keep_alive_request))) {
                        proxy_uart_->write_array(keep_alive_response, sizeof(keep_alive_response));
                        //ESP_LOGD(TAG, "keep alive request detected");
                        buffer.reset();
                        return;
                    }

                    if (this->proxyBridgeMode.load()) {
                        // Asgard master: no slave frame ever reaches the heat pump
                        bridge_handle_slave_frame(buffer);
                        buffer.reset();
                        return;
                    }

                    // Proxy GETs are answered from the response cache
                    // immediately
                    if (buffer.type() == MsgType::GET_CMD ||
                        buffer.type() == MsgType::GET_CONFIGURATION) {
                        uint8_t cached_length = 0;
                        const uint8_t* cached = response_cache_.lookup(buffer.buffer(), buffer.get_write_offset(), &cached_length);
                        if (cached != nullptr) {
                            ESP_LOGD(TAG, "MITM replay for GET 0x%02X", static_cast<uint8_t>(buffer.payload_type<GetType>()));
                            proxy_uart_->write_array(cached, cached_length);
                            buffer.reset();
                            return;
                        }
                    }

                    // proxy full packet only
                    if (xSemaphoreTake(this->uart_tx_mutex_, (TickType_t)10) == pdTRUE) {
                        // the mode is switched under this mutex: never forward into Asgard master
                        if (!this->proxyBridgeMode.load())
                            this->uart_->write_array(buffer.buffer(), buffer.get_write_offset());
                        xSemaphoreGive(this->uart_tx_mutex_);
                    }

                } else { // FTC comm
                    // Our outstanding request got its answer: close the
                    // bus-owning window. Note a response to the proxy's own
                    // identical request can be consumed here as well; that
                    // only costs the proxy one retry, it never sees wrong data.
                    const bool matching_response = request_in_flight() &&
                        pending_res_type_.load() == static_cast<uint8_t>(buffer.type()) &&
                        buffer.payload_type<uint8_t>() == pending_payload_type_.load();
                    if (matching_response)
                        clear_request_pending();

                    // Learn every slave answer, proxy-initiated ones included.
                    response_cache_.fill(buffer.buffer(), buffer.get_write_offset());

                    // Own GET answers are not mirrored back: the proxy never
                    // asked for them. SET acks keep being mirrored as before.
                    if (this->proxyBridgeMode.load())
                        bridge_late_answer(buffer);  // Asgard master: nothing else goes to the slave
                    else if (this->proxy_available() && !(matching_response && buffer.type() == MsgType::GET_RES))
                        this->proxy_uart_->write_array(buffer.buffer(), buffer.get_write_offset());
                    // enqueue full packet 
                    if (uxQueueSpacesAvailable(this->rx_message_queue_) == 0) {
                        Message discarded_message;
                        xQueueReceive(this->rx_message_queue_, &discarded_message, (TickType_t)0);
                        //ESP_LOGW(TAG, "Message queue was full. Discarded oldest message.");
                    }
                    xQueueSend(this->rx_message_queue_, &buffer, (TickType_t)0);
                }
            }
            
            buffer.reset();
        }
    }

    // ---- Asgard master: serial task side -----------------------------------
    //
    // The slave only ever talks to us. GETs are answered from the response
    // cache; a miss is posted to the main loop (which asks the heat pump when
    // the bus is free) and the slave retries. SETs are acked at once and
    // posted to the main loop, which decodes them into our own setters
    // (slave_set.h). Nothing here writes to the heat pump.

    void EcodanHeatpump::bridge_handle_slave_frame(Message& buffer) {
        this->slaveWaitResType = 0;  // any new slave frame supersedes the one it waited on

        switch (buffer.type())
        {
        case MsgType::GET_CMD:
        case MsgType::GET_CONFIGURATION: {
            uint8_t cached_length = 0;
            const uint8_t* cached = response_cache_.lookup(buffer.buffer(), buffer.get_write_offset(), &cached_length, BRIDGE_STALE_MS);
            // a service code answer with status 0 means "not ready yet": ask again
            if (cached != nullptr && cached_length > HEADER_SIZE_A + 3 &&
                cached[HEADER_SIZE_A] == static_cast<uint8_t>(GetType::SERVICE_REQUEST_CODE) && cached[HEADER_SIZE_A + 3] == 0)
                cached = nullptr;
            if (cached != nullptr) {
                proxy_uart_->write_array(cached, cached_length);
                return;
            }
            uint8_t type;
            uint16_t sub;
            ResponseCache::key(buffer.buffer(), buffer.get_write_offset(), &type, &sub);
            if (type == 0)
                return;
            if (this->relay_queue_ == nullptr || xQueueSend(this->relay_queue_, &buffer, (TickType_t)0) != pdTRUE) {
                ESP_LOGW(TAG, "bridge: relay queue full, slave GET 0x%02X not relayed", type);
                return;
            }
            this->slaveWaitResType = static_cast<uint8_t>(buffer.type() == MsgType::GET_CMD ? MsgType::GET_RES : MsgType::CONFIGURATION_RES);
            this->slaveWaitType = type;
            this->slaveWaitSub = sub;
            this->slaveWaitMs = millis();
            return;
        }
        case MsgType::SET_CMD:
            // acked at once; the main loop decodes it and applies it through our own setters
            proxy_uart_->write_array(ack_response, sizeof(ack_response));
            // MELCloud's other keep-alive: a controller frame with no flag set
            // (e.g. FC 41 02 7A 10 34 00 01 00..00 FE every 2 min). Nothing to apply.
            if (buffer.payload_type<SetType>() == SetType::CONTROLLER_SETTING && buffer[1] == 0) {
                ESP_LOGD(TAG, "bridge: slave keep-alive (controller frame, no flags) acked");
                return;
            }
            if (this->relay_queue_ == nullptr || xQueueSend(this->relay_queue_, &buffer, (TickType_t)0) != pdTRUE)
                ESP_LOGW(TAG, "bridge: relay queue full, slave SET 0x%02X acked but dropped",
                         static_cast<uint8_t>(buffer.payload_type<uint8_t>()));
            return;
        case MsgType::CONNECT_CMD:
            // e.g. a slave disconnect: our own session stays up
            proxy_uart_->write_array(connect_response, sizeof(connect_response));
            return;
        default:
            return;
        }
    }

    // FTC answer while in Asgard master: if it is what the slave asked last
    // (nothing sent since, under BRIDGE_LATE_ANSWER_MS), hand it over as a
    // slow heat pump would have.
    void EcodanHeatpump::bridge_late_answer(Message& buffer) {
        if (this->slaveWaitResType == 0 || !this->proxy_uart_ ||
            static_cast<uint8_t>(buffer.type()) != this->slaveWaitResType)
            return;
        if (millis() - this->slaveWaitMs >= BRIDGE_LATE_ANSWER_MS) {
            this->slaveWaitResType = 0;
            return;
        }
        uint8_t type;
        uint16_t sub;
        ResponseCache::key(buffer.buffer(), buffer.get_write_offset(), &type, &sub);
        if (type != this->slaveWaitType || sub != this->slaveWaitSub)
            return;
        this->slaveWaitResType = 0;
        this->proxy_uart_->write_array(buffer.buffer(), buffer.get_write_offset());
    }

    void EcodanHeatpump::serial_io_task() {
        static Message rx_buffer_;
        static Message proxy_rx_buffer_;

        while (true) {
            if (this->io_pause_.load()) {
                // Reboot in progress: the uart drivers are about to be
                // deleted; stay parked until the chip restarts.
                this->io_paused_ack_.store(true);
                vTaskDelay(portMAX_DELAY);
            }
            // handle proxy port (slave -> ftc)
            if (this->proxy_uart_ && this->uart_) {
                if (this->proxy_uart_->available() > 0) {
                    proxy_ping();
                    uint8_t current_byte;

                    while (this->proxy_uart_->available() > 0) {        
                        this->proxy_uart_->read_byte(&current_byte);
                        process_serial_byte(current_byte, proxy_rx_buffer_, true);
                    }
                }
            }

            // handle ftc port (ftc -> slave)
            if (this->uart_ && this->uart_->available() > 0) {
                uint8_t current_byte;
                while (this->uart_->available() > 0) {
                    this->uart_->read_byte(&current_byte);

                    // timing is off when we buffer full package on the proxy uart.
                    // if (this->proxy_available())
                    //     this->proxy_uart_->write_byte(current_byte);
                    process_serial_byte(current_byte, rx_buffer_, false);
                }
            }
            // yield
            vTaskDelay(1); 
        }
    }    

    bool EcodanHeatpump::serial_tx(Message& msg)
    {
        if (!uart_)
        {
            ESP_LOGE(TAG, "Serial connection unavailable for tx");
            return false;
        }

        msg.set_checksum();
        if (xSemaphoreTake(this->uart_tx_mutex_, (TickType_t)100) == pdTRUE) {    
            uart_->write_array(msg.buffer(), msg.size());
            xSemaphoreGive(this->uart_tx_mutex_);
            // Opens the MITM bus-owning window until our answer arrives.
            mark_request_pending(msg);
            if (this->proxyBridgeMode.load())
                bridge_expect(msg);  // Asgard master: wait for this answer before the next send
        } else {
            ESP_LOGE(TAG, "failed to acquire uart_tx_mutex");
        }
        return true;
    }
}
}
