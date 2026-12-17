#include "optimizer.h"
#include <algorithm>
#include <cmath>


namespace esphome
{
    namespace optimizer
    {
        // Oil return boost — manufacturer practice for inverter heat pumps: after the
        // compressor has run long at low frequency, oil migrates out of the compressor
        // and stays in the circuit. Manufacturers respond by raising the compressor to a preset
        // oil-return frequency for a few minutes.
        //
        // Monobloc units (dip SW1-7 ON) are excluded: the refrigerant charge and
        // hydraulic module live side by side, circuit lengths are minimal

        static constexpr const char *OIL_TAG = "oil_return";

        static constexpr uint32_t OIL_MIN_INTERVAL_MS   = 12u * 3600u * 1000u; // fixed, not editable
        static constexpr uint32_t OIL_RESET_OFF_MS      = 10u * 60u * 1000u;   // stopped 10 min → restart ramp returns oil
        static constexpr uint32_t OIL_MAX_SAMPLE_DT_MS  = 120u * 1000u;        // ignore stale/bus-down gaps

        void Optimizer::oil_return_check() {
            if (this->state_.ecodan_instance == nullptr) return;
            auto &status = this->state_.ecodan_instance->get_status();
            const uint32_t now = millis();

            auto num_val = [](esphome::number::Number *n, float fallback) {
                return (n != nullptr && !std::isnan(n->state)) ? n->state : fallback;
            };
            const bool monobloc = status.is_monobloc();
            // A compressor cap forbids the very Hz step-up this boost asks for, so it stays armed-off.
            const bool capped = this->state_.ecodan_instance->get_capacity_limit() < 100;
            const bool enabled = !monobloc && !capped &&
                this->state_.oil_return_enabled != nullptr && this->state_.oil_return_enabled->state;
            const float low_hz     = num_val(this->state_.oil_return_low_freq, 32.0f);
            const float low_hours  = num_val(this->state_.oil_return_low_hours, 6.0f);
            const float dur_min    = num_val(this->state_.oil_return_duration_min, 8.0f);
            const float delta_k    = num_val(this->state_.oil_return_flow_delta_k, 4.0f);

            // Boost finished, or cancelled (switch off / monobloc detected) → restore normal control.
            if (this->oil_boost_until_ms_ != 0 &&
                (now >= this->oil_boost_until_ms_ || !enabled)) {
                if (now >= this->oil_boost_until_ms_)
                    ESP_LOGI(OIL_TAG, "Oil return boost finished — flow targets back under normal control.");
                else
                    ESP_LOGI(OIL_TAG, "Oil return boost cancelled (disabled).");
                this->oil_boost_until_ms_ = 0;
                this->oil_boost_floor_z1_ = NAN;
                this->oil_boost_floor_z2_ = NAN;
                this->oil_low_speed_hours_ = 0.0f;
            }

            uint32_t dt_ms = 0;
            if (this->oil_last_sample_ms_ != 0 && now > this->oil_last_sample_ms_) {
                dt_ms = std::min(now - this->oil_last_sample_ms_, OIL_MAX_SAMPLE_DT_MS);
            }
            this->oil_last_sample_ms_ = now;

            const bool heating    = status.Operation == esphome::ecodan::Status::OperationMode::HEAT_ON;
            const bool compressor = this->is_compressor_active(status);
            const bool busy       = status.DefrostActive || this->is_dhw_active(status);
            const bool low_speed  = enabled && heating && compressor && !busy &&
                                    status.CompressorFrequency < low_hz;

            if (!enabled) {
                this->oil_low_speed_hours_ = 0.0f;
            } else if (low_speed) {
                this->oil_low_speed_hours_ += dt_ms / 3600000.0f;
                this->oil_last_low_speed_ms_ = now;
            } else if (!compressor || !heating || busy) {
                // The circuit only cleans itself while the compressor stops and restarts;
                // a long stop means the next start ramp already did the job.
                if (this->oil_last_low_speed_ms_ != 0 &&
                    (int32_t) (now - this->oil_last_low_speed_ms_) > (int32_t) OIL_RESET_OFF_MS) {
                    if (this->oil_low_speed_hours_ > 0.0f)
                        ESP_LOGD(OIL_TAG, "Compressor stopped >10 min — low-speed accumulator reset.");
                    this->oil_low_speed_hours_ = 0.0f;
                    this->oil_last_low_speed_ms_ = 0;
                }
            } else {
                // Running at or above the threshold: oil is being carried back already.
                if (this->oil_low_speed_hours_ > 0.0f)
                    ESP_LOGD(OIL_TAG, "Compressor back to %u Hz — low-speed accumulator reset.",
                             status.CompressorFrequency);
                this->oil_low_speed_hours_ = 0.0f;
            }

            if (enabled && !this->oil_boost_active_() && low_speed &&
                this->oil_low_speed_hours_ >= low_hours) {

                if (this->oil_last_boost_start_ms_ != 0 &&
                    (int32_t) (now - this->oil_last_boost_start_ms_) < (int32_t) OIL_MIN_INTERVAL_MS) {
                    ESP_LOGD(OIL_TAG, "Oil return due but within the 12 h minimum interval — waiting.");
                } else {
                    float floor_z1 = NAN, floor_z2 = NAN;
                    if (status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_1) &&
                        !std::isnan(status.Zone1FlowTemperatureSetPoint))
                        floor_z1 = std::min(status.Zone1FlowTemperatureSetPoint + delta_k,
                                            this->get_flow_limits(OptimizerZone::ZONE_1).max);
                    if (status.has_independent_zone_temps() &&
                        status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_2) &&
                        !std::isnan(status.Zone2FlowTemperatureSetPoint))
                        floor_z2 = std::min(status.Zone2FlowTemperatureSetPoint + delta_k,
                                            this->get_flow_limits(OptimizerZone::ZONE_2).max);

                    if (std::isnan(floor_z1) && std::isnan(floor_z2)) {
                        ESP_LOGD(OIL_TAG, "Oil return due but no zone is in Auto-Adaptive heating — nothing to boost.");
                    } else {
                        this->oil_boost_floor_z1_ = floor_z1;
                        this->oil_boost_floor_z2_ = floor_z2;
                        this->oil_boost_until_ms_ = now + (uint32_t) (dur_min * 60u * 1000u);
                        this->oil_last_boost_start_ms_ = now;
                        ESP_LOGI(OIL_TAG,
                                 "Oil return boost: %.1f h of low-speed (<%.0f Hz) heating — lifting flow to %.1f°C for %d min.",
                                 this->oil_low_speed_hours_, low_hz,
                                 std::isnan(floor_z1) ? floor_z2 : floor_z1, (int) dur_min);
                    }
                }
            }

            if (this->state_.oil_return_active != nullptr)
                this->state_.oil_return_active->publish_state(this->oil_boost_active_());
            if (this->state_.oil_return_low_speed_hours != nullptr)
                this->state_.oil_return_low_speed_hours->publish_state(
                    round(this->oil_low_speed_hours_ * 10.0f) / 10.0f);
        }

    } // namespace optimizer
} // namespace esphome
