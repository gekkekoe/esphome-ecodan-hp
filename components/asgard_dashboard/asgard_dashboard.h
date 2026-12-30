#pragma once
#include <array>
#include <cstdio>
#include <memory>
#include <vector>
#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esphome/core/component.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/climate/climate.h"
#include "esphome/components/number/number.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/select/select.h"
#include "esphome/components/globals/globals_component.h"
#include "esphome/components/text/text.h"
#include "esphome/components/button/button.h"

#include "asgard_lfs.h"
#include "daily_perf.h"

// forward decl
namespace esphome {
namespace ecodan {
  class EcodanHeatpump;
}
}

namespace esphome {
namespace asgard_dashboard {

struct DashboardAction {
  std::string key;
  std::string s_value;
  float f_value;
  bool is_string;
};

static constexpr int OW_PROBE_COUNT = 6;

// A hand-closed zone contact (the /vt-test wiring test) is a continuous heat
// demand, so it is released automatically after this many milliseconds.
static constexpr uint32_t VT_FORCE_MAX_MS = 15 * 60 * 1000;

enum OwRole {
  OW_FEED = 0,
  OW_RETURN,
  OW_Z1,
  OW_Z2,
  OW_Z1_FEED,
  OW_Z1_RETURN,
  OW_Z2_FEED,
  OW_Z2_RETURN,
  OW_ROLE_COUNT
};

struct DashboardSnapshot {
  // Boolean sensors
  bool ui_use_room_z1{false};
  bool ui_use_room_z2{false};
  bool status_compressor{false};
  bool status_booster{false};
  bool status_defrost{false};
  bool status_water_pump{false};
  bool status_in1_request{false};
  bool status_in6_request{false};
  bool status_zone2_enabled{false};
  bool pred_sc_switch{false};
  bool sw_auto_adaptive{false};
  bool sw_defrost_mit{false};
  bool sw_smart_boost{false};
  bool sw_force_dhw{false};
  bool sw_ow_enable{false};
  bool status_short_cycle_lockout{false};

  // Oil return boost
  bool sw_oil_return_enabled{false};
  bool oil_return_active{false};
  bool monobloc{false};
  float oil_return_low_speed_hours{NAN};

  // Compressor capacity limit: what we asked for and what the FTC is really sending outdoors.
  int capacity_limit_requested{100};
  int capacity_limit_active{100};
  bool capacity_limit_override{false};

  // Virtual thermostat wiring test (/vt-test): raw bus facts plus driven relay
  int dip1{-1};
  int dip2{-1};
  int dip3{-1};
  int master_z1{-1};
  int master_z2{-1};
  bool vt_relay_z1{false};
  bool vt_relay_z2{false};
  bool vt_ovr_z1{false};
  bool vt_ovr_z2{false};
  bool vt_force_z1{false};
  bool vt_force_z2{false};
  bool prohibit_heat_z1{false};
  bool prohibit_heat_z2{false};
  float vt_input_z1{NAN};
  float vt_input_z2{NAN};
  float vt_left_z1{0};
  float vt_left_z2{0};

  // Float sensors
  float hp_feed_temp{NAN};
  float hp_return_temp{NAN};
  float z1_feed_temp{NAN};
  float z1_return_temp{NAN};
  float z2_feed_temp{NAN};
  float z2_return_temp{NAN};
  float mixing_tank_temp{NAN};
  float outside_temp{NAN};
  float liquid_pipe_temp{NAN};
  float condensing_temp{NAN};
  float compressor_frequency{NAN};
  float flow_rate{NAN};
  float computed_output_power{NAN};
  float daily_computed_output_power{NAN};
  float daily_total_energy_consumption{NAN};
  float compressor_starts{NAN};
  float runtime{NAN};
  float wifi_signal_db{NAN};

  float dhw_temp{NAN};
  float dhw_flow_temp_target{NAN};
  float dhw_flow_temp_drop{NAN};
  float dhw_consumed{NAN};
  float dhw_delivered{NAN};
  float dhw_cop{NAN};

  // Legionella DHW setpoint automation
  bool sw_legionella_enable{false};
  float legionella_saved_dhw_setpoint{NAN};

  float heating_consumed{NAN};
  float heating_produced{NAN};
  float heating_cop{NAN};
  float cooling_consumed{NAN};
  float cooling_produced{NAN};
  float cooling_cop{NAN};

  float z1_flow_temp_target{NAN};
  float z2_flow_temp_target{NAN};

  bool sw_power_mode{false};

  // Number sensors with limits
  struct NumData { float val{NAN}; float min{NAN}; float max{NAN}; float step{NAN}; };
  NumData num_aa_setpoint_bias;
  NumData num_max_flow_temp;
  NumData num_min_flow_temp;
  NumData num_max_flow_temp_z2;
  NumData num_min_flow_temp_z2;
  NumData num_hysteresis_z1;
  NumData num_hysteresis_z2;
  NumData num_min_compressor_on_time;
  NumData num_feed_step_limit_delta;

  // Cooling settings
  NumData num_cooling_smart_start_z1;
  NumData num_min_cooling_flow_z1;
  NumData num_min_cooling_flow_z2;

  // HA / REST API room temperature feedback (per zone)
  NumData num_temperature_feedback_z1;
  NumData num_temperature_feedback_z2;

  // kWh meter feedback (external energy meter reading)
  NumData num_solver_kwh_meter_feedback;


  // Climate data
  struct ClimData { float curr{NAN}; float tar{NAN}; int action{-1}; int mode{-1}; };
  ClimData virt_z1;
  ClimData virt_z2;
  ClimData room_z1;
  ClimData room_z2;
  ClimData flow_z1;
  ClimData flow_z2;

  // Selects & modes
  float operation_mode{NAN};
  int sel_heating_system_type{-1};
  int sel_room_temp_source_z1{-1};
  int sel_room_temp_source_z2{-1};
  int sel_operating_mode_z1{-1};
  int sel_operating_mode_z2{-1};
  int sel_temp_source_z1{-1};
  int sel_temp_source_z2{-1};
  int sel_lockout_duration{-1};
  int sel_lockout_strategy{-1};
  int sel_solver_kwh_meter_feedback_source{-1};

  float ow_sensor[OW_PROBE_COUNT]{NAN, NAN, NAN, NAN, NAN, NAN};
  NumData ow_offset[OW_PROBE_COUNT];
  int ow_map[OW_ROLE_COUNT]{-1, -1, -1, -1, -1, -1, -1, -1};
  float ow_role[OW_ROLE_COUNT]{NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN};

  // Text sensors (fixed-size to avoid heap allocation in snapshot)
  char version[40]{0};
  char local_ip[16]{0};


  // Server control
  bool sw_server_control{false};
  bool sw_sc_prohibit_dhw{false};
  bool sw_sc_prohibit_z1_heating{false};
  bool sw_sc_prohibit_z1_cooling{false};
  bool sw_sc_prohibit_z2_heating{false};
  bool sw_sc_prohibit_z2_cooling{false};

  // Service codes & Holiday
  bool sw_service_codes_enabled{false};
  bool sw_uart_debug_enabled{false};
  bool sw_holiday_mode{false};

  NumData num_legionella_dhw_setpoint;

  NumData num_oil_return_low_freq;
  NumData num_oil_return_low_hours;
  NumData num_oil_return_duration_min;
  NumData num_oil_return_flow_delta_k;


  // Odin MQTT config (System tab)
  char txt_mqtt_broker_ip[32]{0};
  char txt_mqtt_broker_port[8]{0};
  char txt_mqtt_user[32]{0};
  char txt_mqtt_password[32]{0};
  char txt_mqtt_topic_prefix[32]{0};
};

class EcodanDashboard : public Component, public AsyncWebHandler {
 public:
  void setup() override;
  void loop() override;
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  // Ecodan instance
  void set_ecodan(ecodan::EcodanHeatpump *e) { ecodan_ = e; }
  // Web server
  void set_web_server_base(web_server_base::WebServerBase *b) { base_ = b; }

  // Sensors
  void set_hp_feed_temp(sensor::Sensor *s)                    { hp_feed_temp_ = s; }
  void set_hp_return_temp(sensor::Sensor *s)                  { hp_return_temp_ = s; }
  void set_outside_temp(sensor::Sensor *s)                    { outside_temp_ = s; }
  void set_liquid_pipe_temp(sensor::Sensor *s)               { liquid_pipe_temp_ = s; }
  void set_condensing_temp(sensor::Sensor *s)                { condensing_temp_ = s; }
  void set_compressor_frequency(sensor::Sensor *s)            { compressor_frequency_ = s; }
  void set_flow_rate(sensor::Sensor *s)                       { flow_rate_ = s; }
  void set_computed_output_power(sensor::Sensor *s)           { computed_output_power_ = s; }
  void set_daily_computed_output_power(sensor::Sensor *s)     { daily_computed_output_power_ = s; }
  void set_daily_total_energy_consumption(sensor::Sensor *s)  { daily_total_energy_consumption_ = s; }
  void set_compressor_starts(sensor::Sensor *s)               { compressor_starts_ = s; }
  void set_runtime(sensor::Sensor *s)                         { runtime_ = s; }
  void set_wifi_signal_db(sensor::Sensor *s)                  { wifi_signal_db_ = s; }

  void set_dhw_temp(sensor::Sensor *s)                        { dhw_temp_ = s; }
  void set_dhw_flow_temp_target(sensor::Sensor *s)            { dhw_flow_temp_target_ = s; }
  void set_dhw_flow_temp_drop(sensor::Sensor *s)              { dhw_flow_temp_drop_ = s; }
  void set_dhw_consumed(sensor::Sensor *s)                    { dhw_consumed_ = s; }
  void set_dhw_delivered(sensor::Sensor *s)                   { dhw_delivered_ = s; }
  void set_dhw_cop(sensor::Sensor *s)                         { dhw_cop_ = s; }

  void set_heating_consumed(sensor::Sensor *s)                { heating_consumed_ = s; }
  void set_heating_produced(sensor::Sensor *s)                { heating_produced_ = s; }
  void set_heating_cop(sensor::Sensor *s)                     { heating_cop_ = s; }
  void set_cooling_consumed(sensor::Sensor *s)                { cooling_consumed_ = s; }
  void set_cooling_produced(sensor::Sensor *s)                { cooling_produced_ = s; }
  void set_cooling_cop(sensor::Sensor *s)                     { cooling_cop_ = s; }
  void set_operation_mode(sensor::Sensor *s)                  { operation_mode_ = s; }

  // Flow temp targets
  void set_z1_flow_temp_target(sensor::Sensor *s)             { z1_flow_temp_target_ = s; }
  void set_z2_flow_temp_target(sensor::Sensor *s)             { z2_flow_temp_target_ = s; }

  void set_ow_sensor_0(sensor::Sensor *s)                     { ow_sensor_[0] = s; }
  void set_ow_sensor_1(sensor::Sensor *s)                     { ow_sensor_[1] = s; }
  void set_ow_sensor_2(sensor::Sensor *s)                     { ow_sensor_[2] = s; }
  void set_ow_sensor_3(sensor::Sensor *s)                     { ow_sensor_[3] = s; }
  void set_ow_sensor_4(sensor::Sensor *s)                     { ow_sensor_[4] = s; }
  void set_ow_sensor_5(sensor::Sensor *s)                     { ow_sensor_[5] = s; }
  void set_ow_offset_0(number::Number *n)                     { ow_offset_[0] = n; }
  void set_ow_offset_1(number::Number *n)                     { ow_offset_[1] = n; }
  void set_ow_offset_2(number::Number *n)                     { ow_offset_[2] = n; }
  void set_ow_offset_3(number::Number *n)                     { ow_offset_[3] = n; }
  void set_ow_offset_4(number::Number *n)                     { ow_offset_[4] = n; }
  void set_ow_offset_5(number::Number *n)                     { ow_offset_[5] = n; }
  void set_ow_sel_feed(select::Select *s)                     { ow_sel_[OW_FEED] = s; }
  void set_ow_sel_return(select::Select *s)                   { ow_sel_[OW_RETURN] = s; }
  void set_ow_sel_z1(select::Select *s)                       { ow_sel_[OW_Z1] = s; }
  void set_ow_sel_z2(select::Select *s)                       { ow_sel_[OW_Z2] = s; }
  void set_ow_sel_z1_feed(select::Select *s)                  { ow_sel_[OW_Z1_FEED] = s; }
  void set_ow_sel_z1_return(select::Select *s)                { ow_sel_[OW_Z1_RETURN] = s; }
  void set_ow_sel_z2_feed(select::Select *s)                  { ow_sel_[OW_Z2_FEED] = s; }
  void set_ow_sel_z2_return(select::Select *s)                { ow_sel_[OW_Z2_RETURN] = s; }
  void set_ow_role_feed(sensor::Sensor *s)                    { ow_role_[OW_FEED] = s; }
  void set_ow_role_return(sensor::Sensor *s)                  { ow_role_[OW_RETURN] = s; }
  void set_ow_role_z1(sensor::Sensor *s)                      { ow_role_[OW_Z1] = s; }
  void set_ow_role_z2(sensor::Sensor *s)                      { ow_role_[OW_Z2] = s; }
  void set_ow_role_z1_feed(sensor::Sensor *s)                 { ow_role_[OW_Z1_FEED] = s; }
  void set_ow_role_z1_return(sensor::Sensor *s)               { ow_role_[OW_Z1_RETURN] = s; }
  void set_ow_role_z2_feed(sensor::Sensor *s)                 { ow_role_[OW_Z2_FEED] = s; }
  void set_ow_role_z2_return(sensor::Sensor *s)               { ow_role_[OW_Z2_RETURN] = s; }

  // Binary sensors
  void set_status_compressor(binary_sensor::BinarySensor *b)  { status_compressor_ = b; }
  void set_status_booster(binary_sensor::BinarySensor *b)     { status_booster_ = b; }
  void set_status_defrost(binary_sensor::BinarySensor *b)     { status_defrost_ = b; }
  void set_status_water_pump(binary_sensor::BinarySensor *b)  { status_water_pump_ = b; }
  void set_status_in1_request(binary_sensor::BinarySensor *b) { status_in1_request_ = b; }
  void set_status_in6_request(binary_sensor::BinarySensor *b) { status_in6_request_ = b; }
  void set_status_zone2_enabled(binary_sensor::BinarySensor *b) { status_zone2_enabled_ = b; }
  void set_status_short_cycle_lockout(binary_sensor::BinarySensor *b) { status_short_cycle_lockout_ = b; }

  // Text sensors
  void set_version(text_sensor::TextSensor *t)                { version_ = t; }

  // Switches
  void set_sw_auto_adaptive(switch_::Switch *s)               { sw_auto_adaptive_ = s; }
  void set_sw_defrost_mit(switch_::Switch *s)                 { sw_defrost_mit_ = s; }
  void set_sw_smart_boost(switch_::Switch *s)                 { sw_smart_boost_ = s; }
  void set_sw_force_dhw(switch_::Switch *s)                   { sw_force_dhw_ = s; }
  void set_sw_oil_return_enabled(switch_::Switch *s)          { sw_oil_return_enabled_ = s; }
  void set_sw_ow_enable(switch_::Switch *s)                   { sw_ow_enable_ = s; }
  void set_pred_sc_switch(switch_::Switch *s)                 { pred_sc_switch_ = s; }
  void set_sw_power_mode(switch_::Switch *s)                  { sw_power_mode_ = s; }
  void set_sw_service_codes_enabled(switch_::Switch *s)        { sw_service_codes_enabled_ = s; }
  void set_sw_uart_debug_enabled(switch_::Switch *s)           { sw_uart_debug_enabled_ = s; }
  void set_sw_holiday_mode(switch_::Switch *s)                 { sw_holiday_mode_ = s; }
  void set_sw_legionella_dhw_automation(switch_::Switch *s)    { sw_legionella_dhw_automation_ = s; }

  // Server control
  void set_sw_server_control(switch_::Switch *s)              { sw_server_control_ = s; }
  void set_sw_sc_prohibit_dhw(switch_::Switch *s)             { sw_sc_prohibit_dhw_ = s; }
  void set_sw_sc_prohibit_z1_heating(switch_::Switch *s)      { sw_sc_prohibit_z1_heating_ = s; }
  void set_sw_sc_prohibit_z1_cooling(switch_::Switch *s)      { sw_sc_prohibit_z1_cooling_ = s; }
  void set_sw_sc_prohibit_z2_heating(switch_::Switch *s)      { sw_sc_prohibit_z2_heating_ = s; }
  void set_sw_sc_prohibit_z2_cooling(switch_::Switch *s)      { sw_sc_prohibit_z2_cooling_ = s; }

  // Selects
  void set_sel_heating_system_type(select::Select *s)         { sel_heating_system_type_ = s; }
  void set_sel_room_temp_source_z1(select::Select *s)         { sel_room_temp_source_z1_ = s; }
  void set_sel_room_temp_source_z2(select::Select *s)         { sel_room_temp_source_z2_ = s; }
  void set_sel_operating_mode_z1(select::Select *s)           { sel_operating_mode_z1_ = s; }
  void set_sel_operating_mode_z2(select::Select *s)           { sel_operating_mode_z2_ = s; }
  void set_sel_temp_source_z1(select::Select *s)              { sel_temp_source_z1_ = s; }
  void set_sel_temp_source_z2(select::Select *s)              { sel_temp_source_z2_ = s; }
  void set_lockout_duration(select::Select *s)                { lockout_duration_ = s; }
  void set_lockout_strategy(select::Select *s)                { lockout_strategy_ = s; }

  // Numbers
  void set_num_aa_setpoint_bias(number::Number *n)            { num_aa_setpoint_bias_ = n; }
  void set_num_max_flow_temp(number::Number *n)               { num_max_flow_temp_ = n; }
  void set_num_min_flow_temp(number::Number *n)               { num_min_flow_temp_ = n; }
  void set_num_max_flow_temp_z2(number::Number *n)            { num_max_flow_temp_z2_ = n; }
  void set_num_min_flow_temp_z2(number::Number *n)            { num_min_flow_temp_z2_ = n; }
  void set_num_hysteresis_z1(number::Number *n)               { num_hysteresis_z1_ = n; }
  void set_num_hysteresis_z2(number::Number *n)               { num_hysteresis_z2_ = n; }
  void set_num_legionella_dhw_setpoint(number::Number *n)      { num_legionella_dhw_setpoint_ = n; }
  void set_num_oil_return_low_freq(number::Number *n)         { num_oil_return_low_freq_ = n; }
  void set_num_oil_return_low_hours(number::Number *n)        { num_oil_return_low_hours_ = n; }
  void set_num_oil_return_duration_min(number::Number *n)     { num_oil_return_duration_min_ = n; }
  void set_num_oil_return_flow_delta_k(number::Number *n)     { num_oil_return_flow_delta_k_ = n; }
  void set_bin_oil_return_active(binary_sensor::BinarySensor *b) { bin_oil_return_active_ = b; }
  void set_sensor_oil_return_low_speed_hours(sensor::Sensor *s)  { sensor_oil_return_low_speed_hours_ = s; }
  void set_minimum_compressor_on_time(number::Number *n)      { minimum_compressor_on_time_ = n; }
  void set_num_feed_step_limit_delta(number::Number *n)       { num_feed_step_limit_delta_ = n; }

  // Cooling settings (numbers)
  void set_num_cooling_smart_start_z1(number::Number *n)      { num_cooling_smart_start_z1_ = n; }
  void set_num_min_cooling_flow_z1(number::Number *n)         { num_min_cooling_flow_z1_ = n; }
  void set_num_min_cooling_flow_z2(number::Number *n)         { num_min_cooling_flow_z2_ = n; }
  void set_num_temperature_feedback_z1(number::Number *n)     { num_temperature_feedback_z1_ = n; }
  void set_num_temperature_feedback_z2(number::Number *n)     { num_temperature_feedback_z2_ = n; }

  // Climate
  void set_dhw_climate(climate::Climate *c)                   { dhw_climate_ = c; }
  void set_virtual_climate_z1(climate::Climate *c)            { virtual_climate_z1_ = c; }
  void set_virtual_climate_z2(climate::Climate *c)            { virtual_climate_z2_ = c; }
  void set_heatpump_climate_z1(climate::Climate *c)           { heatpump_climate_z1_ = c; }
  void set_heatpump_climate_z2(climate::Climate *c)           { heatpump_climate_z2_ = c; }
  void set_flow_climate_z1(climate::Climate *c)               { flow_climate_z1_ = c; }
  void set_flow_climate_z2(climate::Climate *c)               { flow_climate_z2_ = c; }

  // Virtual thermostat wiring test (/vt-test)
  void set_sw_relay_z1(switch_::Switch *s)                   { sw_relay_z1_ = s; }
  void set_sw_relay_z2(switch_::Switch *s)                   { sw_relay_z2_ = s; }
  void set_sw_odin_override_z1(switch_::Switch *s)           { sw_odin_override_z1_ = s; }
  void set_sw_odin_override_z2(switch_::Switch *s)           { sw_odin_override_z2_ = s; }
  void set_num_vt_input_z1(number::Number *n)                { num_vt_input_z1_ = n; }
  void set_num_vt_input_z2(number::Number *n)                { num_vt_input_z2_ = n; }

  // Globals
  void set_ui_use_room_z1(esphome::globals::RestoringGlobalsComponent<bool> *g) { ui_use_room_z1_ = g; }
  void set_ui_use_room_z2(esphome::globals::RestoringGlobalsComponent<bool> *g) { ui_use_room_z2_ = g; }
  void set_legionella_saved_dhw_setpoint(esphome::globals::RestoringGlobalsComponent<float> *g) { legionella_saved_dhw_setpoint_ = g; }

  // Buttons
  void set_short_cycle_mitigation_button(button::Button *b)   { short_cycle_mitigation_button_ = b; }
  void set_regular_dhw_button(button::Button *b)              { regular_dhw_button_ = b; }
  void set_reboot_button(button::Button *b)                   { reboot_button_ = b; }

  void set_txt_mqtt_broker_ip(text::Text *t)                  { txt_mqtt_broker_ip_ = t; }
  void set_txt_mqtt_broker_port(text::Text *t)                { txt_mqtt_broker_port_ = t; }
  void set_txt_mqtt_user(text::Text *t)                       { txt_mqtt_user_ = t; }
  void set_txt_mqtt_password(text::Text *t)                   { txt_mqtt_password_ = t; }
  void set_txt_mqtt_topic_prefix(text::Text *t)               { txt_mqtt_topic_prefix_ = t; }
  void set_solver_kwh_meter_feedback_source(select::Select *s) { solver_kwh_meter_feedback_source_ = s; }
  void set_solver_kwh_meter_feedback(number::Number *n)       { solver_kwh_meter_feedback_ = n; }


  // AsyncWebHandler
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  bool isRequestHandlerTrivial() const override { return false; }
  // esphome's web_server_idf framework fully drains the body of any POST
  // whose Content-Type isn't application/x-www-form-urlencoded or
  // multipart/form-data (e.g. our application/json) via this callback
  // *before* calling handleRequest()
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;


 protected:
  void handle_root_(AsyncWebServerRequest *request);
  void handle_setup_(AsyncWebServerRequest *request);
  void handle_vt_test_(AsyncWebServerRequest *request);
  void handle_state_(AsyncWebServerRequest *request);
  void handle_set_(AsyncWebServerRequest *request);
  void dispatch_set_(const std::string &key, const std::string &sval, float fval, bool is_string);

  std::vector<DashboardAction> action_queue_;
  SemaphoreHandle_t action_lock_ = NULL;

  // Accumulates the raw POST body across handleBody() calls (see comment on
  // handleBody() above); consumed and cleared by handle_set_().
  std::string post_body_;
  bool post_body_oversized_{false};

  // Component
  ecodan::EcodanHeatpump *ecodan_{nullptr};

  // Members
  web_server_base::WebServerBase *base_{nullptr};

  // Sensors
  sensor::Sensor *hp_feed_temp_{nullptr};
  sensor::Sensor *hp_return_temp_{nullptr};
  sensor::Sensor *outside_temp_{nullptr};
  sensor::Sensor *liquid_pipe_temp_{nullptr};
  sensor::Sensor *condensing_temp_{nullptr};
  sensor::Sensor *compressor_frequency_{nullptr};
  sensor::Sensor *flow_rate_{nullptr};
  sensor::Sensor *computed_output_power_{nullptr};
  sensor::Sensor *daily_computed_output_power_{nullptr};
  sensor::Sensor *daily_total_energy_consumption_{nullptr};
  sensor::Sensor *compressor_starts_{nullptr};
  sensor::Sensor *runtime_{nullptr};
  sensor::Sensor *wifi_signal_db_{nullptr};
  sensor::Sensor *dhw_temp_{nullptr};
  sensor::Sensor *dhw_flow_temp_target_{nullptr};
  sensor::Sensor *dhw_flow_temp_drop_{nullptr};
  sensor::Sensor *dhw_consumed_{nullptr};
  sensor::Sensor *dhw_delivered_{nullptr};
  sensor::Sensor *dhw_cop_{nullptr};
  sensor::Sensor *heating_consumed_{nullptr};
  sensor::Sensor *heating_produced_{nullptr};
  sensor::Sensor *heating_cop_{nullptr};
  sensor::Sensor *cooling_consumed_{nullptr};
  sensor::Sensor *cooling_produced_{nullptr};
  sensor::Sensor *cooling_cop_{nullptr};
  sensor::Sensor *z1_flow_temp_target_{nullptr};
  sensor::Sensor *z2_flow_temp_target_{nullptr};
  sensor::Sensor *auto_adaptive_setpoint_bias_{nullptr};
  sensor::Sensor *maximum_heating_flow_temp_{nullptr};
  sensor::Sensor *minimum_heating_flow_temp_{nullptr};
  sensor::Sensor *thermostat_hysteresis_z1_{nullptr};
  sensor::Sensor *thermostat_hysteresis_z2_{nullptr};
  sensor::Sensor *operation_mode_{nullptr};

  // Binary sensors
  binary_sensor::BinarySensor *status_compressor_{nullptr};
  binary_sensor::BinarySensor *status_booster_{nullptr};
  binary_sensor::BinarySensor *status_defrost_{nullptr};
  binary_sensor::BinarySensor *status_water_pump_{nullptr};
  binary_sensor::BinarySensor *status_in1_request_{nullptr};
  binary_sensor::BinarySensor *status_in6_request_{nullptr};
  binary_sensor::BinarySensor *status_zone2_enabled_{nullptr};
  binary_sensor::BinarySensor *status_short_cycle_lockout_{nullptr};

  // Text sensors
  text_sensor::TextSensor *version_{nullptr};

  // Switches
  switch_::Switch *sw_auto_adaptive_{nullptr};
  switch_::Switch *sw_defrost_mit_{nullptr};
  switch_::Switch *sw_smart_boost_{nullptr};
  switch_::Switch *sw_force_dhw_{nullptr};
  switch_::Switch *sw_oil_return_enabled_{nullptr};
  binary_sensor::BinarySensor *bin_oil_return_active_{nullptr};
  switch_::Switch *sw_ow_enable_{nullptr};
  switch_::Switch *pred_sc_switch_{nullptr};
  switch_::Switch *sw_power_mode_{nullptr};
  switch_::Switch *sw_service_codes_enabled_{nullptr};
  switch_::Switch *sw_uart_debug_enabled_{nullptr};
  switch_::Switch *sw_holiday_mode_{nullptr};
  switch_::Switch *sw_legionella_dhw_automation_{nullptr};

  // Selects
  select::Select *sel_heating_system_type_{nullptr};
  select::Select *sel_room_temp_source_z1_{nullptr};
  select::Select *sel_room_temp_source_z2_{nullptr};
  select::Select *sel_operating_mode_z1_{nullptr};
  select::Select *sel_operating_mode_z2_{nullptr};
  select::Select *sel_temp_source_z1_{nullptr};
  select::Select *sel_temp_source_z2_{nullptr};
  select::Select *lockout_duration_{nullptr};
  select::Select *lockout_strategy_{nullptr};

  // Numbers
  number::Number *num_aa_setpoint_bias_{nullptr};
  number::Number *num_max_flow_temp_{nullptr};
  number::Number *num_min_flow_temp_{nullptr};
  number::Number *num_max_flow_temp_z2_{nullptr};
  number::Number *num_min_flow_temp_z2_{nullptr};
  number::Number *num_hysteresis_z1_{nullptr};
  number::Number *num_hysteresis_z2_{nullptr};
  number::Number *num_cooling_smart_start_z1_{nullptr};
  number::Number *num_min_cooling_flow_z1_{nullptr};
  number::Number *num_min_cooling_flow_z2_{nullptr};
  number::Number *num_temperature_feedback_z1_{nullptr};
  number::Number *num_temperature_feedback_z2_{nullptr};
  number::Number *minimum_compressor_on_time_{nullptr};
  number::Number *num_feed_step_limit_delta_{nullptr};

  // Climate
  climate::Climate *dhw_climate_{nullptr};
  climate::Climate *virtual_climate_z1_{nullptr};
  climate::Climate *virtual_climate_z2_{nullptr};
  climate::Climate *heatpump_climate_z1_{nullptr};
  climate::Climate *heatpump_climate_z2_{nullptr};
  climate::Climate *flow_climate_z1_{nullptr};
  climate::Climate *flow_climate_z2_{nullptr};

  // Virtual thermostat wiring test (/vt-test)
  switch_::Switch *sw_relay_z1_{nullptr};
  switch_::Switch *sw_relay_z2_{nullptr};
  switch_::Switch *sw_odin_override_z1_{nullptr};
  switch_::Switch *sw_odin_override_z2_{nullptr};
  number::Number *num_vt_input_z1_{nullptr};
  number::Number *num_vt_input_z2_{nullptr};
  bool vt_forced_[2]{false, false};
  uint32_t vt_force_until_ms_[2]{0, 0};

  esphome::globals::RestoringGlobalsComponent<bool> *ui_use_room_z1_{nullptr};
  esphome::globals::RestoringGlobalsComponent<bool> *ui_use_room_z2_{nullptr};
  esphome::globals::RestoringGlobalsComponent<float> *legionella_saved_dhw_setpoint_{nullptr};


  // Server control switches
  switch_::Switch *sw_server_control_{nullptr};
  switch_::Switch *sw_sc_prohibit_dhw_{nullptr};
  switch_::Switch *sw_sc_prohibit_z1_heating_{nullptr};
  switch_::Switch *sw_sc_prohibit_z1_cooling_{nullptr};
  switch_::Switch *sw_sc_prohibit_z2_heating_{nullptr};
  switch_::Switch *sw_sc_prohibit_z2_cooling_{nullptr};
  text::Text *txt_mqtt_broker_ip_{nullptr};
  text::Text *txt_mqtt_broker_port_{nullptr};
  text::Text *txt_mqtt_user_{nullptr};
  text::Text *txt_mqtt_password_{nullptr};
  text::Text *txt_mqtt_topic_prefix_{nullptr};
  select::Select *solver_kwh_meter_feedback_source_{nullptr};
  number::Number *solver_kwh_meter_feedback_{nullptr};

  number::Number *num_legionella_dhw_setpoint_{nullptr};

  number::Number *num_oil_return_low_freq_{nullptr};
  number::Number *num_oil_return_low_hours_{nullptr};
  number::Number *num_oil_return_duration_min_{nullptr};
  number::Number *num_oil_return_flow_delta_k_{nullptr};
  sensor::Sensor *sensor_oil_return_low_speed_hours_{nullptr};

  sensor::Sensor *ow_sensor_[OW_PROBE_COUNT]{nullptr};
  number::Number *ow_offset_[OW_PROBE_COUNT]{nullptr};
  select::Select *ow_sel_[OW_ROLE_COUNT]{nullptr};
  sensor::Sensor *ow_role_[OW_ROLE_COUNT]{nullptr};

  // Buttons
  button::Button *short_cycle_mitigation_button_{nullptr};
  button::Button *regular_dhw_button_{nullptr};
  button::Button *reboot_button_{nullptr};

 private:

  // ── LittleFS history buffers ──────────────────────────────────────────────

  // Minute-record RAM buffers (batch writes to reduce flash wear)
  MinuteRecord lfs_write_buf_[LFS_FLUSH_COUNT];
  size_t       lfs_write_buf_count_{0};

  MinuteRecord lfs_flush_snap_[LFS_FLUSH_COUNT]; // snapshot handed to lfs_task_
  size_t       lfs_flush_snap_count_{0};
  size_t       lfs_flush_write_pos_{0};

  MinuteRecord http_wb_snap_[LFS_FLUSH_COUNT];   // read-side snapshot for HTTP
  size_t       http_wb_count_{0};
  // Records still on their way to flash, which a dump has to read from RAM.
  MinuteRecord http_fs_snap_[LFS_FLUSH_COUNT];

  int16_t last_hist_prod_{-32768};

  size_t            history_head_{0};
  size_t            history_count_{0};
  size_t            history_max_{MAX_MINUTES};
  // Bumped when lfs_flush_snap_ is re-armed, so the flush clears only its own.
  uint32_t          lfs_flush_gen_{0};
  SemaphoreHandle_t history_mutex_{NULL};
  uint32_t          last_history_time_{0};
  uint32_t          last_header_persist_ms_{0};   // head/count bookmark, see LFS_HEADER_PERSIST_MS

  size_t            daily_max_{MAX_DAILY};
  size_t            daily_head_{0};
  size_t            daily_count_{0};
  // The slot the last filed day owns, so a day measured again rewrites itself.
  bool              daily_slot_valid_{false};
  size_t            daily_last_pos_{0};
  uint32_t          daily_last_ts_{0};
  DailyPerfTracker  daily_perf_;


  void setup_lfs();
  // Ring growth and retired-archive reclaim, deferred to lfs_task_.
  void run_deferred_lfs_work_();
  static void lfs_task_(void* arg);

  // ── Minute-archive restore, see MinuteImport ──────────────────────────────
  void feed_minute_import_(const uint8_t *data, size_t len, size_t index);
  bool begin_minute_import_();
  bool stage_minute_record_(const MinuteRecord &rec);
  bool flush_minute_batch_();
  void abort_minute_import_();
  void apply_minute_import_();   // runs on lfs_task_

  TaskHandle_t      lfs_task_handle_{nullptr};
  SemaphoreHandle_t lfs_trigger_{nullptr};

  bool              lfs_mounted_{false}; 
  bool              lfs_deferred_pending_{false};
  bool              lfs_resizing_{false};      // ring rename+copy in progress, readers must stay off
  uint32_t          lfs_row_addr_{0};    // the table's history row, 0 = no such row
  uint32_t          lfs_row_size_{0};
  uint32_t          lfs_used_addr_{0};   // the partition history really mounted on
  uint32_t          lfs_used_size_{0};
  uint32_t          lfs_flash_size_{0};
  uint32_t          lfs_flash_chip_{0};   // what the chip really holds, vs what we may address

  bool              lfs_reserved_{false};  // that area is the csv's, not a table row
  char              lfs_reason_[176]{"history storage is not mounted"};  // what a user can paste

  bool              lfs_hourly_reclaimed_{false};
  uint32_t          lfs_boot_ms_{0};
  uint8_t           lfs_grow_attempts_{0};

  // ── Minute restore: staged in LFS_MINUTES_IMPORT_PATH, swapped by lfs_task_, answered over minute_import_done_ ──
  static constexpr size_t MINUTE_IMPORT_BATCH = 64;  // records per staging write

  struct MinuteImport {
    bool     active{false};             // a transfer is open
    bool     failed{false};
    const char* fail_msg{nullptr};      // fixed strings, never request bytes
    FILE*    staging{nullptr};
    CircularFileHeader hdr{};
    size_t   hdr_have{0};               // container header bytes collected
    uint8_t  part[sizeof(MinuteRecord)];  // sub-record carry between chunks
    size_t   part_len{0};
    std::unique_ptr<uint8_t[]> batch;   // MINUTE_IMPORT_BATCH records
    size_t   batch_len{0};
    size_t   keep{0};                   // records the live ring can hold
    size_t   skip{0};                   // oldest surplus, dropped on arrival
    size_t   seen{0};                   // records past the container header
    size_t   staged{0};                 // records in the staging file
    bool     apply_requested{false};    // lfs_task_ owns the rest
    bool     apply_ok{false};
    size_t   apply_written{0};
    const char* apply_fail{nullptr};
  };
  MinuteImport      minute_import_;
  SemaphoreHandle_t minute_import_done_{NULL};

  // ── Snapshot (thread-safe sensor cache) ──────────────────────────────────

  DashboardSnapshot current_snapshot_;
  SemaphoreHandle_t snapshot_mutex_ = NULL;
  uint32_t          last_snapshot_time_{0};
  void update_snapshot_();



  // ── HTTP helpers ──────────────────────────────────────────────────────────

  void record_history_();
  void capture_daily_perf_(time_t ts);
  void handle_daily_request_(AsyncWebServerRequest *request);
  void handle_history_request_(AsyncWebServerRequest *request);
  void send_minute_history_(httpd_req_t *req, uint32_t from_ts, uint32_t to_ts);
  void handle_export_minutes_(AsyncWebServerRequest *request);
  void handle_import_minutes_(AsyncWebServerRequest *request);
  void handle_js_(AsyncWebServerRequest *request);
  void handle_favicon_(AsyncWebServerRequest *request);
  void send_chunked_(AsyncWebServerRequest *request, const char *content_type,
                     const uint8_t *data, size_t length, const char *cache_control);
  static int16_t pack_temp_(float val);
  static bool bin_state_(binary_sensor::BinarySensor *b);

  time_t timestamp() const;
};

} // namespace asgard_dashboard
} // namespace esphome