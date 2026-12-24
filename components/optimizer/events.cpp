#include "optimizer.h"


namespace esphome
{
    namespace optimizer
    {
        using namespace esphome::ecodan;

        // Post-DHW monitoring window, allow more time for SUZ units.
        const uint32_t after_dhw_monitoring_duration_s = 8 * 60UL;

        void Optimizer::on_feed_temp_change(float actual_flow_temp, OptimizerZone zone) {
            if (std::isnan(actual_flow_temp))
                return;

            this->predictive_short_cycle_check();
            this->handle_dhw_feed_temp_(actual_flow_temp, zone);
        }

        // callbacks to monitor step down, need to keep within 1.0C else compressor will halt
        void Optimizer::handle_dhw_feed_temp_(float actual_flow_temp, OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            bool post_dhw_window = this->is_post_dhw_window(status);
            if (!this->is_dhw_active(status) && !post_dhw_window)
                return;

            // The lockout owns the setpoint while it holds.
            if (this->state_.status_short_cycle_lockout != nullptr && this->state_.status_short_cycle_lockout->state)
                return;

            if (status.should_guard_primary_feed_temp()) {
                if (zone != OptimizerZone::SINGLE)
                    return;
                zone = OptimizerZone::ZONE_1;
            } 
            else if (status.has_independent_zone_temps()) 
            {
                if (zone == OptimizerZone::SINGLE) {
                    return;
                }
            } 
            else 
            {
                if (zone != OptimizerZone::SINGLE) {
                    return;
                }
            }

            // Guard switched off: hand back the setpoint the hot-water run borrowed.
            if (!this->predictive_cycle_enabled()) {
                const float saved = (zone == OptimizerZone::ZONE_2) ? this->dhw_old_z2_setpoint_
                                                                    : this->dhw_old_z1_setpoint_;
                if (!std::isnan(saved) && !status.DefrostActive)
                    this->set_flow_temp(saved, zone);
                this->clear_dhw_follow_state_(status, zone);
                return;
            }

            if (this->is_cooling_mode(status, zone))
            {
                this->clear_dhw_follow_state_(status, zone);
                return;
            }

            float current_flow_setpoint = (zone == OptimizerZone::ZONE_2) ? status.Zone2FlowTemperatureSetPoint : status.Zone1FlowTemperatureSetPoint;
            float adjusted_flow = actual_flow_temp;

            if (this->is_dhw_active(status)) {
                const esphome::ecodan::Zone ez = (zone == OptimizerZone::ZONE_2)
                    ? esphome::ecodan::Zone::ZONE_2 : esphome::ecodan::Zone::ZONE_1;
                if (!status.is_auto_adaptive_heating(ez))
                    return;

                if (std::isnan(status.DhwFlowTemperatureSetPoint) ||
                    (status.DhwFlowTemperatureSetPoint - actual_flow_temp) > 1.0f)
                    return;

                adjusted_flow += 0.5f;
                ESP_LOGD(OPTIMIZER_TAG, "Z%d DHW: trailing flow %.2f°C (tank %.1f°C, feed %.1f°C, target %.1f°C)",
                        (zone == OptimizerZone::ZONE_2) ? 2 : 1, adjusted_flow,
                        status.get_tank_temperature(), actual_flow_temp, status.DhwFlowTemperatureSetPoint);
            }
            else if (post_dhw_window) {
                const esphome::ecodan::Zone ez = (zone == OptimizerZone::ZONE_2)
                    ? esphome::ecodan::Zone::ZONE_2 : esphome::ecodan::Zone::ZONE_1;
                if (!status.is_auto_adaptive_heating(ez))
                {
                    this->clear_dhw_follow_state_(status, zone);
                    return;
                }
                if (!status.DefrostActive && !status.is_heating_active() && !status.is_cooling_active()) {
                    // no demand, restore saved setpoint
                    float restore_val = NAN;
                    if (zone == OptimizerZone::ZONE_2) {
                        restore_val = this->dhw_old_z2_setpoint_;
                        this->dhw_old_z2_setpoint_ = NAN;
                    } else {
                        restore_val = this->dhw_old_z1_setpoint_;
                        this->dhw_old_z1_setpoint_ = NAN;
                        if (!status.has_2zones())
                            this->dhw_old_z2_setpoint_ = NAN;
                    }

                    if (std::isnan(restore_val))
                    {
                        if (std::isnan(this->dhw_old_z1_setpoint_) && std::isnan(this->dhw_old_z2_setpoint_))
                            this->dhw_post_run_expiration_ = 0;
                        return;
                    }

                    ESP_LOGD(OPTIMIZER_TAG, "Post-DHW: Heat/Cool demand gone. Restoring original setpoint Z%d: %.1f.", static_cast<uint8_t>(zone), restore_val);

                    adjusted_flow = restore_val;
                    if (std::isnan(this->dhw_old_z1_setpoint_) && std::isnan(this->dhw_old_z2_setpoint_))
                        this->dhw_post_run_expiration_ = 0;
                }
                else if (status.is_heating_active())
                {
                    // Trail only the DHW -> heating handover
                    float step_feed = this->step_limit_feed(zone);
                    if (std::isnan(step_feed) || fabs(step_feed - current_flow_setpoint) < 1.0f)
                        return;   // no stop risk: leave the setpoint alone

                    float adjusted_target = step_feed - 0.5f;

                    ESP_LOGW(OPTIMIZER_TAG, "Heating/DHW flow adjust: %.2f°C to prevent compressor stop! (setpoint: %.2f°C is %.2f°C below the step-limit feed reference)",
                            adjusted_target, current_flow_setpoint, (step_feed - current_flow_setpoint));

                    adjusted_flow = adjusted_target;
                }
                else
                {
                    // Neither heating nor cooling runs this zone (manual
                    // cooling without auto-adaptive, defrost): the following
                    // does not apply, hands off.
                    return;
                }
            }   
            else {
                bool cooling_mode = is_cooling_mode(status, zone);
                adjusted_flow = enforce_step_limit(status, zone, current_flow_setpoint, cooling_mode);
            }
    
            if (adjusted_flow != current_flow_setpoint)
            {
                set_flow_temp(adjusted_flow, zone);
            }
        }

        // Drop the DHW feed-temp following state: the saved (heating) flow
        // setpoints and, once both are gone, the post-DHW window - the same
        // closing the post-DHW restore does.
        void Optimizer::clear_dhw_follow_state_(const ecodan::Status &status, OptimizerZone zone)
        {
            if (zone == OptimizerZone::ZONE_2)
                this->dhw_old_z2_setpoint_ = NAN;
            else
            {
                this->dhw_old_z1_setpoint_ = NAN;
                if (!status.has_2zones())
                    this->dhw_old_z2_setpoint_ = NAN;
            }

            if (std::isnan(this->dhw_old_z1_setpoint_) && std::isnan(this->dhw_old_z2_setpoint_))
                this->dhw_post_run_expiration_ = 0;
        }

        bool Optimizer::set_flow_temp(float flow, OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();

            // Treat setpoints within half the 0.1°C control resolution as unchanged, so
            // float-noise between the stored setpoint and a recomputed value doesn't
            // trigger a redundant write (and log line) every cycle.
            auto differs = [](float current, float target) { return std::fabs(current - target) >= 0.05f; };

            if (status.has_independent_zone_temps())
            {
                if (zone == OptimizerZone::ZONE_1) {
                    if (status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_1) && differs(status.Zone1FlowTemperatureSetPoint, flow))
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Z1 Heat Flow -> %.1f°C (%.1f°C)", flow, status.Zone1FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_1);
                        return true;
                    }
                    else if (status.is_auto_adaptive_cooling(esphome::ecodan::Zone::ZONE_1) && differs(status.Zone1FlowTemperatureSetPoint, flow))
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Z1 Cool Flow -> %.1f°C (%.1f°C)", flow, status.Zone1FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_1);
                        return true;
                    }

                } else if (zone == OptimizerZone::ZONE_2) {
                    if (status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_2) && differs(status.Zone2FlowTemperatureSetPoint, flow))
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Z2 Heat Flow -> %.1f°C (%.1f°C)", flow, status.Zone2FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_2);
                        return true;
                    }
                    else if (status.is_auto_adaptive_cooling(esphome::ecodan::Zone::ZONE_2) && differs(status.Zone2FlowTemperatureSetPoint, flow))
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Z2 Cool Flow -> %.1f°C (%.1f°C)", flow, status.Zone2FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_2);
                       return true;
                    }
                }
            }
            else
            {
                if (differs(status.Zone1FlowTemperatureSetPoint, flow)) {
                    if (status.HeatingCoolingMode == esphome::ecodan::Status::HpMode::HEAT_FLOW_TEMP)
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Dependent Heat Flow -> %.1f°C (%.1f°C)", flow, status.Zone1FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_1);
                        return true;
                    }
                    else if (status.HeatingCoolingMode == esphome::ecodan::Status::HpMode::COOL_FLOW_TEMP)
                    {
                        ESP_LOGD(OPTIMIZER_TAG, "CMD: Set Dependent Cool Flow -> %.1f°C (%.1f°C)", flow, status.Zone1FlowTemperatureSetPoint);
                        this->state_.ecodan_instance->set_flow_target_temperature(flow, esphome::ecodan::Zone::ZONE_1);
                        return true;
                    }
                }
            }
            return false;
        }
        
        void Optimizer::on_compressor_stop()
        {
            auto &status = this->state_.ecodan_instance->get_status();

            // Only the guard's own setpoint comes back: AA recomputes it and ODIN commands it.
            const bool stand_alone_predictive = !this->aa_enabled() && !this->odin_owns_flow_setpoint() &&
                                                this->predictive_cycle_enabled();
            const bool boosted_z1 = !std::isnan(this->predictive_boost_base_z1_setpoint_);
            const bool boosted_z2 = status.has_2zones() && !std::isnan(this->predictive_boost_base_z2_setpoint_);
            if (!status.DefrostActive && stand_alone_predictive && (boosted_z1 || boosted_z2))
            {
                if (boosted_z1)
                {
                    ESP_LOGD(OPTIMIZER_CYCLE_TAG, "Restoring Z1 flow setpoint %.1f°C after predictive boost.",
                        this->predictive_boost_base_z1_setpoint_);
                    this->state_.ecodan_instance->set_flow_target_temperature(this->predictive_boost_base_z1_setpoint_, esphome::ecodan::Zone::ZONE_1);
                    this->predictive_boost_base_z1_setpoint_ = NAN;
                }
                if (boosted_z2)
                {
                    ESP_LOGD(OPTIMIZER_CYCLE_TAG, "Restoring Z2 flow setpoint %.1f°C after predictive boost.",
                        this->predictive_boost_base_z2_setpoint_);
                    this->state_.ecodan_instance->set_flow_target_temperature(this->predictive_boost_base_z2_setpoint_, esphome::ecodan::Zone::ZONE_2);
                    this->predictive_boost_base_z2_setpoint_ = NAN;
                }
                this->update_boost_sensor();
            }

            if (this->state_.lockout_duration->active_index().value_or(0) == 0)
            {
                this->compressor_start_time_ = 0;
                return;
            }

            if (this->compressor_start_time_ == 0 || this->state_.status_short_cycle_lockout->state || status.DefrostActive)
                return;

            uint32_t min_duration_ms = this->state_.minimum_compressor_on_time->state * 60000UL;
            if (min_duration_ms == 0)
                return;

            if (status.is_heating(esphome::ecodan::Zone::ZONE_1) || status.is_cooling(esphome::ecodan::Zone::ZONE_1) || status.is_heating(esphome::ecodan::Zone::ZONE_2) || status.is_cooling(esphome::ecodan::Zone::ZONE_2))
            {

                uint32_t run_duration_ms = millis() - this->compressor_start_time_;
                if (run_duration_ms < min_duration_ms)
                {
                    this->compressor_start_time_ = 0;
                    this->state_.status_short_cycle_lockout->publish_state(true);
                    this->start_lockout();
                }
            }
        }
        
        void Optimizer::on_operation_mode_change(uint8_t new_mode, uint8_t previous_mode)
        {
            if (new_mode == previous_mode) 
                return;

            auto heating_mode = static_cast<uint8_t>(esphome::ecodan::Status::OperationMode::HEAT_ON);
            auto dhw_mode     = static_cast<uint8_t>(esphome::ecodan::Status::OperationMode::DHW_ON);
            auto legionella_mode = static_cast<uint8_t>(esphome::ecodan::Status::OperationMode::LEGIONELLA_PREVENTION);
            auto &status = this->state_.ecodan_instance->get_status();

            bool entering_dhw = (new_mode == dhw_mode || new_mode == legionella_mode)
                             && (previous_mode != dhw_mode && previous_mode != legionella_mode);

            // Legionella DHW setpoint automation: save/raise the DHW setpoint when a
            // Legionella Prevention run starts, restore the saved value when it ends.
            bool entering_legionella = (new_mode == legionella_mode) && (previous_mode != legionella_mode);
            bool leaving_legionella  = (previous_mode == legionella_mode) && (new_mode != legionella_mode);
            if (entering_legionella || leaving_legionella)
                this->handle_legionella_transition_(entering_legionella);

            if (entering_dhw) {
                const bool z1_restore = status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_1);
                const bool z2_restore = status.has_2zones() &&
                                        status.is_auto_adaptive_heating(esphome::ecodan::Zone::ZONE_2);

                this->dhw_old_z1_setpoint_ = z1_restore ? status.Zone1FlowTemperatureSetPoint : NAN;
                this->dhw_old_z2_setpoint_ = z2_restore ? status.Zone2FlowTemperatureSetPoint : NAN;

                ESP_LOGD(OPTIMIZER_TAG, "DHW/Legionella from mode %d. Saved restore setpoints: Z1=%.1f, Z2=%.1f",
                    previous_mode, this->dhw_old_z1_setpoint_, this->dhw_old_z2_setpoint_);
            }

            // DHW ended without a heating demand: restore setpoints
            bool leaving_dhw_idle = (previous_mode == dhw_mode || previous_mode == legionella_mode)
                                 && (new_mode != dhw_mode && new_mode != legionella_mode)
                                 && new_mode != heating_mode && !status.DefrostActive;
            if (leaving_dhw_idle) {
                if (!std::isnan(this->dhw_old_z1_setpoint_)) {
                    ESP_LOGD(OPTIMIZER_TAG, "Post-DHW: No demand after DHW. Restoring original setpoint Z1: %.1f.", this->dhw_old_z1_setpoint_);
                    this->set_flow_temp(this->dhw_old_z1_setpoint_, OptimizerZone::ZONE_1);
                }
                if (status.has_2zones() && !std::isnan(this->dhw_old_z2_setpoint_)) {
                    ESP_LOGD(OPTIMIZER_TAG, "Post-DHW: No demand after DHW. Restoring original setpoint Z2: %.1f.", this->dhw_old_z2_setpoint_);
                    this->set_flow_temp(this->dhw_old_z2_setpoint_, OptimizerZone::ZONE_2);
                }
                // Both saved values and the window are spent, whoever ends the day.
                this->dhw_old_z1_setpoint_ = NAN;
                this->dhw_old_z2_setpoint_ = NAN;
                this->dhw_post_run_expiration_ = 0;
            }

            // Armed on DHW -> heating transition to allow a window of 5m without clamping
            bool dhw_to_heating = (previous_mode == dhw_mode || previous_mode == legionella_mode)
                               && (new_mode == heating_mode);

            if (dhw_to_heating) {
                time_t current_timestamp = status.timestamp();
                if (current_timestamp > 0) {
                    this->dhw_post_run_expiration_ = (uint32_t)(current_timestamp + after_dhw_monitoring_duration_s);
                    ESP_LOGD(OPTIMIZER_TAG, "Setting monitor expiration to: %lu", this->dhw_post_run_expiration_);
                }
            }

            if (new_mode == heating_mode && previous_mode != heating_mode && this->state_.auto_adaptive_control_enabled->state) {
                ESP_LOGD(OPTIMIZER_TAG, "Operation Mode Changed to heating: %d -> %d", previous_mode, new_mode);
                this->run_auto_adaptive_loop();
            }
        }

        void Optimizer::handle_legionella_transition_(bool entering)
        {
            if (this->state_.legionella_dhw_automation_enabled == nullptr
                || !this->state_.legionella_dhw_automation_enabled->state)
                return;
            if (this->state_.dhw_climate == nullptr)
                return;

            float current = this->state_.dhw_climate->target_temperature;
            if (std::isnan(current))
                return;

            auto *saved_global = this->state_.legionella_saved_dhw_setpoint;

            if (entering) {
                float legionella_sp = (this->state_.legionella_dhw_setpoint != nullptr
                                       && this->state_.legionella_dhw_setpoint->has_state())
                                          ? this->state_.legionella_dhw_setpoint->state
                                          : 56.0f;

                if (current < legionella_sp - 0.05f) {
                    if (saved_global != nullptr)
                        saved_global->value() = current;

                    auto call = this->state_.dhw_climate->make_call();
                    call.set_target_temperature(legionella_sp);
                    call.perform();

                    ESP_LOGI(OPTIMIZER_TAG, "Legionella start: DHW setpoint %.1f -> %.1f (stored %.1f)",
                             current, legionella_sp,
                             saved_global != nullptr ? saved_global->value() : NAN);
                }
            } else {
                float saved_sp = (saved_global != nullptr) ? saved_global->value() : -1.0f;

                if (saved_sp > 0.0f && current > saved_sp + 0.05f) {
                    auto call = this->state_.dhw_climate->make_call();
                    call.set_target_temperature(saved_sp);
                    call.perform();

                    ESP_LOGI(OPTIMIZER_TAG, "Legionella end: restoring DHW setpoint to %.1f", saved_sp);
                }

                // clear the stored value for the next run
                if (saved_global != nullptr)
                    saved_global->value() = -1.0f;
            }
        }

        void Optimizer::on_defrost_state_change(bool x, bool x_previous) 
        { 
            // New defrost, store outside temp
            if (!x_previous && x)
            {
                auto &status = this->state_.ecodan_instance->get_status();
                DefrostState state_before_defrost{};

                if (!std::isnan(status.OutsideTemperature))
                    state_before_defrost.locked_outside_temp_ = status.OutsideTemperature;

                if (!std::isnan(status.primary_return_temperature()))
                    state_before_defrost.locked_return_temp_ = status.primary_return_temperature();

                if (!std::isnan(status.z1_return_temperature()))
                    state_before_defrost.locked_return_temp_z1_ = status.z1_return_temperature();

                if (!std::isnan(status.z2_return_temperature()))
                    state_before_defrost.locked_return_temp_z2_ = status.z2_return_temperature();

                this->state_before_defrost_ = state_before_defrost;
                ESP_LOGD(OPTIMIZER_TAG, "Defrost started. Locking states: outside temp: %.1f, hp return: %.1f, z1 return: %.1f, z2 return: %.1f for adaptive calculations.", 
                    state_before_defrost.locked_outside_temp_, state_before_defrost.locked_return_temp_, state_before_defrost.locked_return_temp_z1_, state_before_defrost.locked_return_temp_z2_);
                
            }
            // Defrost STOP
            else if (x_previous && !x)
            {
                this->last_defrost_time_ = millis();
                ESP_LOGD(OPTIMIZER_TAG, "Defrost stop: triggering auto-adaptive loop (Also updating last_defrost timestamp).");
                this->run_auto_adaptive_loop();
            }
        }

        void Optimizer::on_compressor_state_change(bool x, bool x_previous)
        {
            if (millis() < 60000) 
                return;

            if (x_previous && !x)
            {
                ESP_LOGI(OPTIMIZER_CYCLE_TAG, "Compressor STOP detected");
                this->on_compressor_stop();
            }
            else if (!x_previous && x)
            {
                auto &status = this->state_.ecodan_instance->get_status();
                if (!status.DefrostActive)
                {
                    ESP_LOGI(OPTIMIZER_CYCLE_TAG, "Compressor START detected");
                    this->compressor_start_time_ = millis();
                }
                if (this->state_.auto_adaptive_control_enabled->state)
                {
                    ESP_LOGD(OPTIMIZER_TAG, "Compressor start: triggering auto-adaptive loop.");
                    this->run_auto_adaptive_loop();
                }
            }
        }

    } // namespace optimizer
} // namespace esphome