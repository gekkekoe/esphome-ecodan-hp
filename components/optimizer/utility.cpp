#include "optimizer.h"


namespace esphome
{
    namespace optimizer
    {
        using namespace esphome::ecodan;

        bool Optimizer::is_post_dhw_window(const ecodan::Status &status) {
            time_t current_timestamp = status.timestamp();
            return (current_timestamp > 0 
                                    && this->dhw_post_run_expiration_ > 0 
                                    && current_timestamp < this->dhw_post_run_expiration_);
        }

        bool Optimizer::is_system_hands_off(const ecodan::Status &status)
        {
            if (status.DefrostActive) return true;

            if (this->state_.status_short_cycle_lockout != nullptr && 
                this->state_.status_short_cycle_lockout->state) return true;
            
            if (status.Operation == esphome::ecodan::Status::OperationMode::DHW_ON ||
                status.Operation == esphome::ecodan::Status::OperationMode::LEGIONELLA_PREVENTION)
            {
                //ESP_LOGD(OPTIMIZER_TAG, "System is busy (DHW, etc.)");
                return true;
            }
            return false;
        }

        bool Optimizer::is_dhw_active(const ecodan::Status &status) {
            if (status.Operation == esphome::ecodan::Status::OperationMode::DHW_ON ||
                status.Operation == esphome::ecodan::Status::OperationMode::LEGIONELLA_PREVENTION)
            {
                return true;
            }
            return false;
        }

        bool Optimizer::is_compressor_active(const ecodan::Status &status) {
            // both flags needs to be true to be active
            return status.CompressorOn && status.CompressorFrequency > 0;
        }

        float Optimizer::clamp_flow_temp(float calculated_flow, float min_temp, float max_temp)
        {
            // Only treat it as a real clamp (worth logging) when the overshoot exceeds
            // float-noise at the 0.1°C control resolution; otherwise clamp silently.
            const float CLAMP_LOG_EPS = 0.05f;
            if (calculated_flow > max_temp)
            {
                if (calculated_flow > max_temp + CLAMP_LOG_EPS)
                    ESP_LOGW(OPTIMIZER_TAG, "Flow limited to %.1f°C (Zone Max Limit), calculated_flow: %.1f",
                            max_temp, calculated_flow);
                return max_temp;
            }
            if (calculated_flow < min_temp)
            {
                if (calculated_flow < min_temp - CLAMP_LOG_EPS)
                    ESP_LOGW(OPTIMIZER_TAG, "Flow limited to %.1f°C (Zone Min Limit), calculated_flow: %.1f",
                            min_temp, calculated_flow);
                return min_temp;
            }
            return calculated_flow;
        }


        float Optimizer::get_feed_temp(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            auto ecodan_zone = (zone == OptimizerZone::ZONE_2) ? esphome::ecodan::Zone::ZONE_2 : esphome::ecodan::Zone::ZONE_1;
            if (status.has_independent_zone_temps())
                return status.zone_feed_temperature(ecodan_zone);
            return status.primary_feed_temperature();
        }

        float Optimizer::get_feed_temp_bus(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            float feed = (zone == OptimizerZone::ZONE_2) ? status.Z2FeedTemperature : status.Z1FeedTemperature;
            if (!std::isnan(feed))
                return feed;
            return status.primary_feed_temperature_bus();
        }

        float Optimizer::step_limit_feed(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            
            if (status.should_guard_primary_feed_temp() || !status.has_independent_zone_temps())
                return status.primary_feed_temperature_bus();              

            // An idle zone is guarded against the water that arrives when its pump starts.
            auto ecodan_zone = (zone == OptimizerZone::ZONE_2) ? esphome::ecodan::Zone::ZONE_2
                                                               : esphome::ecodan::Zone::ZONE_1;
            if (status.zone_is_idle(ecodan_zone))
                return status.primary_feed_temperature_bus();

            return this->get_feed_temp_bus(zone);                           // THW6/THW8
        }

        float Optimizer::get_return_temp(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            auto ecodan_zone = (zone == OptimizerZone::ZONE_2) ? esphome::ecodan::Zone::ZONE_2 : esphome::ecodan::Zone::ZONE_1;
            if (status.has_independent_zone_temps())
                return status.zone_return_temperature(ecodan_zone);
            return status.primary_return_temperature();
        }


        float Optimizer::get_flow_setpoint(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            if (status.has_independent_zone_temps())
                return (zone == OptimizerZone::ZONE_2) ? status.Zone2FlowTemperatureSetPoint : status.Zone1FlowTemperatureSetPoint;        
            return status.Zone1FlowTemperatureSetPoint;
        }

        float Optimizer::resolve_room_temp_(OptimizerZone zone, int *answered) {
            auto &status = this->state_.ecodan_instance->get_status();

            auto *src_cur = (zone == OptimizerZone::ZONE_2)
                ? this->state_.temperature_feedback_source_z2
                : this->state_.temperature_feedback_source_z1;
            auto temp_feedback_source = (src_cur != nullptr && src_cur->has_state())
                ? src_cur->active_index().value_or(0) : 0;

            auto current_temp = NAN;

            if (zone == OptimizerZone::ZONE_1) {
                if (temp_feedback_source == 2 && this->state_.asgard_vt_z1 != nullptr) {
                    current_temp = this->state_.asgard_vt_z1->current_temperature;
                } else if (temp_feedback_source == 1 && this->state_.temperature_feedback_z1 != nullptr) {
                    current_temp = this->state_.temperature_feedback_z1->state;
                }
            } else {
                if (temp_feedback_source == 2 && this->state_.asgard_vt_z2 != nullptr) {
                    current_temp = this->state_.asgard_vt_z2->current_temperature;
                } else if (temp_feedback_source == 1 && this->state_.temperature_feedback_z2 != nullptr) {
                    current_temp = this->state_.temperature_feedback_z2->state;
                }
            }

            int answered_source = temp_feedback_source;
            if (temp_feedback_source == 2 && !std::isnan(current_temp)) {
                auto *vt_src = (zone == OptimizerZone::ZONE_2) ? this->state_.vt_temp_sensor_source_z2
                                                               : this->state_.vt_temp_sensor_source_z1;
                if (vt_src != nullptr && vt_src->active_index().value_or(0) == 3 &&
                    this->odin_room_gate_(zone, nullptr, nullptr, nullptr)) answered_source = 3;
            }

            if (std::isnan(current_temp)) {
                if (answered != nullptr) *answered = 0;
                current_temp = (zone == OptimizerZone::ZONE_1) ? status.Zone1RoomTemperature : status.Zone2RoomTemperature;
            } else if (answered != nullptr) {
                *answered = answered_source;
            }

            return current_temp;
        }

        bool Optimizer::odin_room_gate_(OptimizerZone zone, float *value, float *age, float *max_age) {
            // Read when the decision is made: a published mirror is one component interval
            // stale and cannot tell a silent ODIN from a refresh that did not run.
            auto *feed = this->state_.odin_room_feed;
            const float limit = (this->state_.odin_inherit_max_age != nullptr && this->state_.odin_inherit_max_age->has_state())
                ? this->state_.odin_inherit_max_age->state : 900.0f;
            float v = NAN, a = NAN;
            const bool have = feed != nullptr &&
                feed->room_feed(zone == OptimizerZone::ZONE_2 ? 1 : 0, &v, &a);
            if (value != nullptr) *value = v;
            if (age != nullptr) *age = a;
            if (max_age != nullptr) *max_age = limit;
            return have && v >= -20.0f && v <= 60.0f && a >= 0.0f && a <= limit;
        }

        float Optimizer::room_temp_from_odin(OptimizerZone zone) {
            float v = NAN, a = NAN, max_age = 900.0f;
            if (this->odin_room_gate_(zone, &v, &a, &max_age))
                return v;
            if (!std::isnan(v) || !std::isnan(a)) {
                ESP_LOGI(OPTIMIZER_TAG,
                         "ODIN room temp z%u refused (value=%.2f age=%.0fs, max %.0fs): nothing "
                         "inherited, HP room temp stays in charge",
                         zone == OptimizerZone::ZONE_2 ? 2 : 1, v, a, max_age);
            }
            return NAN;
        }

        void Optimizer::set_odin_room_feed(OdinRoomFeed *feed) {
            this->state_.odin_room_feed = feed;
        }

        float Optimizer::get_room_current_temp(OptimizerZone zone) {
            return this->resolve_room_temp_(zone, nullptr);
        }

        float Optimizer::room_temp_and_source(OptimizerZone zone, int *answered) {
            return this->resolve_room_temp_(zone, answered);
        }

        float Optimizer::get_room_target_temp(OptimizerZone zone) {
            auto &status = this->state_.ecodan_instance->get_status();
            
            auto *src_tgt = (zone == OptimizerZone::ZONE_2)
                ? this->state_.temperature_feedback_source_z2
                : this->state_.temperature_feedback_source_z1;
            auto temp_feedback_source = (src_tgt != nullptr && src_tgt->has_state())
                ? src_tgt->active_index().value_or(0) : 0;

            auto target_temp = NAN;

            if (zone == OptimizerZone::ZONE_1) {
                if (temp_feedback_source == 2 && this->state_.asgard_vt_z1 != nullptr) {
                    target_temp = this->state_.asgard_vt_z1->target_temperature;
                } 
            } else {
                if (temp_feedback_source == 2 && this->state_.asgard_vt_z2 != nullptr) {
                    target_temp = this->state_.asgard_vt_z2->target_temperature;
                } 
            }

            if (std::isnan(target_temp))
                target_temp = (zone == OptimizerZone::ZONE_1) ? status.Zone1SetTemperature : status.Zone2SetTemperature;

            return target_temp;
        }

        bool Optimizer::vt_is_off_(OptimizerZone zone) {
            auto *src = (zone == OptimizerZone::ZONE_2)
                ? this->state_.temperature_feedback_source_z2
                : this->state_.temperature_feedback_source_z1;
            const auto source = (src != nullptr && src->has_state())
                ? src->active_index().value_or(0) : 0;
            if (source != 2) return false;

            auto *vt = (zone == OptimizerZone::ZONE_2)
                ? this->state_.asgard_vt_z2
                : this->state_.asgard_vt_z1;
            return vt != nullptr && vt->mode == esphome::climate::CLIMATE_MODE_OFF;
        }

        FlowLimits Optimizer::get_flow_limits(OptimizerZone zone) {
            float max_flow = this->state_.maximum_heating_flow_temp->state;
            float min_flow = this->state_.minimum_heating_flow_temp->state;

            // A zone-1 build has no zone-2 entities; zone-1 limits are the fallback.
            if (zone == OptimizerZone::ZONE_2) {
                if (this->state_.maximum_heating_flow_temp_z2 != nullptr)
                    max_flow = this->state_.maximum_heating_flow_temp_z2->state;
                if (this->state_.minimum_heating_flow_temp_z2 != nullptr)
                    min_flow = this->state_.minimum_heating_flow_temp_z2->state;
            }
            if (min_flow > max_flow)
            {
                min_flow = max_flow;
            }

            return {min_flow, max_flow};
        }

        FlowLimits Optimizer::get_cool_flow_limits(OptimizerZone zone) {
            float min_flow = 18.0f;
            if (zone == OptimizerZone::ZONE_2) {
                if (this->state_.minimum_cooling_flow_temp_z2 != nullptr)
                    min_flow = this->state_.minimum_cooling_flow_temp_z2->state;
            } else {
                if (this->state_.minimum_cooling_flow_temp_z1 != nullptr)
                    min_flow = this->state_.minimum_cooling_flow_temp_z1->state;
            }

            float max_flow = 30.0f;
            if (min_flow > max_flow)
            {
                max_flow = min_flow;
            }

            return {min_flow, max_flow};
        }

        // Is the pump working for this zone: the multi-zone byte or the zone's own pump.
        bool Optimizer::zone_in_play_(const ecodan::Status &status, OptimizerZone zone, bool is_cooling_mode)
        {
            const auto ecodan_zone = (zone == OptimizerZone::ZONE_2) ? esphome::ecodan::Zone::ZONE_2
                                                                    : esphome::ecodan::Zone::ZONE_1;
            return is_cooling_mode ? status.is_cooling_active(ecodan_zone)
                                   : status.is_heating_active(ecodan_zone);
        }

        bool Optimizer::zone_or_other_in_play_(const ecodan::Status &status, OptimizerZone zone, bool is_cooling_mode)
        {
            if (this->zone_in_play_(status, zone, is_cooling_mode)) return true;
            if (!status.has_2zones() || zone == OptimizerZone::SINGLE) return false;
            // Only a running compressor can be working for the other zone.
            if (!is_compressor_active(status)) return false;

            const OptimizerZone other = (zone == OptimizerZone::ZONE_1) ? OptimizerZone::ZONE_2
                                                                        : OptimizerZone::ZONE_1;
            return this->zone_in_play_(status, other, is_cooling_mode);
        }

        // A zone still a full step short of its own demand keeps the run alive; one that is only catching up carries nothing.
        bool Optimizer::other_zone_carries_run_(const ecodan::Status &status, OptimizerZone zone, bool is_cooling_mode)
        {
            if (!status.has_2zones() || zone == OptimizerZone::SINGLE) return false;

            // An idle zone's lift is for its own pump start, so the other zone's appetite never excuses leaving it out.
            if (status.zone_is_idle(zone == OptimizerZone::ZONE_2 ? esphome::ecodan::Zone::ZONE_2
                                                                  : esphome::ecodan::Zone::ZONE_1)) return false;

            const OptimizerZone other = (zone == OptimizerZone::ZONE_1) ? OptimizerZone::ZONE_2
                                                                        : OptimizerZone::ZONE_1;
            if (!this->zone_in_play_(status, other, is_cooling_mode)) return false;

            const float want = this->get_flow_setpoint(other);
            const float feed = this->step_limit_feed(other);
            if (std::isnan(want) || std::isnan(feed)) return false;   // never give up the limit on missing data

            return is_cooling_mode ? (feed - want >= this->feed_step_delta_())
                                   : (want - feed >= this->feed_step_delta_());
        }

        float Optimizer::enforce_step_limit(const ecodan::Status &status, OptimizerZone zone, float calculated_flow, bool is_cooling_mode)
        {
            // The guard switch owns every step limit: AA write, ODIN command, boost.
            if (!this->predictive_cycle_enabled()) return calculated_flow;

            // The step limit only protects a running compressor.
            if (!this->is_compressor_active(status)) return calculated_flow;

            const float actual_flow_temp = this->step_limit_feed(zone);
            if (std::isnan(actual_flow_temp) || std::isnan(calculated_flow)) return calculated_flow;

            if (this->other_zone_carries_run_(status, zone, is_cooling_mode))
            {
                ESP_LOGD(OPTIMIZER_TAG, "Z%d: Z%d is still chasing its own demand, no step limit needed (%.1f°C feed)",
                        static_cast<uint8_t>(zone), zone == OptimizerZone::ZONE_1 ? 2 : 1, actual_flow_temp);
                return calculated_flow;
            }

            // The boundary counts: a setpoint exactly one delta below the measured feed
            // is already a stop risk, and both readings sit on the 0.1 °C grid.
            const float delta = this->feed_step_delta_();
            if (is_cooling_mode)
            {
                if ((calculated_flow - actual_flow_temp) >= delta)
                {
                    float adjusted_target = actual_flow_temp + delta;
                    
                    ESP_LOGW(OPTIMIZER_TAG, "Cooling flow adjust: %.2f°C to prevent compressor stop! (setpoint: %.2f°C is %.2f°C above actual feed temp)",
                            adjusted_target, calculated_flow, (calculated_flow - actual_flow_temp));

                    return adjusted_target;
                }
            }
            else
            {
                if ((actual_flow_temp - calculated_flow) >= delta)
                {
                    float adjusted_target = actual_flow_temp - delta;
                    
                    ESP_LOGW(OPTIMIZER_TAG, "Heating/DHW flow adjust: %.2f°C to prevent compressor stop! (setpoint: %.2f°C is %.2f°C below actual feed temp)",
                            adjusted_target, calculated_flow, (actual_flow_temp - calculated_flow));

                    return adjusted_target;
                }
            }

            return calculated_flow;
        }

        // A hand-back may never land further under the running feed than one step: that is the stop itself.
        float Optimizer::feed_safe_target_(OptimizerZone zone, float target, bool cooling)
        {
            auto &status = this->state_.ecodan_instance->get_status();

            // No running compressor, no stop left to prevent.
            if (!this->predictive_cycle_enabled() || !this->is_compressor_active(status)) return target;
            // Only water the pump is moving can be stepped on.
            if (!this->zone_in_play_(status, zone, cooling)) return target;

            const float feed = this->step_limit_feed(zone);
            if (std::isnan(feed) || std::isnan(target)) return target;

            const float delta = this->feed_step_delta_();
            return cooling ? std::min(target, feed + delta)
                           : std::max(target, feed - delta);
        }

        // Post-DHW the setpoint settles onto the arriving water, not onto the target.
        float Optimizer::post_dhw_settle_(const ecodan::Status &status, OptimizerZone zone, float target)
        {
            if (!this->predictive_cycle_enabled() || !this->is_post_dhw_window(status)) return target;

            const float step_feed = this->step_limit_feed(zone);
            if (std::isnan(step_feed) || std::fabs(step_feed - target) < this->feed_step_delta_()) return target;

            const float trailed = this->round_nearest(step_feed - 0.5f);
            ESP_LOGI(OPTIMIZER_TAG, "Z%d Post-DHW: trailing flow %.2f°C instead of target %.2f°C",
                     (int)zone, trailed, target);
            return trailed;
        }

        float Optimizer::apply_flow_limits(OptimizerZone zone, float calculated)
        {
            auto &status = this->state_.ecodan_instance->get_status();
            bool cooling = this->is_cooling_mode(status, zone);

            if (cooling)
            {
                calculated = this->enforce_step_limit(status, zone, calculated, true);

                float min_cool_target = 18.0f;
                if (zone == OptimizerZone::ZONE_1)
                {
                    if (this->state_.minimum_cooling_flow_temp_z1 != nullptr)
                        min_cool_target = this->state_.minimum_cooling_flow_temp_z1->state;
                }
                else if (zone == OptimizerZone::ZONE_2)
                {
                    if (this->state_.minimum_cooling_flow_temp_z2 != nullptr)
                        min_cool_target = this->state_.minimum_cooling_flow_temp_z2->state;
                }

                // smart_start caps the flow on startup (water still warm) to avoid a slam-start.
                bool cooling_active = status.is_cooling_active();
                if (!cooling_active)
                {
                    float smart_start = this->state_.cooling_smart_start_temp->state;
                    if (min_cool_target > smart_start)
                    {
                        ESP_LOGW(OPTIMIZER_TAG,
                            "Z%d COOLING: min_cool_target (%.1f) > smart_start (%.1f) — clamping to min_cool_target.",
                            (int)zone, min_cool_target, smart_start);
                        smart_start = min_cool_target;
                    }
                    calculated = this->clamp_flow_temp(calculated, min_cool_target, smart_start);
                }
                else
                {
                    calculated = std::max(calculated, min_cool_target);
                }
            }
            else
            {
                calculated = this->round_nearest(calculated);

                auto limits = this->get_flow_limits(zone);
                calculated = this->enforce_step_limit(status, zone, calculated, false);
                // only skip clamp during post dhw window
                if (!this->is_post_dhw_window(status))
                    calculated = this->clamp_flow_temp(calculated, limits.min, limits.max);

                // Oil return boost: the floor outranks the AA demand and the step limit
                const float oil_floor = this->oil_boost_floor_(zone);
                if (!std::isnan(oil_floor) && calculated < oil_floor) {
                    calculated = std::min(oil_floor, limits.max);
                    ESP_LOGD(OPTIMIZER_TAG, "Z%d oil return boost: flow target floored at %.1f°C",
                             (int)zone, calculated);
                }
            }

            return calculated;
        }

        float Optimizer::limit_external_flow(OptimizerZone zone, float requested)
        {
            auto &status = this->state_.ecodan_instance->get_status();
            if (std::isnan(requested))
                return requested;
            if (this->is_dhw_active(status))
                return requested;

            bool cooling = this->is_cooling_mode(status, zone);

            float limited = this->apply_flow_limits(zone, requested);
            if (limited != requested)
            {
                ESP_LOGD(OPTIMIZER_TAG,
                    "Z%d External flow limited: %.2f → %.2f (feed %.2f, %s)",
                    (int)zone, requested, limited, this->get_feed_temp(zone), cooling ? "cooling" : "heating");
            }
            return limited;
        }
    } // namespace optimizer
} // namespace esphome