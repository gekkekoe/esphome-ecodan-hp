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

    // Byte-spaced transmission toward the FTC/proxy port. The Procon FTC
    // consumes its RX only on UART IDLE events - one byte per IDLE, and
    // IDLE needs >= 1 byte-time (1.04 ms @ 9600 8E1) of line silence -
    // so a contiguous write_array burst delivers 1-2 bytes at most.
    // Flush + 2 ms pause per byte reproduces the inter-byte gaps of a
    // real heatpump answer.
    void EcodanHeatpump::write_proxy_spaced(const uint8_t *data, size_t len) {
        if (this->proxy_uart_ == nullptr)
            return;
        for (size_t i = 0; i < len; i++) {
            this->proxy_uart_->write_byte(data[i]);
            this->proxy_uart_->flush();
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }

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
                // The adapter's keep-alive is a CONTROLLER_SETTING SET with empty
                // fields; only a real SET is worth a warning.
                if (buffer.type() == MsgType::SET_CMD && is_proxy_message &&
                    !buffer.matches(keep_alive_request, sizeof(keep_alive_request)))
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
                            this->write_proxy_spaced(ack_response, sizeof(ack_response));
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
                        this->write_proxy_spaced(expected_first_response, sizeof(expected_first_response));
                        //ESP_LOGD(TAG, "Handshake: First request detected, sending response.");
                        buffer.reset();
                        return;
                    }
                    if (buffer.matches(second_request, sizeof(second_request))) {
                        this->write_proxy_spaced(expected_second_response, sizeof(expected_second_response));
                        //ESP_LOGD(TAG, "Handshake: Second request detected, sending response. Handshake complete!");
                        buffer.reset();
                        return;
                    }
                    if (buffer.matches(connect_request, sizeof(connect_request))) {
                        this->write_proxy_spaced(connect_response, sizeof(connect_response));
                        //ESP_LOGD(TAG, "Connect frame from proxy interface answered locally.");
                        buffer.reset();
                        return;
                    }

                    if (buffer.matches(keep_alive_request, sizeof(keep_alive_request))) {
                        this->write_proxy_spaced(keep_alive_response, sizeof(keep_alive_response));
                        //ESP_LOGD(TAG, "keep alive request detected");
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
                            this->write_proxy_spaced(cached, cached_length);
                            buffer.reset();
                            return;
                        }
                    }

                    // The slave never reaches the FTC: cache-miss GETs and SETs
                    // are parked for the main-loop sequencer, the only writer
                    // on the FTC bus. The answer lands in the response cache
                    // (the slave's retry replays from it); SET acks return via
                    // the mirror of our own SET_RES.
                    if (buffer.type() == MsgType::GET_CMD ||
                        buffer.type() == MsgType::GET_CONFIGURATION ||
                        buffer.type() == MsgType::SET_CMD) {
                        if (!enqueue_proxy_msg(buffer))
                            ESP_LOGW(TAG, "proxy queue full, dropping 0x%02X request",
                                     static_cast<uint8_t>(buffer.type()));
                        else if (buffer.type() != MsgType::SET_CMD)
                            ESP_LOGD(TAG, "GET 0x%02X cache miss, queued for poll",
                                     static_cast<uint8_t>(buffer.payload_type<uint8_t>()));
                        buffer.reset();
                        return;
                    }

                    ESP_LOGW(TAG, "unhandled proxy frame 0x%02X, dropped: %s",
                             static_cast<uint8_t>(buffer.type()),
                             buffer.debug_dump_packet().c_str());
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
                    if (this->proxy_available() && !(matching_response && buffer.type() == MsgType::GET_RES))
                        this->write_proxy_spaced(buffer.buffer(), buffer.get_write_offset());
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
        } else {
            ESP_LOGE(TAG, "failed to acquire uart_tx_mutex");
        }
        return true;
    }
}
}
