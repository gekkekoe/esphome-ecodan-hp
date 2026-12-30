#include "asgard_dashboard.h"
#include "dashboard_html.h"
#include "setup_html.h"
#include "vt_test_html.h"
#include "dashboard_js.h"
#include "favicon_svg.h"
#include "favicon_ico.h"
#include "esphome/core/log.h"
#include "esphome/core/application.h"
#include <esp_http_server.h>
#include <esp_netif.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <memory>
#include <esp_littlefs.h>
#include <sys/stat.h>
#include <string>
#include "esphome/components/ecodan/ecodan.h"

// #include "esp_heap_caps.h"

namespace esphome {
namespace asgard_dashboard {

static const char *const TAG = "asgard_dashboard";

static const char *const OW_MAP_KEYS[OW_ROLE_COUNT] = {
    "ow_map_feed", "ow_map_return", "ow_map_z1", "ow_map_z2",
    "ow_map_z1_feed", "ow_map_z1_return", "ow_map_z2_feed", "ow_map_z2_return"};
static const char *const OW_ROLE_KEYS[OW_ROLE_COUNT] = {
    "ow_role_feed", "ow_role_return", "ow_role_z1", "ow_role_z2",
    "ow_role_z1_feed", "ow_role_z1_return", "ow_role_z2_feed", "ow_role_z2_return"};

static const char *const OW_SENSOR_KEYS[OW_PROBE_COUNT] = {"ow_sensor_0", "ow_sensor_1", "ow_sensor_2",
                                                           "ow_sensor_3", "ow_sensor_4", "ow_sensor_5"};
static const char *const OW_OFFSET_KEYS[OW_PROBE_COUNT] = {"ow_offset_0", "ow_offset_1", "ow_offset_2",
                                                           "ow_offset_3", "ow_offset_4", "ow_offset_5"};
static const char *const OW_OFFSET_LIM_KEYS[OW_PROBE_COUNT] = {"ow_offset_0_lim", "ow_offset_1_lim",
                                                               "ow_offset_2_lim", "ow_offset_3_lim",
                                                               "ow_offset_4_lim", "ow_offset_5_lim"};

//#define TEST_TS
time_t EcodanDashboard::timestamp() const {
#ifndef TEST_TS
  if (this->ecodan_ != nullptr) {
    auto status = this->ecodan_->get_status();
    return status.timestamp();
  }

  return -1; 
#else
  struct tm t = {0};
  t.tm_year = 2026 - 1900;
  t.tm_mon  = 5 - 1;       
  t.tm_mday = 22;          // (1 - 31)
  t.tm_hour = 18;          // (0 - 23)
  t.tm_min  = 54;          // mins (0 - 59)
  t.tm_sec  = 0;           // secs (0 - 59)
  time_t simulated_start_time = mktime(&t);
  auto new_time = simulated_start_time + (millis() / 1000);
  return new_time;
#endif
}

void EcodanDashboard::setup() {
  ESP_LOGI(TAG, "Setting up Ecodan Dashboard on /dashboard");
  
  action_lock_ = xSemaphoreCreateMutex();
  snapshot_mutex_ = xSemaphoreCreateMutex();
  history_mutex_ = xSemaphoreCreateMutex();

  this->setup_lfs();

  if (this->lfs_mounted_) {
    // ── LFS task (history persistence) ────────────────────────────────────
    this->lfs_trigger_ = xSemaphoreCreateBinary();
    this->minute_import_done_ = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(
      EcodanDashboard::lfs_task_,
      "lfs_hist",
      8192,
      this,
      1,
      &this->lfs_task_handle_,
      1
    );
  }

  base_->init();
  base_->add_handler(this);
}

void EcodanDashboard::loop() {
  uint32_t now = millis();

  if (this->lfs_mounted_) {
    if (now - last_history_time_ >= 60000 || last_history_time_ == 0) {
      last_history_time_ = now;
      record_history_();
    }
  }

  if (now - last_snapshot_time_ >= 1000 || last_snapshot_time_ == 0) {
    last_snapshot_time_ = now;
    update_snapshot_();
  }
  // A hand-closed contact from /vt-test is a continuous heat demand: release it
  // on timeout, and immediately when the thermostat takes the zone back.
  for (int z = 0; z < 2; z++) {
    if (!vt_forced_[z]) continue;
    climate::Climate *c = (z == 0) ? virtual_climate_z1_ : virtual_climate_z2_;
    switch_::Switch *relay = (z == 0) ? sw_relay_z1_ : sw_relay_z2_;
    const bool takeover = (c != nullptr && c->mode != climate::CLIMATE_MODE_OFF);
    if (takeover || (int32_t) (vt_force_until_ms_[z] - now) <= 0) {
      if (relay != nullptr) relay->turn_off();
      vt_forced_[z] = false;
      vt_force_until_ms_[z] = 0;
      ESP_LOGW(TAG, "vt_test: zone %d contact released automatically (%s)", z + 1,
               takeover ? "thermostat took over" : "timeout");
    }
  }


  std::vector<DashboardAction> todo;
  
  if (action_lock_ != NULL && xSemaphoreTake(action_lock_, pdMS_TO_TICKS(100)) == pdTRUE) {
    if (action_queue_.empty()) {
      xSemaphoreGive(action_lock_);
      return;
    }
    
    todo = action_queue_;
    action_queue_.clear();
    xSemaphoreGive(action_lock_);
  } else {
    ESP_LOGW(TAG, "Failed to acquire action_lock_ in loop (Timeout)");
    return;
  }

  for (const auto &act : todo) {
    this->dispatch_set_(act.key, act.s_value, act.f_value, act.is_string);
  }
}


bool EcodanDashboard::canHandle(AsyncWebServerRequest *request) const {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  auto url = request->url_to(url_buf);
  // Query strings must not affect routing: /vt-test?nocheck is still /vt-test.
  char *url_q_ = strchr(url_buf, '?');
  if (url_q_ != nullptr) *url_q_ = '\0';
  return (url == "/dashboard" || url == "/dashboard/" ||
          url == "/setup" ||
          url == "/vt-test" ||
          url == "/dashboard/setup" ||
          url == "/dashboard/state" || url == "/dashboard/set" ||
          url == "/dashboard/history" || url == "/dashboard/daily" ||
          url == "/dashboard/odin" ||
          url == "/dashboard/export/minutes" || url == "/dashboard/import/minutes" ||
          url == "/js/chart.js" || url == "/js/hammer.js" || url == "/js/zoom.js" ||
          url == "/favicon.ico" || url == "/favicon.svg");
}

void EcodanDashboard::handleRequest(AsyncWebServerRequest *request) {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  auto url = request->url_to(url_buf);
  char *url_q_ = strchr(url_buf, '?');
  if (url_q_ != nullptr) *url_q_ = '\0';
  
  if      (url == "/dashboard" || url == "/dashboard/") handle_root_(request);
  else if (url == "/setup" || url == "/dashboard/setup")   handle_setup_(request);
  else if (url == "/vt-test" || url == "/vt-test/")            handle_vt_test_(request);
  else if (url == "/dashboard/state")                   handle_state_(request);
  else if (url == "/dashboard/set")                     handle_set_(request);
  else if (url == "/dashboard/history")                 handle_history_request_(request);
  else if (url == "/dashboard/daily")                 handle_daily_request_(request);
  else if (url == "/dashboard/export/minutes")        handle_export_minutes_(request);
  else if (url == "/dashboard/import/minutes")        handle_import_minutes_(request);
  else if (url == "/js/chart.js" || url == "/js/hammer.js" || url == "/js/zoom.js") {
    handle_js_(request);
  }
  else if (url == "/favicon.ico" || url == "/favicon.svg") {
    handle_favicon_(request);
  }
  else {
    httpd_req_t *req_404 = *request;
    httpd_resp_set_status(req_404, "404 Not Found");
    httpd_resp_set_type(req_404, "text/plain");
    httpd_resp_set_hdr(req_404, "Connection", "close");
    httpd_resp_send(req_404, "Not found", HTTPD_RESP_USE_STRLEN);
  }
}

void EcodanDashboard::send_chunked_(AsyncWebServerRequest *request, const char *content_type, const uint8_t *data, size_t length, const char *cache_control) {
  // Extract the native ESP-IDF request pointer
  httpd_req_t *req = *request;
  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, content_type);
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Connection", "close");

  if (cache_control != nullptr) {
    httpd_resp_set_hdr(req, "Cache-Control", cache_control);
  }

  size_t index = 0;
  size_t remaining = length;
  const size_t chunk_size = 2048;

  while (remaining > 0) {
    size_t to_send = (remaining < chunk_size) ? remaining : chunk_size;
    
    // Prevent lwIP crash by checking if the client disconnected
    if (httpd_resp_send_chunk(req, (const char*)(data + index), to_send) != ESP_OK) {
        return; 
    }
    
    index += to_send;
    remaining -= to_send;
  }

  httpd_resp_send_chunk(req, nullptr, 0);
}

void EcodanDashboard::handle_root_(AsyncWebServerRequest *request) {
  send_chunked_(request, "text/html", DASHBOARD_HTML_GZ, DASHBOARD_HTML_GZ_LEN, "no-cache");
}

void EcodanDashboard::handle_setup_(AsyncWebServerRequest *request) {
  send_chunked_(request, "text/html", SETUP_HTML_GZ, SETUP_HTML_GZ_LEN, "no-cache");
}

void EcodanDashboard::handle_vt_test_(AsyncWebServerRequest *request) {
  send_chunked_(request, "text/html", VT_TEST_HTML_GZ, VT_TEST_HTML_GZ_LEN, "no-cache");
}

void EcodanDashboard::handle_js_(AsyncWebServerRequest *request) {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  auto url = request->url_to(url_buf);
  const uint8_t *file_data = nullptr;
  size_t file_len = 0;

  // Determine which file to serve
  if (url == "/js/chart.js") {
    file_data = CHARTJS_GZ;
    file_len = CHARTJS_GZ_LEN;
  } else if (url == "/js/hammer.js") {
    file_data = HAMMERJS_GZ;
    file_len = HAMMERJS_GZ_LEN;
  } else if (url == "/js/zoom.js") {
    file_data = ZOOMJS_GZ;
    file_len = ZOOMJS_GZ_LEN;
  } else {
    httpd_req_t *req_404 = *request;
    httpd_resp_set_status(req_404, "404 Not Found");
    httpd_resp_set_type(req_404, "text/plain");
    httpd_resp_set_hdr(req_404, "Connection", "close");
    httpd_resp_send(req_404, "File not found", HTTPD_RESP_USE_STRLEN);
    return;
  }

  send_chunked_(request, "application/javascript", file_data, file_len, "public, max-age=31536000");
}

// /favicon.ico is what an operating system fetches from the origin itself when a link becomes a tile.
void EcodanDashboard::handle_favicon_(AsyncWebServerRequest *request) {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  auto url = request->url_to(url_buf);
  if (url == "/favicon.svg") {
    send_chunked_(request, "image/svg+xml", FAVICON_SVG_GZ, FAVICON_SVG_GZ_LEN, "public, max-age=86400");
  } else {
    send_chunked_(request, "image/x-icon", FAVICON_ICO_GZ, FAVICON_ICO_GZ_LEN, "public, max-age=86400");
  }
}

void EcodanDashboard::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                                  size_t total) {
  // A restore body is the raw archive, streamed into LFS, not a settings payload.
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  if (request->url_to(url_buf) == "/dashboard/import/minutes") {
    this->feed_minute_import_(data, len, index);
    return;
  }

  if (index == 0) {
    this->post_body_.clear();
    this->post_body_oversized_ = total > 1024;
    if (!this->post_body_oversized_) {
      this->post_body_.reserve(total);
    }
  }
  if (this->post_body_oversized_) {
    return;  // still drained by the framework; just don't accumulate it
  }
  this->post_body_.append(reinterpret_cast<const char *>(data), len);
}

void EcodanDashboard::handle_set_(AsyncWebServerRequest *request) {
  httpd_req_t *req = *request;

  if (request->method() != HTTP_POST) {
    httpd_resp_set_status(req, "405 Method Not Allowed");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "Method Not Allowed", HTTPD_RESP_USE_STRLEN);
    return;
  }

  // The request body was already fully consumed by the framework's
  // handle_raw_body_() before handleRequest()/handle_set_() ever runs (see
  // handleBody() above for why) -- there is nothing left to read from `req`
  // here, so we use the buffer handleBody() filled instead of httpd_req_recv().
  if (this->post_body_oversized_) {
    this->post_body_.clear();
    this->post_body_oversized_ = false;
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "Bad Request", HTTPD_RESP_USE_STRLEN);
    return;
  }

  if (this->post_body_.empty()) {
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "Empty body", HTTPD_RESP_USE_STRLEN);
    return;
  }

  const std::string body = std::move(this->post_body_);
  this->post_body_.clear();

  ESP_LOGI(TAG, "Dashboard POST body: %s", body.c_str());

  // Restore the original JSON parsing logic for keys and values
  char key[64] = {0};
  const char *kp = strstr(body.c_str(), "\"key\":");
  if (kp) {
    kp += 6;
    while (*kp == ' ' || *kp == '"') kp++;
    int i = 0;
    while (*kp && *kp != '"' && i < 63) key[i++] = *kp++;
  }

  if (strlen(key) == 0) {
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "Missing key", HTTPD_RESP_USE_STRLEN);
    return;
  }

  char strval[128] = {0};
  float fval = 0.0f;
  bool is_string = false;

  const char *vp = strstr(body.c_str(), "\"value\":");
  if (vp) {
    vp += 8;
    while (*vp == ' ') vp++;
    if (*vp == '"') {
      is_string = true;
      vp++;
      int i = 0;
      while (*vp && *vp != '"' && i < 127) strval[i++] = *vp++;
    } else {
      fval = static_cast<float>(atof(vp));
    }
  }

  ESP_LOGI(TAG, "Dashboard set: key=%s value=%s/%.2f", key,
           is_string ? strval : "-", is_string ? 0.0f : fval);

  // Queue the action safely to be executed on the ESPHome Main Thread
  if (action_lock_ != NULL && xSemaphoreTake(action_lock_, pdMS_TO_TICKS(100)) == pdTRUE) {
    action_queue_.push_back({
        std::string(key),
        std::string(strval),
        fval,
        is_string
    });
    xSemaphoreGive(action_lock_);
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
  } else {
    ESP_LOGW(TAG, "Failed to acquire action_lock_ in handle_set_ (Timeout)");
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, "System busy, try again", HTTPD_RESP_USE_STRLEN);
  }
}


void EcodanDashboard::dispatch_set_(const std::string &key, const std::string &sval, float fval, bool is_string) {
  if (key == "short_cycle_mitigation_button") {
      if (short_cycle_mitigation_button_ != nullptr) short_cycle_mitigation_button_->press();
      return;
  }
  if (key == "regular_dhw_button") {
      if (regular_dhw_button_ != nullptr) regular_dhw_button_->press();
      return;
  }
  if (key == "reboot_button") {
      if (reboot_button_ != nullptr) reboot_button_->press();
      return;
  }
  if (key == "capacity_limit") {
      if (ecodan_ == nullptr || !std::isfinite(fval)) return;
      const float pct = fval < 0.0f ? 0.0f : (fval > 100.0f ? 100.0f : fval);
      ecodan_->set_capacity_limit(static_cast<uint8_t>(pct));
      ESP_LOGI(TAG, "Compressor capacity limit set to %u %% from the dashboard", (unsigned) ecodan_->get_capacity_limit());
      return;
  }

  auto doSwitch = [&](switch_::Switch *sw) {
    if (!sw) { ESP_LOGW(TAG, "Switch not configured: key=%s", key.c_str()); return; }
    fval > 0.5f ? sw->turn_on() : sw->turn_off();
  };
  if (key == "auto_adaptive_control_enabled") { doSwitch(sw_auto_adaptive_); return; }
  if (key == "defrost_risk_handling_enabled") { doSwitch(sw_defrost_mit_);   return; }
  if (key == "smart_boost_enabled")           { doSwitch(sw_smart_boost_);   return; }
  if (key == "force_dhw")                     { doSwitch(sw_force_dhw_);     return; }
  if (key == "ow_enable")                     { doSwitch(sw_ow_enable_);     return; }
  if (key == "power_mode")                    { doSwitch(sw_power_mode_);    return; }
  if (key == "service_codes_enabled")           { doSwitch(sw_service_codes_enabled_); return; }
  if (key == "uart_debug_enabled")              { doSwitch(sw_uart_debug_enabled_); return; }
  if (key == "holiday_mode")                    { doSwitch(sw_holiday_mode_);        return; }
  if (key == "legionella_enabled")                { doSwitch(sw_legionella_dhw_automation_); return; }
  if (key == "oil_return_enabled")                { doSwitch(sw_oil_return_enabled_); return; }
  if (key == "predictive_short_cycle_control_enabled") { doSwitch(pred_sc_switch_);   return; }

  // Virtual thermostat wiring test (/vt-test): drive the zone contact by hand.
  // Refused while the zone thermostat is still calling for heat or the ODIN
  // override owns the relay — same interlock as the Manual Relay switch in YAML.
  if (key == "vt_test_relay_z1" || key == "vt_test_relay_z2") {
    const int z = (key.back() == '2') ? 1 : 0;
    switch_::Switch *relay = (z == 0) ? sw_relay_z1_ : sw_relay_z2_;
    switch_::Switch *ovr = (z == 0) ? sw_odin_override_z1_ : sw_odin_override_z2_;
    climate::Climate *c = (z == 0) ? virtual_climate_z1_ : virtual_climate_z2_;
    if (relay == nullptr) {
      ESP_LOGW(TAG, "vt_test: no relay configured for zone %d", z + 1);
      return;
    }
    if (fval > 0.5f) {
      if (c != nullptr && c->mode != climate::CLIMATE_MODE_OFF) {
        ESP_LOGW(TAG, "vt_test: zone %d contact NOT closed - turn off the virtual thermostat first", z + 1);
        return;
      }
      if (ovr != nullptr && ovr->state) {
        ESP_LOGW(TAG, "vt_test: zone %d contact NOT closed - ODIN relay override is active", z + 1);
        return;
      }
      relay->turn_on();
      vt_forced_[z] = true;
      vt_force_until_ms_[z] = millis() + VT_FORCE_MAX_MS;
      ESP_LOGW(TAG, "vt_test: zone %d contact closed, auto-release in %d s", z + 1, (int) (VT_FORCE_MAX_MS / 1000));
    } else {
      relay->turn_off();
      vt_forced_[z] = false;
      vt_force_until_ms_[z] = 0;
      ESP_LOGI(TAG, "vt_test: zone %d contact opened", z + 1);
    }
    return;
  }

  // Server control
  if (key == "server_control_enabled")             { doSwitch(sw_server_control_);          return; }
  if (key == "server_control_prohibit_dhw")        { doSwitch(sw_sc_prohibit_dhw_);         return; }
  if (key == "server_control_prohibit_z1_heating") { doSwitch(sw_sc_prohibit_z1_heating_);  return; }
  if (key == "server_control_prohibit_z1_cooling") { doSwitch(sw_sc_prohibit_z1_cooling_);  return; }
  if (key == "server_control_prohibit_z2_heating") { doSwitch(sw_sc_prohibit_z2_heating_);  return; }
  if (key == "server_control_prohibit_z2_cooling") { doSwitch(sw_sc_prohibit_z2_cooling_);  return; }

  auto doSelect = [&](select::Select *sel) {
    if (!sel) { ESP_LOGW(TAG, "Select not configured: key=%s", key.c_str()); return; }
    auto call = sel->make_call();
    if (is_string) {
      call.set_option(sval);
    } else {
      call.set_index((size_t)fval);
    }
    call.perform();
  };

  if (key == "heating_system_type")   { doSelect(sel_heating_system_type_); return; }
  if (key == "room_temp_source_z1")   { doSelect(sel_room_temp_source_z1_); return; }
  if (key == "room_temp_source_z2")   { doSelect(sel_room_temp_source_z2_); return; }
  if (key == "operating_mode_z1")     { doSelect(sel_operating_mode_z1_); return; }
  if (key == "operating_mode_z2")     { doSelect(sel_operating_mode_z2_); return; }
  if (key == "temp_sensor_source_z1") { doSelect(sel_temp_source_z1_); return; } 
  if (key == "temp_sensor_source_z2") { doSelect(sel_temp_source_z2_); return; } 
  if (key == "lockout_duration")      { doSelect(lockout_duration_); return; }
  if (key == "lockout_strategy")      { doSelect(lockout_strategy_); return; }
  if (key == "solver_kwh_meter_feedback_source") { doSelect(solver_kwh_meter_feedback_source_); return; }
  for (int i = 0; i < OW_ROLE_COUNT; i++) {
    if (key == OW_MAP_KEYS[i]) { doSelect(ow_sel_[i]); return; }
  }

  auto doNumber = [&](number::Number *n) {
    if (!n) { ESP_LOGW(TAG, "Number not configured: key=%s", key.c_str()); return; }
    auto call = n->make_call();
    call.set_value(fval);
    call.perform();
  };
  if (key == "auto_adaptive_setpoint_bias") { doNumber(num_aa_setpoint_bias_); return; }
  if (key == "maximum_heating_flow_temp")   { doNumber(num_max_flow_temp_);    return; }
  if (key == "minimum_heating_flow_temp")   { doNumber(num_min_flow_temp_);    return; }
  if (key == "maximum_heating_flow_temp_z2") { doNumber(num_max_flow_temp_z2_); return; }
  if (key == "minimum_heating_flow_temp_z2") { doNumber(num_min_flow_temp_z2_); return; }
  if (key == "cooling_smart_start_z1")       { doNumber(num_cooling_smart_start_z1_); return; }
  if (key == "minimum_cooling_flow_z1")      { doNumber(num_min_cooling_flow_z1_); return; }
  if (key == "minimum_cooling_flow_z2")      { doNumber(num_min_cooling_flow_z2_); return; }
  if (key == "temperature_feedback_z1")      { doNumber(num_temperature_feedback_z1_); return; }
  if (key == "temperature_feedback_z2")      { doNumber(num_temperature_feedback_z2_); return; }
  if (key == "solver_kwh_meter_feedback")        { doNumber(solver_kwh_meter_feedback_); return; }
  if (key == "minimum_compressor_on_time")   { doNumber(minimum_compressor_on_time_); return; }
  if (key == "feed_step_limit_delta")        { doNumber(num_feed_step_limit_delta_); return; }

  if (key == "thermostat_hysteresis_z1")    { doNumber(num_hysteresis_z1_);    return; }
  if (key == "thermostat_hysteresis_z2")    { doNumber(num_hysteresis_z2_);    return; }
  if (key == "legionella_dhw_setpoint") { doNumber(num_legionella_dhw_setpoint_); return; }
  if (key == "oil_return_low_freq")     { doNumber(num_oil_return_low_freq_);     return; }
  if (key == "oil_return_low_hours")    { doNumber(num_oil_return_low_hours_);    return; }
  if (key == "oil_return_duration_min") { doNumber(num_oil_return_duration_min_); return; }
  if (key == "oil_return_flow_delta_k") { doNumber(num_oil_return_flow_delta_k_); return; }
  if (key == "ow_offset_0") { doNumber(ow_offset_[0]); return; }
  if (key == "ow_offset_1") { doNumber(ow_offset_[1]); return; }
  if (key == "ow_offset_2") { doNumber(ow_offset_[2]); return; }
  if (key == "ow_offset_3") { doNumber(ow_offset_[3]); return; }



  if (key == "dhw_setpoint" && dhw_climate_ != nullptr) {
    auto call = dhw_climate_->make_call();
    call.set_target_temperature(fval);
    call.perform();
    ESP_LOGI(TAG, "DHW setpoint: %.1f", fval);
    return;
  }

  auto doClimate = [&](climate::Climate *c, const char *name) {
    if (!c) { ESP_LOGW(TAG, "%s climate not configured: key=%s", name, key.c_str()); return; }
    auto call = c->make_call();
    call.set_target_temperature(fval);
    call.perform();
    ESP_LOGI(TAG, "%s setpoint: %.1f", name, fval);
  };
  if (key == "virtual_climate_z1_setpoint") { doClimate(virtual_climate_z1_, "Z1"); return; }
  if (key == "virtual_climate_z2_setpoint") { doClimate(virtual_climate_z2_, "Z2"); return; }

  if (key == "heatpump_climate_z1_setpoint") { doClimate(heatpump_climate_z1_, "Room Z1"); return; }
  if (key == "heatpump_climate_z2_setpoint") { doClimate(heatpump_climate_z2_, "Room Z2"); return; }

  if (key == "flow_climate_z1_setpoint")     { doClimate(flow_climate_z1_, "Flow Z1"); return; }
  if (key == "flow_climate_z2_setpoint")     { doClimate(flow_climate_z2_, "Flow Z2"); return; }
  
  if (key == "virtual_climate_z1_mode" || key == "virtual_climate_z2_mode") {
    climate::Climate *c = (key == "virtual_climate_z1_mode") ? virtual_climate_z1_ : virtual_climate_z2_;
    if (!c) { ESP_LOGW(TAG, "Climate not configured: key=%s", key.c_str()); return; }
    if (!is_string) { ESP_LOGW(TAG, "Expected string value for key=%s", key.c_str()); return; }
    auto call = c->make_call();
    if (sval == "heat") call.set_mode(climate::CLIMATE_MODE_HEAT);
    else if (sval == "cool") call.set_mode(climate::CLIMATE_MODE_COOL);
    else if (sval == "auto") call.set_mode(climate::CLIMATE_MODE_AUTO);
    else call.set_mode(climate::CLIMATE_MODE_OFF);
    call.perform();
    ESP_LOGI(TAG, "%s set to %s", key.c_str(), sval.c_str());
    return;
  }

  if (key == "ui_use_room_z1" && ui_use_room_z1_) { ui_use_room_z1_->value() = (fval > 0.5); return; }
  if (key == "ui_use_room_z2" && ui_use_room_z2_) { ui_use_room_z2_->value() = (fval > 0.5); return; }


  auto doText = [&](text::Text *t) {
    if (!t) { ESP_LOGW(TAG, "Text not configured: key=%s", key.c_str()); return; }
    auto call = t->make_call();
    call.set_value(sval);
    call.perform();
    ESP_LOGI(TAG, "%s saved: %s", key.c_str(), sval.c_str());
  };
  if (key == "mqtt_broker_ip" && is_string)       { doText(txt_mqtt_broker_ip_); return; }
  if (key == "mqtt_broker_port" && is_string)     { doText(txt_mqtt_broker_port_); return; }
  if (key == "mqtt_user" && is_string)            { doText(txt_mqtt_user_); return; }
  if (key == "mqtt_password" && is_string)        { doText(txt_mqtt_password_); return; }
  if (key == "mqtt_topic_prefix" && is_string)    { doText(txt_mqtt_topic_prefix_); return; }

  if (is_string) {
     ESP_LOGW(TAG, "Unknown string key: %s", key.c_str());
  } else {
     ESP_LOGW(TAG, "Unknown key: %s (value=%.4f)", key.c_str(), fval);
  }
}

void EcodanDashboard::update_snapshot_() {
  if (snapshot_mutex_ == NULL || xSemaphoreTake(snapshot_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
    ESP_LOGW(TAG, "Failed to acquire snapshot_mutex_ in update_snapshot_ (Timeout)");
    return;
  }

  auto get_f = [](sensor::Sensor *s) { return (s && s->has_state()) ? s->state : NAN; };
  auto get_b = [](binary_sensor::BinarySensor *b) { return (b && b->has_state()) ? b->state : false; };
  auto get_sw = [](switch_::Switch *s) { return (s) ? s->state : false; };
  
  auto get_n = [](number::Number *n, DashboardSnapshot::NumData &d) {
    if (n) {
      d.val = n->has_state() ? n->state : NAN;
      d.min = n->traits.get_min_value();
      d.max = n->traits.get_max_value();
      d.step = n->traits.get_step();
    }
  };

  auto get_c = [](climate::Climate *c, DashboardSnapshot::ClimData &d) {
    if (c) {
      d.curr = c->current_temperature;
      d.tar = c->target_temperature;
      d.action = (int)c->action;
      d.mode = (int)c->mode;
    } else {
      d.curr = NAN; d.tar = NAN; d.action = -1; d.mode = -1;
    }
  };

  auto get_sel = [](select::Select *s) {
    if (s && s->active_index().has_value()) return (int)s->active_index().value();
    return -1;
  };

  // Populate Bools
  current_snapshot_.ui_use_room_z1 = (ui_use_room_z1_ != nullptr) ? ui_use_room_z1_->value() : false;
  current_snapshot_.ui_use_room_z2 = (ui_use_room_z2_ != nullptr) ? ui_use_room_z2_->value() : false;

  current_snapshot_.status_compressor = get_b(status_compressor_);
  current_snapshot_.status_booster = get_b(status_booster_);
  current_snapshot_.status_defrost = get_b(status_defrost_);
  current_snapshot_.status_water_pump = get_b(status_water_pump_);
  current_snapshot_.status_in1_request = get_b(status_in1_request_);
  current_snapshot_.status_in6_request = get_b(status_in6_request_);
  current_snapshot_.status_zone2_enabled = get_b(status_zone2_enabled_);
  current_snapshot_.status_short_cycle_lockout = get_b(status_short_cycle_lockout_);

  current_snapshot_.pred_sc_switch = get_sw(pred_sc_switch_);
  current_snapshot_.sw_auto_adaptive = get_sw(sw_auto_adaptive_);
  current_snapshot_.sw_defrost_mit = get_sw(sw_defrost_mit_);
  current_snapshot_.sw_smart_boost = get_sw(sw_smart_boost_);
  current_snapshot_.sw_force_dhw = get_sw(sw_force_dhw_);
  current_snapshot_.sw_ow_enable = get_sw(sw_ow_enable_);

  // Server control
  current_snapshot_.sw_server_control        = get_sw(sw_server_control_);
  current_snapshot_.sw_sc_prohibit_dhw       = get_sw(sw_sc_prohibit_dhw_);
  current_snapshot_.sw_sc_prohibit_z1_heating = get_sw(sw_sc_prohibit_z1_heating_);
  current_snapshot_.sw_sc_prohibit_z1_cooling = get_sw(sw_sc_prohibit_z1_cooling_);
  current_snapshot_.sw_sc_prohibit_z2_heating = get_sw(sw_sc_prohibit_z2_heating_);
  current_snapshot_.sw_sc_prohibit_z2_cooling = get_sw(sw_sc_prohibit_z2_cooling_);

  // Virtual thermostat wiring test (/vt-test): raw bus facts and driven relay
  if (ecodan_ != nullptr) {
    const auto &st = ecodan_->get_status();
    current_snapshot_.dip1 = st.DipSwitch1;
    current_snapshot_.dip2 = st.DipSwitch2;
    current_snapshot_.dip3 = st.DipSwitch3;
    current_snapshot_.master_z1 = st.MasterZone1;
    current_snapshot_.master_z2 = st.MasterZone2;
    current_snapshot_.prohibit_heat_z1 = st.ProhibitHeatingZ1;
    current_snapshot_.prohibit_heat_z2 = st.ProhibitHeatingZ2;
    // Oil return boost: monobloc (dip SW1-7 ON) manages oil internally — not applicable.
    current_snapshot_.monobloc = st.is_monobloc();
  }
  current_snapshot_.vt_relay_z1 = get_sw(sw_relay_z1_);
  current_snapshot_.vt_relay_z2 = get_sw(sw_relay_z2_);
  current_snapshot_.vt_ovr_z1 = get_sw(sw_odin_override_z1_);
  current_snapshot_.vt_ovr_z2 = get_sw(sw_odin_override_z2_);
  current_snapshot_.vt_force_z1 = vt_forced_[0];
  current_snapshot_.vt_force_z2 = vt_forced_[1];
  current_snapshot_.vt_left_z1 = vt_forced_[0] ? (int32_t) (vt_force_until_ms_[0] - millis()) / 1000.0f : 0.0f;
  current_snapshot_.vt_left_z2 = vt_forced_[1] ? (int32_t) (vt_force_until_ms_[1] - millis()) / 1000.0f : 0.0f;
  current_snapshot_.vt_input_z1 = (num_vt_input_z1_ != nullptr && num_vt_input_z1_->has_state()) ? num_vt_input_z1_->state : NAN;
  current_snapshot_.vt_input_z2 = (num_vt_input_z2_ != nullptr && num_vt_input_z2_->has_state()) ? num_vt_input_z2_->state : NAN;

  // Populate Floats
  current_snapshot_.hp_feed_temp = get_f(hp_feed_temp_);
  current_snapshot_.hp_return_temp = get_f(hp_return_temp_);
  if (ecodan_ != nullptr) {
    auto &st = ecodan_->get_status();
    current_snapshot_.z1_feed_temp = st.z1_feed_temperature();
    current_snapshot_.z1_return_temp = st.z1_return_temperature();
    current_snapshot_.z2_feed_temp = st.z2_feed_temperature();
    current_snapshot_.z2_return_temp = st.z2_return_temperature();
    current_snapshot_.mixing_tank_temp = st.has_mixing_tank() ? st.MixingTankTemperature : NAN;
    current_snapshot_.capacity_limit_requested = ecodan_->get_capacity_limit();
    current_snapshot_.capacity_limit_active = ecodan_->active_capacity_limit_known() ? ecodan_->get_active_capacity_limit() : 100;
    current_snapshot_.capacity_limit_override =
        current_snapshot_.capacity_limit_active != current_snapshot_.capacity_limit_requested;
  }
  current_snapshot_.outside_temp = get_f(outside_temp_);
  current_snapshot_.liquid_pipe_temp = get_f(liquid_pipe_temp_);
  current_snapshot_.condensing_temp = get_f(condensing_temp_);
  current_snapshot_.compressor_frequency = get_f(compressor_frequency_);
  current_snapshot_.flow_rate = get_f(flow_rate_);
  current_snapshot_.computed_output_power = get_f(computed_output_power_);
  current_snapshot_.daily_computed_output_power = get_f(daily_computed_output_power_);
  current_snapshot_.compressor_starts = get_f(compressor_starts_);
  current_snapshot_.runtime = get_f(runtime_);
  current_snapshot_.wifi_signal_db = get_f(wifi_signal_db_);

  current_snapshot_.dhw_temp = get_f(dhw_temp_);
  current_snapshot_.dhw_flow_temp_target = get_f(dhw_flow_temp_target_);
  current_snapshot_.dhw_flow_temp_drop = get_f(dhw_flow_temp_drop_);
  current_snapshot_.dhw_consumed = get_f(dhw_consumed_);
  current_snapshot_.dhw_delivered = get_f(dhw_delivered_);
  current_snapshot_.dhw_cop = get_f(dhw_cop_);
  current_snapshot_.sel_lockout_duration = get_sel(lockout_duration_);
  current_snapshot_.sel_lockout_strategy = get_sel(lockout_strategy_);
  current_snapshot_.sw_power_mode = get_sw(sw_power_mode_);
  current_snapshot_.sw_service_codes_enabled = get_sw(sw_service_codes_enabled_);
  current_snapshot_.sw_uart_debug_enabled = get_sw(sw_uart_debug_enabled_);
  current_snapshot_.sw_holiday_mode = get_sw(sw_holiday_mode_);
  current_snapshot_.sw_legionella_enable = get_sw(sw_legionella_dhw_automation_);
  current_snapshot_.sw_oil_return_enabled = get_sw(sw_oil_return_enabled_);
  current_snapshot_.oil_return_active = (bin_oil_return_active_ && bin_oil_return_active_->has_state())
                                          ? bin_oil_return_active_->state : false;
  current_snapshot_.oil_return_low_speed_hours = get_f(sensor_oil_return_low_speed_hours_);

  current_snapshot_.heating_consumed = get_f(heating_consumed_);
  current_snapshot_.heating_produced = get_f(heating_produced_);
  current_snapshot_.heating_cop = get_f(heating_cop_);
  current_snapshot_.cooling_consumed = get_f(cooling_consumed_);
  current_snapshot_.cooling_produced = get_f(cooling_produced_);
  current_snapshot_.cooling_cop = get_f(cooling_cop_);

  current_snapshot_.z1_flow_temp_target = get_f(z1_flow_temp_target_);
  current_snapshot_.z2_flow_temp_target = get_f(z2_flow_temp_target_);

  // Populate Numbers
  get_n(num_aa_setpoint_bias_, current_snapshot_.num_aa_setpoint_bias);
  get_n(num_max_flow_temp_, current_snapshot_.num_max_flow_temp);
  get_n(num_min_flow_temp_, current_snapshot_.num_min_flow_temp);
  get_n(num_max_flow_temp_z2_, current_snapshot_.num_max_flow_temp_z2);
  get_n(num_min_flow_temp_z2_, current_snapshot_.num_min_flow_temp_z2);
  get_n(num_hysteresis_z1_, current_snapshot_.num_hysteresis_z1);
  get_n(num_hysteresis_z2_, current_snapshot_.num_hysteresis_z2);
  get_n(minimum_compressor_on_time_, current_snapshot_.num_min_compressor_on_time);
  get_n(num_feed_step_limit_delta_, current_snapshot_.num_feed_step_limit_delta);

  // cooling settings
  get_n(num_cooling_smart_start_z1_, current_snapshot_.num_cooling_smart_start_z1);
  get_n(num_min_cooling_flow_z1_, current_snapshot_.num_min_cooling_flow_z1);
  get_n(num_min_cooling_flow_z2_, current_snapshot_.num_min_cooling_flow_z2);
  get_n(num_temperature_feedback_z1_, current_snapshot_.num_temperature_feedback_z1);
  get_n(num_temperature_feedback_z2_, current_snapshot_.num_temperature_feedback_z2);

  // kWh meter feedback (external energy meter reading)
  get_n(solver_kwh_meter_feedback_, current_snapshot_.num_solver_kwh_meter_feedback);

  get_n(num_legionella_dhw_setpoint_, current_snapshot_.num_legionella_dhw_setpoint);
  get_n(num_oil_return_low_freq_, current_snapshot_.num_oil_return_low_freq);
  get_n(num_oil_return_low_hours_, current_snapshot_.num_oil_return_low_hours);
  get_n(num_oil_return_duration_min_, current_snapshot_.num_oil_return_duration_min);
  get_n(num_oil_return_flow_delta_k_, current_snapshot_.num_oil_return_flow_delta_k);

  // -1.0 is the "no stored setpoint" sentinel — surface it as null
  if (legionella_saved_dhw_setpoint_ != nullptr && legionella_saved_dhw_setpoint_->value() >= 0.0f) {
    current_snapshot_.legionella_saved_dhw_setpoint = legionella_saved_dhw_setpoint_->value();
  } else {
    current_snapshot_.legionella_saved_dhw_setpoint = NAN;
  }

  if (txt_mqtt_broker_ip_ && txt_mqtt_broker_ip_->has_state()) {
    strncpy(current_snapshot_.txt_mqtt_broker_ip, txt_mqtt_broker_ip_->state.c_str(), sizeof(current_snapshot_.txt_mqtt_broker_ip) - 1);
    current_snapshot_.txt_mqtt_broker_ip[sizeof(current_snapshot_.txt_mqtt_broker_ip) - 1] = '\0';
  } else {
    current_snapshot_.txt_mqtt_broker_ip[0] = '\0';
  }
  if (txt_mqtt_broker_port_ && txt_mqtt_broker_port_->has_state()) {
    strncpy(current_snapshot_.txt_mqtt_broker_port, txt_mqtt_broker_port_->state.c_str(), sizeof(current_snapshot_.txt_mqtt_broker_port) - 1);
    current_snapshot_.txt_mqtt_broker_port[sizeof(current_snapshot_.txt_mqtt_broker_port) - 1] = '\0';
  } else {
    strncpy(current_snapshot_.txt_mqtt_broker_port, "1883", sizeof(current_snapshot_.txt_mqtt_broker_port) - 1);
  }
  if (txt_mqtt_user_ && txt_mqtt_user_->has_state()) {
    strncpy(current_snapshot_.txt_mqtt_user, txt_mqtt_user_->state.c_str(), sizeof(current_snapshot_.txt_mqtt_user) - 1);
    current_snapshot_.txt_mqtt_user[sizeof(current_snapshot_.txt_mqtt_user) - 1] = '\0';
  } else {
    current_snapshot_.txt_mqtt_user[0] = '\0';
  }
  if (txt_mqtt_password_ && txt_mqtt_password_->has_state()) {
    strncpy(current_snapshot_.txt_mqtt_password, txt_mqtt_password_->state.c_str(), sizeof(current_snapshot_.txt_mqtt_password) - 1);
    current_snapshot_.txt_mqtt_password[sizeof(current_snapshot_.txt_mqtt_password) - 1] = '\0';
  } else {
    current_snapshot_.txt_mqtt_password[0] = '\0';
  }
  if (txt_mqtt_topic_prefix_ && txt_mqtt_topic_prefix_->has_state()) {
    strncpy(current_snapshot_.txt_mqtt_topic_prefix, txt_mqtt_topic_prefix_->state.c_str(), sizeof(current_snapshot_.txt_mqtt_topic_prefix) - 1);
    current_snapshot_.txt_mqtt_topic_prefix[sizeof(current_snapshot_.txt_mqtt_topic_prefix) - 1] = '\0';
  } else {
    current_snapshot_.txt_mqtt_topic_prefix[0] = '\0';
  }


  // Use external kWh meter if selected, otherwise fallback to internal Ecodan sensor
  if (solver_kwh_meter_feedback_source_ != nullptr && solver_kwh_meter_feedback_source_->active_index().value_or(0) != 0) {
      current_snapshot_.daily_total_energy_consumption = (solver_kwh_meter_feedback_ != nullptr && solver_kwh_meter_feedback_->has_state()) ? solver_kwh_meter_feedback_->state : NAN;
  } else {
      current_snapshot_.daily_total_energy_consumption = get_f(daily_total_energy_consumption_);
  }

  // Populate Climates
  get_c(virtual_climate_z1_, current_snapshot_.virt_z1);
  get_c(virtual_climate_z2_, current_snapshot_.virt_z2);
  get_c(heatpump_climate_z1_, current_snapshot_.room_z1);
  get_c(heatpump_climate_z2_, current_snapshot_.room_z2);
  get_c(flow_climate_z1_, current_snapshot_.flow_z1);
  get_c(flow_climate_z2_, current_snapshot_.flow_z2);

  // Populate Selects & Modes
  current_snapshot_.operation_mode = get_f(operation_mode_);
  current_snapshot_.sel_heating_system_type = get_sel(sel_heating_system_type_);
  current_snapshot_.sel_room_temp_source_z1 = get_sel(sel_room_temp_source_z1_);
  current_snapshot_.sel_room_temp_source_z2 = get_sel(sel_room_temp_source_z2_);
  current_snapshot_.sel_operating_mode_z1 = get_sel(sel_operating_mode_z1_);
  current_snapshot_.sel_operating_mode_z2 = get_sel(sel_operating_mode_z2_);
  current_snapshot_.sel_temp_source_z1 = get_sel(sel_temp_source_z1_);
  current_snapshot_.sel_temp_source_z2 = get_sel(sel_temp_source_z2_);
  current_snapshot_.sel_solver_kwh_meter_feedback_source = get_sel(solver_kwh_meter_feedback_source_);

  for (int i = 0; i < OW_PROBE_COUNT; i++) current_snapshot_.ow_sensor[i] = get_f(ow_sensor_[i]);
  for (int i = 0; i < OW_PROBE_COUNT; i++) get_n(ow_offset_[i], current_snapshot_.ow_offset[i]);
  for (int i = 0; i < OW_ROLE_COUNT; i++) {
    current_snapshot_.ow_map[i]  = get_sel(ow_sel_[i]);
    current_snapshot_.ow_role[i] = get_f(ow_role_[i]);
  }

  // Safely copy string into fixed char array
  if (version_ && version_->has_state()) {
    strncpy(current_snapshot_.version, version_->state.c_str(), sizeof(current_snapshot_.version) - 1);
    current_snapshot_.version[sizeof(current_snapshot_.version) - 1] = '\0';
  } else {
    current_snapshot_.version[0] = '\0';
  }

  // Local IP via esp_netif
  {
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    // REMOVED: esp_netif_next_unsafe to prevent TLSF heap corruption during reconnects
    esp_netif_ip_info_t ip_info{};
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
      snprintf(current_snapshot_.local_ip, sizeof(current_snapshot_.local_ip),
               IPSTR, IP2STR(&ip_info.ip));
    } else {
      current_snapshot_.local_ip[0] = '\0';
    }
  }

  xSemaphoreGive(snapshot_mutex_);
}

void EcodanDashboard::handle_state_(AsyncWebServerRequest *request) {
  // Move ~800-byte structure to the heap to protect the task stack
  auto snap_ptr = std::unique_ptr<DashboardSnapshot>(new DashboardSnapshot());
  if (!snap_ptr) {
    httpd_req_t *req_err = *request;
    httpd_resp_set_status(req_err, "500 Internal Server Error");
    httpd_resp_send(req_err, "Out of Memory", HTTPD_RESP_USE_STRLEN);
    return;
  }
  DashboardSnapshot &snap = *snap_ptr;

  if (snapshot_mutex_ != NULL && xSemaphoreTake(snapshot_mutex_, pdMS_TO_TICKS(500)) == pdTRUE) {
    snap = current_snapshot_;
    xSemaphoreGive(snapshot_mutex_);
  } else {
    ESP_LOGW(TAG, "Failed to acquire snapshot_mutex_ in handle_state_ (Timeout)");
    httpd_req_t *req_err = *request;
    httpd_resp_set_status(req_err, "503 Service Unavailable");
    httpd_resp_set_type(req_err, "text/plain");
    httpd_resp_set_hdr(req_err, "Connection", "close");
    httpd_resp_send(req_err, "System busy, try again", HTTPD_RESP_USE_STRLEN);
    return;
  }

  httpd_req_t *req = *request;
  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  httpd_resp_set_hdr(req, "Connection", "close");

  constexpr size_t BUF_SIZE = 2048;
  std::vector<char> buf(BUF_SIZE);
  int off = 0;

  auto flush = [&]() -> bool {
    if (off <= 0) return true;
    bool ok = (httpd_resp_send_chunk(req, buf.data(), off) == ESP_OK);
    off = 0;
    return ok;
  };

  auto space_left = [&]() -> size_t {
    return (off < (int)BUF_SIZE) ? (BUF_SIZE - (size_t)off) : 0;
  };

  // Safe snprintf accumulation logic to prevent offset runaway
  auto safe_add_offset = [&](int written) {
      if (written > 0) {
          off += (written < (int)space_left()) ? written : (int)space_left();
      }
      if (off > (int)(BUF_SIZE * 3 / 4)) flush();
  };

  auto p_f = [&](const char* k, float v) {
    int w;
    if (!std::isnan(v)) w = snprintf(buf.data() + off, space_left(), "\"%s\":%.2f,", k, v);
    else                w = snprintf(buf.data() + off, space_left(), "\"%s\":null,", k);
    safe_add_offset(w);
  };
  auto p_b = [&](const char* k, bool v) {
    int w = snprintf(buf.data() + off, space_left(), "\"%s\":%s,", k, v ? "true" : "false");
    safe_add_offset(w);
  };
  auto p_n = [&](const char* k, float v) {
    int w;
    if (!std::isnan(v)) w = snprintf(buf.data() + off, space_left(), "\"%s\":%.4g,", k, v);
    else                w = snprintf(buf.data() + off, space_left(), "\"%s\":null,", k);
    safe_add_offset(w);
  };
  auto p_lim = [&](const char* k, const DashboardSnapshot::NumData& d) {
    int w;
    if (!std::isnan(d.min)) w = snprintf(buf.data() + off, space_left(),
                                "\"%s\":{\"min\":%.4g,\"max\":%.4g,\"step\":%.4g},", k, d.min, d.max, d.step);
    else                    w = snprintf(buf.data() + off, space_left(), "\"%s\":null,", k);
    safe_add_offset(w);
  };
  auto p_sel = [&](const char* k, int v) {
    int w;
    if (v >= 0) w = snprintf(buf.data() + off, space_left(), "\"%s\":\"%d\",", k, v);
    else        w = snprintf(buf.data() + off, space_left(), "\"%s\":null,", k);
    safe_add_offset(w);
  };
  auto p_act = [&](const char* k, int a) {
    const char* s = "idle";
    if      (a < 0)                                  s = "off";
    else if (a == climate::CLIMATE_ACTION_OFF)        s = "off";
    else if (a == climate::CLIMATE_ACTION_COOLING)    s = "cooling";
    else if (a == climate::CLIMATE_ACTION_HEATING)    s = "heating";
    else if (a == climate::CLIMATE_ACTION_DRYING)     s = "drying";
    int w = snprintf(buf.data() + off, space_left(), "\"%s\":\"%s\",", k, s);
    safe_add_offset(w);
  };
  auto p_mod = [&](const char* k, int m) {
    const char* s = "off";
    if      (m == climate::CLIMATE_MODE_HEAT) s = "heat";
    else if (m == climate::CLIMATE_MODE_COOL) s = "cool";
    else if (m == climate::CLIMATE_MODE_AUTO) s = "auto";
    int w = snprintf(buf.data() + off, space_left(), "\"%s\":\"%s\",", k, s);
    safe_add_offset(w);
  };

  int w_start = snprintf(buf.data() + off, space_left(),
    "{\"ui_use_room_z1\":%s,\"ui_use_room_z2\":%s,",
    snap.ui_use_room_z1 ? "true" : "false",
    snap.ui_use_room_z2 ? "true" : "false");
  safe_add_offset(w_start);

  p_f("hp_feed_temp",                  snap.hp_feed_temp);
  p_f("hp_return_temp",                snap.hp_return_temp);
  p_f("z1_feed_temp",                  snap.z1_feed_temp);
  p_f("z1_return_temp",                snap.z1_return_temp);
  p_f("z2_feed_temp",                  snap.z2_feed_temp);
  p_f("z2_return_temp",                snap.z2_return_temp);
  p_f("mixing_tank_temp",              snap.mixing_tank_temp);
  p_f("outside_temp",                  snap.outside_temp);
  p_f("liquid_pipe_temp",              snap.liquid_pipe_temp);
  p_f("condensing_temp",               snap.condensing_temp);
  p_f("compressor_frequency",          snap.compressor_frequency);
  p_f("flow_rate",                     snap.flow_rate);
  p_f("computed_output_power",         snap.computed_output_power);
  p_f("daily_computed_output_power",   snap.daily_computed_output_power);
  p_f("daily_total_energy_consumption",snap.daily_total_energy_consumption);
  p_f("compressor_starts",             snap.compressor_starts);
  p_f("runtime",                       snap.runtime);
  p_f("wifi_signal_db",                snap.wifi_signal_db);
  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  p_f("dhw_temp",              snap.dhw_temp);
  p_f("dhw_flow_temp_target",  snap.dhw_flow_temp_target);
  p_f("dhw_flow_temp_drop",    snap.dhw_flow_temp_drop);
  p_f("dhw_consumed",          snap.dhw_consumed);
  p_f("dhw_delivered",         snap.dhw_delivered);
  p_f("dhw_cop",               snap.dhw_cop);

  p_f("heating_consumed",  snap.heating_consumed);
  p_f("heating_produced",  snap.heating_produced);
  p_f("heating_cop",       snap.heating_cop);
  p_f("cooling_consumed",  snap.cooling_consumed);
  p_f("cooling_produced",  snap.cooling_produced);
  p_f("cooling_cop",       snap.cooling_cop);
  p_f("z1_flow_temp_target", snap.z1_flow_temp_target);
  p_f("z2_flow_temp_target", snap.z2_flow_temp_target);
  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  p_n("auto_adaptive_setpoint_bias",   snap.num_aa_setpoint_bias.val);
  p_lim("aa_bias_lim",                 snap.num_aa_setpoint_bias);
  p_n("maximum_heating_flow_temp",     snap.num_max_flow_temp.val);
  p_lim("max_flow_lim",                snap.num_max_flow_temp);
  p_n("minimum_heating_flow_temp",     snap.num_min_flow_temp.val);
  p_lim("min_flow_lim",                snap.num_min_flow_temp);
  p_n("maximum_heating_flow_temp_z2",  snap.num_max_flow_temp_z2.val);
  p_lim("max_flow_z2_lim",             snap.num_max_flow_temp_z2);
  p_n("minimum_heating_flow_temp_z2",  snap.num_min_flow_temp_z2.val);
  p_lim("min_flow_z2_lim",             snap.num_min_flow_temp_z2);
  p_n("thermostat_hysteresis_z1",      snap.num_hysteresis_z1.val);
  p_lim("hysteresis_z1_lim",           snap.num_hysteresis_z1);
  p_n("thermostat_hysteresis_z2",      snap.num_hysteresis_z2.val);
  p_lim("hysteresis_z2_lim",           snap.num_hysteresis_z2);
  p_n("min_compressor_on_time",        snap.num_min_compressor_on_time.val);
  p_lim("min_compressor_on_time_lim",  snap.num_min_compressor_on_time);
  p_n("feed_step_limit_delta",         snap.num_feed_step_limit_delta.val);
  p_lim("feed_step_limit_delta_lim",   snap.num_feed_step_limit_delta);
  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  p_n("z1_current_temp", snap.virt_z1.curr);  p_n("z1_setpoint", snap.virt_z1.tar);
  p_act("z1_action", snap.virt_z1.action);    p_mod("z1_mode", snap.virt_z1.mode);
  p_n("z2_current_temp", snap.virt_z2.curr);  p_n("z2_setpoint", snap.virt_z2.tar);
  p_act("z2_action", snap.virt_z2.action);    p_mod("z2_mode", snap.virt_z2.mode);
  p_n("room_z1_current", snap.room_z1.curr);  p_n("room_z1_setpoint", snap.room_z1.tar);
  p_act("room_z1_action", snap.room_z1.action);
  p_n("room_z2_current", snap.room_z2.curr);  p_n("room_z2_setpoint", snap.room_z2.tar);
  p_act("room_z2_action", snap.room_z2.action);
  p_n("flow_z1_current", snap.flow_z1.curr);  p_n("flow_z1_setpoint", snap.flow_z1.tar);
  p_n("flow_z2_current", snap.flow_z2.curr);  p_n("flow_z2_setpoint", snap.flow_z2.tar);
  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  p_b("status_compressor",           snap.status_compressor);
  p_b("status_booster",              snap.status_booster);
  p_b("status_defrost",              snap.status_defrost);
  p_b("status_water_pump",           snap.status_water_pump);
  p_b("status_in1_request",          snap.status_in1_request);
  p_b("status_in6_request",          snap.status_in6_request);
  p_b("zone2_enabled",               snap.status_zone2_enabled);
  p_b("status_short_cycle_lockout",  snap.status_short_cycle_lockout);
  p_b("pred_sc_en",                  snap.pred_sc_switch);
  p_b("auto_adaptive_control_enabled", snap.sw_auto_adaptive);
  p_b("defrost_risk_handling_enabled", snap.sw_defrost_mit);
  p_b("smart_boost_enabled",         snap.sw_smart_boost);
  p_b("force_dhw",                   snap.sw_force_dhw);
  p_b("ow_enable",                   snap.sw_ow_enable);
  p_b("power_mode", snap.sw_power_mode);
  p_b("service_codes_enabled", snap.sw_service_codes_enabled);
  p_b("uart_debug_enabled", snap.sw_uart_debug_enabled);
  p_b("holiday_mode",          snap.sw_holiday_mode);
  p_b("legionella_enabled", snap.sw_legionella_enable);

  p_n("cooling_smart_start_z1",  snap.num_cooling_smart_start_z1.val);
  p_lim("cool_smart_z1_lim",     snap.num_cooling_smart_start_z1);
  p_n("minimum_cooling_flow_z1", snap.num_min_cooling_flow_z1.val);
  p_lim("min_cool_flow_z1_lim",  snap.num_min_cooling_flow_z1);
  p_n("minimum_cooling_flow_z2", snap.num_min_cooling_flow_z2.val);
  p_lim("min_cool_flow_z2_lim",  snap.num_min_cooling_flow_z2);
  p_n("temperature_feedback_z1", snap.num_temperature_feedback_z1.val);
  p_lim("temp_feedback_z1_lim",  snap.num_temperature_feedback_z1);
  p_n("temperature_feedback_z2", snap.num_temperature_feedback_z2.val);
  p_lim("temp_feedback_z2_lim",  snap.num_temperature_feedback_z2);
  p_n("solver_kwh_meter_feedback", snap.num_solver_kwh_meter_feedback.val);
  p_lim("solver_kwh_meter_feedback_lim", snap.num_solver_kwh_meter_feedback);

  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  p_sel("lockout_duration", snap.sel_lockout_duration);
  p_sel("lockout_strategy", snap.sel_lockout_strategy);
  p_sel("solver_kwh_meter_feedback_source", snap.sel_solver_kwh_meter_feedback_source);

  p_b("server_control_enabled",          snap.sw_server_control);
  p_b("server_control_prohibit_dhw",     snap.sw_sc_prohibit_dhw);
  p_b("server_control_prohibit_z1_heating", snap.sw_sc_prohibit_z1_heating);
  p_b("server_control_prohibit_z1_cooling", snap.sw_sc_prohibit_z1_cooling);
  p_b("server_control_prohibit_z2_heating", snap.sw_sc_prohibit_z2_heating);
  p_b("server_control_prohibit_z2_cooling", snap.sw_sc_prohibit_z2_cooling);

  p_n("legionella_dhw_setpoint",  snap.num_legionella_dhw_setpoint.val);
  p_lim("legionella_dhw_setpoint_lim", snap.num_legionella_dhw_setpoint);
  p_f("legionella_saved_dhw_setpoint", snap.legionella_saved_dhw_setpoint);

  p_b("oil_return_enabled", snap.sw_oil_return_enabled);
  p_b("oil_return_active",  snap.oil_return_active);
  p_b("monobloc",           snap.monobloc);
  p_n("oil_return_low_freq",     snap.num_oil_return_low_freq.val);
  p_lim("oil_return_low_freq_lim",     snap.num_oil_return_low_freq);
  p_n("oil_return_low_hours",    snap.num_oil_return_low_hours.val);
  p_lim("oil_return_low_hours_lim",    snap.num_oil_return_low_hours);
  p_n("oil_return_duration_min", snap.num_oil_return_duration_min.val);
  p_lim("oil_return_duration_min_lim", snap.num_oil_return_duration_min);
  p_n("oil_return_flow_delta_k", snap.num_oil_return_flow_delta_k.val);
  p_lim("oil_return_flow_delta_k_lim", snap.num_oil_return_flow_delta_k);
  p_f("oil_return_low_speed_hours", snap.oil_return_low_speed_hours);
  p_n("capacity_limit_requested", snap.capacity_limit_requested);
  p_n("capacity_limit_active",    snap.capacity_limit_active);
  p_b("capacity_limit_override",  snap.capacity_limit_override);

  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  // Safe string appending (prevents manual array out-of-bounds writes)
  auto append_safe_char = [&](char c) {
      if (off >= (int)BUF_SIZE - 1) flush();
      buf[off++] = c;
  };

  // Append "key":"escaped-value", for Odin config card text fields
  auto p_txt = [&](const char* k, const char* v, int maxlen) {
    int w = snprintf(buf.data() + off, space_left(), "\"%s\":\"", k);
    safe_add_offset(w);
    for (int i = 0; i < maxlen && v[i] != '\0'; ++i) {
      char c = v[i];
      if      (c == '"')  { append_safe_char('\\'); append_safe_char('"'); }
      else if (c == '\\') { append_safe_char('\\'); append_safe_char('\\'); }
      else                { append_safe_char(c); }
    }
    int w2 = snprintf(buf.data() + off, space_left(), "\",");
    safe_add_offset(w2);
  };

  int w1 = snprintf(buf.data() + off, space_left(), "\"latest_version\":\"");
  safe_add_offset(w1);
  for (size_t i = 0; i < sizeof(snap.version) - 1 && snap.version[i] != '\0'; ++i) {
    char c = snap.version[i];
    if      (c == '"')  { append_safe_char('\\'); append_safe_char('"'); }
    else if (c == '\\') { append_safe_char('\\'); append_safe_char('\\'); }
    else                { append_safe_char(c); }
  }
  
  int w3 = snprintf(buf.data() + off, space_left(), "\",");
  safe_add_offset(w3);

  if (!std::isnan(snap.operation_mode)) {
    int w4 = snprintf(buf.data() + off, space_left(), "\"operation_mode\":%d,", (int)snap.operation_mode);
    safe_add_offset(w4);
  } else {
    int w5 = snprintf(buf.data() + off, space_left(), "\"operation_mode\":null,");
    safe_add_offset(w5);
  }

  p_sel("heating_system_type",   snap.sel_heating_system_type);
  p_sel("room_temp_source_z1",   snap.sel_room_temp_source_z1);
  p_sel("room_temp_source_z2",   snap.sel_room_temp_source_z2);
  p_sel("operating_mode_z1",     snap.sel_operating_mode_z1);
  p_sel("operating_mode_z2",     snap.sel_operating_mode_z2);
  p_sel("temp_sensor_source_z1", snap.sel_temp_source_z1);
  p_sel("temp_sensor_source_z2", snap.sel_temp_source_z2);

  p_txt("mqtt_broker_ip",      snap.txt_mqtt_broker_ip,      31);
  p_txt("mqtt_broker_port",    snap.txt_mqtt_broker_port,     7);
  p_txt("mqtt_user",           snap.txt_mqtt_user,           31);
  p_txt("mqtt_password",       snap.txt_mqtt_password,       31);
  p_txt("mqtt_topic_prefix",   snap.txt_mqtt_topic_prefix,   31);

  for (int i = 0; i < OW_PROBE_COUNT; i++) {
    p_f(OW_SENSOR_KEYS[i], snap.ow_sensor[i]);
    p_n(OW_OFFSET_KEYS[i], snap.ow_offset[i].val);
    p_lim(OW_OFFSET_LIM_KEYS[i], snap.ow_offset[i]);
  }
  for (int i = 0; i < OW_ROLE_COUNT; i++) {
    p_sel(OW_MAP_KEYS[i], snap.ow_map[i]);
    p_f(OW_ROLE_KEYS[i], snap.ow_role[i]);
  }

  if (!flush()) { httpd_resp_send_chunk(req, nullptr, 0); return; }

  // Virtual thermostat wiring test (/vt-test)
  auto p_i = [&](const char* k, int v) {
    int w = snprintf(buf.data() + off, space_left(), "\"%s\":%d,", k, v);
    safe_add_offset(w);
  };
  p_i("vt_z2_built", (sw_relay_z2_ != nullptr) ? 1 : 0);
  p_i("dip1", snap.dip1);      p_i("dip2", snap.dip2);       p_i("dip3", snap.dip3);
  p_i("master_z1", snap.master_z1); p_i("master_z2", snap.master_z2);
  p_b("vt_relay_z1", snap.vt_relay_z1);   p_b("vt_relay_z2", snap.vt_relay_z2);
  p_b("vt_ovr_z1", snap.vt_ovr_z1);       p_b("vt_ovr_z2", snap.vt_ovr_z2);
  p_b("vt_force_z1", snap.vt_force_z1);   p_b("vt_force_z2", snap.vt_force_z2);
  p_b("prohibit_heat_z1", snap.prohibit_heat_z1); p_b("prohibit_heat_z2", snap.prohibit_heat_z2);
  p_n("vt_input_z1", snap.vt_input_z1);   p_n("vt_input_z2", snap.vt_input_z2);
  p_n("vt_left_z1", snap.vt_left_z1);     p_n("vt_left_z2", snap.vt_left_z2);

  // Storage diagnosis, so a report says what is wrong instead of "not mounted".
  {
    int wl = snprintf(buf.data() + off, space_left(),
                      "\"fw_built\":\"%s\",\"lfs_mounted\":%s,\"lfs_reason\":\"%s\",\"flash\":\"%lu MB\",\"flash_chip\":\"%lu MB\",",
                      __DATE__ " " __TIME__, this->lfs_mounted_ ? "true" : "false", this->lfs_reason_,
                      (unsigned long)(this->lfs_flash_size_ >> 20), (unsigned long)(this->lfs_flash_chip_ >> 20));
    safe_add_offset(wl);
    int wp = snprintf(buf.data() + off, space_left(),
                      "\"lfs_row\":\"0x%lx + %lu KB\",\"lfs_used\":\"%s0x%lx + %lu KB\",",
                      (unsigned long)this->lfs_row_addr_, (unsigned long)(this->lfs_row_size_ / 1024),
                      this->lfs_reserved_ ? "reserved " : "",
                      (unsigned long)this->lfs_used_addr_, (unsigned long)(this->lfs_used_size_ / 1024));
    safe_add_offset(wp);
  }

  int w6 = snprintf(buf.data() + off, space_left(), "\"local_ip\":\"%s\",\"_uptime_ms\":%lu}", snap.local_ip, (unsigned long)millis());
  safe_add_offset(w6);
  
  flush();
  httpd_resp_send_chunk(req, nullptr, 0);
}

// History handling
int16_t EcodanDashboard::pack_temp_(float val) {
  if (std::isnan(val)) return -32768; 
  return static_cast<int16_t>(val * 10.0f);
}

bool EcodanDashboard::bin_state_(binary_sensor::BinarySensor *b) {
  return (b != nullptr && b->has_state() && b->state);
}

void EcodanDashboard::record_history_() {
  MinuteRecord rec;
  
  auto ts = this->timestamp();
  if (ts == -1) {
    // no valid time yet
    ESP_LOGI(TAG, "record_history_: no valid timestamp");
    return;
  }

  rec.timestamp = ts;

  auto get_sensor = [](sensor::Sensor *s) { return (s && s->has_state()) ? s->state : NAN; };
  auto get_curr = [](climate::Climate *c) { return (c) ? c->current_temperature : NAN; };
  auto get_targ = [](climate::Climate *c) { return (c) ? c->target_temperature : NAN; };

  rec.hp_feed   = pack_temp_(get_sensor(hp_feed_temp_));
  rec.hp_return = pack_temp_(get_sensor(hp_return_temp_));
  rec.z1_sp     = pack_temp_(get_targ(virtual_climate_z1_));
  rec.z2_sp     = pack_temp_(get_targ(virtual_climate_z2_));
  rec.z1_curr   = pack_temp_(get_curr(virtual_climate_z1_));
  rec.z2_curr   = pack_temp_(get_curr(virtual_climate_z2_));
  rec.z1_flow   = pack_temp_(get_sensor(z1_flow_temp_target_));
  rec.z2_flow   = pack_temp_(get_sensor(z2_flow_temp_target_));
  rec.freq      = pack_temp_(get_sensor(compressor_frequency_));
  rec.outside     = pack_temp_(get_sensor(outside_temp_));
  rec.liquid_pipe = pack_temp_(get_sensor(liquid_pipe_temp_));
  rec.condensing  = pack_temp_(get_sensor(condensing_temp_));
  rec.dhw         = pack_temp_(get_sensor(dhw_temp_));
  memset(rec.reserved, 0, sizeof(rec.reserved));
  // The zones' own emitter water, same accessors the optimizer guards on.
  if (ecodan_ != nullptr) {
    auto &st = ecodan_->get_status();
    rec.z1_feed   = pack_temp_(st.z1_feed_temperature());
    rec.z1_return = pack_temp_(st.z1_return_temperature());
    rec.z2_feed   = pack_temp_(st.z2_feed_temperature());
    rec.z2_return = pack_temp_(st.z2_return_temperature());
    rec.mix_tank  = pack_temp_(st.has_mixing_tank() ? st.MixingTankTemperature : NAN);
  }
  
  bool is_running = bin_state_(status_compressor_) || (get_sensor(compressor_frequency_) > 0.0f);
  bool is_thermal_active = false;
  if (operation_mode_ && operation_mode_->has_state() && !std::isnan(operation_mode_->state)) {
      int mode_val = (int)operation_mode_->state;
      is_thermal_active = (mode_val == 2 || mode_val == 1 || mode_val == 6); 
  }

  float current_cons = NAN;
  if (solver_kwh_meter_feedback_source_ != nullptr && solver_kwh_meter_feedback_source_->active_index().value_or(0) != 0) {
      current_cons = solver_kwh_meter_feedback_ ? solver_kwh_meter_feedback_->state : NAN;
  } else {
      current_cons = get_sensor(daily_total_energy_consumption_);
  }
  rec.cons = pack_temp_(current_cons);

  if (is_running && is_thermal_active) {
      rec.prod = pack_temp_(get_sensor(daily_computed_output_power_));
  } else {
      // Carry forward last known production value (stored in RAM, no disk read needed)
      rec.prod = (last_hist_prod_ != -32768) ? last_hist_prod_
                                             : pack_temp_(get_sensor(daily_computed_output_power_));
  }

  rec.flags = 0;
  if (bin_state_(status_compressor_))  rec.flags |= (1 << 0);
  if (bin_state_(status_booster_))     rec.flags |= (1 << 1);
  if (bin_state_(status_defrost_))     rec.flags |= (1 << 2);
  if (bin_state_(status_water_pump_))  rec.flags |= (1 << 3);
  if (bin_state_(status_in1_request_)) rec.flags |= (1 << 4);
  if (bin_state_(status_in6_request_)) rec.flags |= (1 << 5);

  uint8_t mode_enc = 0;
  if (operation_mode_ && operation_mode_->has_state() && !std::isnan(operation_mode_->state)) {
    int val = (int)operation_mode_->state;
    if (val != 255) mode_enc = val & 0x0F;
  }
  rec.flags |= ((mode_enc & 0x0F) << 6);

  // Append to RAM write buffer; flush to LFS when full
  bool do_flush = false;
  size_t flush_write_pos = 0;

  if (history_mutex_ != NULL && xSemaphoreTake(history_mutex_, pdMS_TO_TICKS(10)) == pdTRUE) {
      last_hist_prod_ = rec.prod;  // update carry-forward
      lfs_write_buf_[lfs_write_buf_count_++] = rec;
      history_head_  = (history_head_ + 1) % history_max_;
      if (history_count_ < history_max_) history_count_++;

      if (lfs_write_buf_count_ >= LFS_FLUSH_COUNT) {
          // Snapshot for lfs_task_; compute where in the file to write
          flush_write_pos = (history_head_ + history_max_ - LFS_FLUSH_COUNT) % history_max_;
          memcpy(lfs_flush_snap_, lfs_write_buf_, LFS_FLUSH_COUNT * sizeof(MinuteRecord));
          lfs_flush_snap_count_ = LFS_FLUSH_COUNT;
          lfs_flush_gen_++;  // the flush task only clears the snapshot it wrote
          lfs_flush_write_pos_  = flush_write_pos;
          lfs_write_buf_count_  = 0;
          do_flush = true;
      }
      xSemaphoreGive(history_mutex_);
  } else {
      ESP_LOGW(TAG, "record_history_: failed to acquire history_mutex_, record dropped");
  }

  if (do_flush && lfs_trigger_ != nullptr) {
      //ESP_LOGI(TAG, "record_history_: trigger flush lfs_trigger_");
      xSemaphoreGive(lfs_trigger_);
  }

  capture_daily_perf_(ts);
}

void EcodanDashboard::handle_history_request_(AsyncWebServerRequest *request) {
  httpd_req_t *req = *request;
  

  // ── 1. Parse optional ?from=<unix>&to=<unix> query params ──
  uint32_t from_ts = 0, to_ts = 0;
  char query[64] = {0};
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
      char val[16] = {0};
      if (httpd_query_key_value(query, "from", val, sizeof(val)) == ESP_OK) from_ts = (uint32_t)atol(val);
      memset(val, 0, sizeof(val));
      if (httpd_query_key_value(query, "to", val, sizeof(val)) == ESP_OK) to_ts = (uint32_t)atol(val);
  }
  
  // Default: last 24 hours based on Ecodan's clock
  if (from_ts == 0) {
      auto current_ts = this->timestamp();
      if (current_ts != -1) {
          from_ts = (uint32_t)(current_ts - 86400);
          to_ts   = (uint32_t)(current_ts + 60);
      } else {
          ESP_LOGI(TAG, "handle_history_request_: no valid timestamp");
      }
  }

  // Set standard headers
  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  httpd_resp_set_hdr(req, "Connection", "close");

  // The minute archive is the only history this endpoint still has: the
  // hourly ring retired with the Asgard box (see setup_lfs).
  send_minute_history_(req, from_ts, to_ts);
}

void EcodanDashboard::send_minute_history_(httpd_req_t *req, uint32_t from_ts, uint32_t to_ts) {
    if (this->lfs_resizing_) {   // the file the geometry points into is being rewritten
        httpd_resp_send_chunk(req, "[]", 2);
        httpd_resp_send_chunk(req, nullptr, 0);
        return;
    }

    size_t current_count, current_head;
    if (history_mutex_ == NULL || xSemaphoreTake(history_mutex_, pdMS_TO_TICKS(200)) != pdTRUE) {
        httpd_resp_send_chunk(req, "[]", 2);
        httpd_resp_send_chunk(req, nullptr, 0);
        return;
    }
    current_count  = history_count_;
    current_head   = history_head_;
    http_wb_count_ = lfs_write_buf_count_;
    if (http_wb_count_ > 0) memcpy(http_wb_snap_, lfs_write_buf_, http_wb_count_ * sizeof(MinuteRecord));
    xSemaphoreGive(history_mutex_);

    if (current_count == 0 && http_wb_count_ == 0) {
        httpd_resp_send_chunk(req, "[]", 2);
        httpd_resp_send_chunk(req, nullptr, 0);
        return;
    }

    FILE *f = fopen(LFS_MINUTES_PATH, "rb");
    if (!f && current_count > 0) {
        httpd_resp_send_chunk(req, "[]", 2);
        httpd_resp_send_chunk(req, nullptr, 0);
        return;
    }

    auto rec_offset = [](size_t idx) -> long { return (long)(LFS_DATA_OFFSET + idx * sizeof(MinuteRecord)); };
    const size_t oldest_idx = (current_count == history_max_) ? current_head : (current_head + history_max_ - current_count) % history_max_;

    size_t lo = 0, hi = current_count;
    if (f && current_count > 0) {
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            size_t file_idx = (oldest_idx + mid) % history_max_;
            uint32_t ts = 0;
            fseek(f, rec_offset(file_idx), SEEK_SET);
            fread(&ts, sizeof(uint32_t), 1, f);
            if (ts < from_ts) lo = mid + 1; else hi = mid;
        }
    }
    size_t first_idx = lo;

    size_t lo2 = first_idx, hi2 = current_count;
    if (f && current_count > first_idx) {
        while (lo2 < hi2) {
            size_t mid = (lo2 + hi2) / 2;
            size_t file_idx = (oldest_idx + mid) % history_max_;
            uint32_t ts = 0;
            fseek(f, rec_offset(file_idx), SEEK_SET);
            fread(&ts, sizeof(uint32_t), 1, f);
            if (ts <= to_ts) lo2 = mid + 1; else hi2 = mid;
        }
    }
    size_t last_idx = lo2;

    size_t wb_in_range = 0;
    for (size_t i = 0; i < http_wb_count_; i++) {
        if (http_wb_snap_[i].timestamp >= from_ts && http_wb_snap_[i].timestamp <= to_ts) wb_in_range++;
    }
    size_t total_in_range = (last_idx - first_idx) + wb_in_range;
    size_t step = (total_in_range > 1440) ? (total_in_range / 1440) : 1;

    if (httpd_resp_send_chunk(req, "[", 1) != ESP_OK) { if (f) fclose(f); return; }

    constexpr size_t OUT_BUF_SIZE = 2048;
    auto out_buf = std::unique_ptr<char[]>(new char[OUT_BUF_SIZE]);
    int out_len = 0;

    auto flush_out = [&]() -> bool {
        if (out_len <= 0) return true;
        bool ok = (httpd_resp_send_chunk(req, out_buf.get(), out_len) == ESP_OK);
        out_len = 0;
        return ok;
    };

    bool first = true;
    auto send_record = [&](const MinuteRecord &rec) -> bool {
        if (out_len + 220 >= OUT_BUF_SIZE) {
            if (!flush_out()) return false;
        }

        if (!first) out_buf.get()[out_len++] = ',';
        first = false;

        int len = snprintf(out_buf.get() + out_len, OUT_BUF_SIZE - out_len,
            "[%lu,%d,%d,%d,%d,%d,%d,%d,%d,%d,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d]",
            rec.timestamp, rec.hp_feed, rec.hp_return,
            rec.z1_sp, rec.z2_sp, rec.z1_curr, rec.z2_curr,
            rec.z1_flow, rec.z2_flow, rec.freq, rec.flags,
            rec.cons, rec.prod, rec.outside, rec.liquid_pipe, rec.condensing, rec.dhw,
            rec.z1_feed, rec.z1_return, rec.z2_feed, rec.z2_return, rec.mix_tank);
        
        out_len += len;
        return true;
    };

    if (f && first_idx < last_idx) {
        constexpr size_t M_BATCH = 16;
        auto mbatch_mem = std::unique_ptr<MinuteRecord[]>(new MinuteRecord[M_BATCH]);
        MinuteRecord* mbatch = mbatch_mem.get();
        const size_t count    = last_idx - first_idx;
        const size_t seg1_pos = (oldest_idx + first_idx) % history_max_;
        const size_t seg1_len = std::min(count, history_max_ - seg1_pos);
        const size_t seg2_len = count - seg1_len;

        auto read_m_segment = [&](size_t file_pos, size_t n, size_t logical_base) -> bool {
            if (fseek(f, (long)(LFS_DATA_OFFSET + file_pos * sizeof(MinuteRecord)), SEEK_SET) != 0)
                return false;
            size_t done = 0;
            while (done < n) {
                size_t chunk = std::min(n - done, M_BATCH);
                size_t got   = fread(mbatch, sizeof(MinuteRecord), chunk, f);
                for (size_t j = 0; j < got; j++) {
                    if ((logical_base + done + j) % step != 0) continue;
                    if (mbatch[j].timestamp < from_ts || mbatch[j].timestamp > to_ts) continue;
                    if (!send_record(mbatch[j])) return false;
                }
                done += got;
                if (got < chunk) break;
                vTaskDelay(pdMS_TO_TICKS(2));
            }
            return true;
        };

        if (!read_m_segment(seg1_pos, seg1_len, 0)) { fclose(f); return; }
        if (seg2_len > 0 && !read_m_segment(0, seg2_len, seg1_len)) { fclose(f); return; }
    }
    if (f) fclose(f);

    for (size_t i = 0; i < http_wb_count_; i++) {
        if (http_wb_snap_[i].timestamp >= from_ts && http_wb_snap_[i].timestamp <= to_ts)
            if (!send_record(http_wb_snap_[i])) return;
    }

    flush_out();
    httpd_resp_send_chunk(req, "]", 1);
    httpd_resp_send_chunk(req, nullptr, 0);
}

// ── Minute archive: dump and restore ────────────────────────────────────────
// GET exports every record oldest first; POST takes that same file back.

// JSON error with a status the dashboard's fetch() can branch on.
static void send_error_json_(httpd_req_t *req, const char *status, const char *why) {
  char body[128];
  snprintf(body, sizeof(body), "{\"error\":\"%s\"}", why);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_send(req, body, strlen(body));
}

void EcodanDashboard::handle_export_minutes_(AsyncWebServerRequest *request) {
  httpd_req_t *req = *request;

  if (!this->lfs_mounted_) {
    send_error_json_(req, "503 Service Unavailable", this->lfs_reason_);
    return;
  }
  if (this->lfs_resizing_) {
    send_error_json_(req, "503 Service Unavailable", "the minute ring is being resized");
    return;
  }

  size_t head = 0, count = 0, max = 0;
  size_t flushing = 0, buffered = 0;
  if (history_mutex_ == NULL || xSemaphoreTake(history_mutex_, pdMS_TO_TICKS(200)) != pdTRUE) {
    send_error_json_(req, "503 Service Unavailable", "busy");
    return;
  }
  head = history_head_; count = history_count_; max = history_max_;
  flushing = lfs_flush_snap_count_;
  if (flushing > 0) memcpy(http_fs_snap_, lfs_flush_snap_, flushing * sizeof(MinuteRecord));
  buffered = lfs_write_buf_count_;
  if (buffered > 0) memcpy(http_wb_snap_, lfs_write_buf_, buffered * sizeof(MinuteRecord));
  xSemaphoreGive(history_mutex_);

  // history_count_ are records still in RAM whose file slots are stale: read the file, then RAM.
  const size_t on_file = (count >= flushing + buffered) ? count - flushing - buffered : 0;
  const size_t total   = on_file + flushing + buffered;
  if (total == 0) {
    send_error_json_(req, "404 Not Found", "no archive");
    return;
  }
  if (max == 0) {
    send_error_json_(req, "503 Service Unavailable", "minute ring is not initialised");
    return;
  }

  constexpr size_t BATCH = 16;  // 16 * 64 B = 1 KB, as the history endpoint
  // Heap, not stack: the httpd task stack is too small for a 1 KB array.
  auto batch_mem = std::unique_ptr<MinuteRecord[]>(new (std::nothrow) MinuteRecord[BATCH]);
  if (batch_mem == nullptr) {
    send_error_json_(req, "500 Internal Server Error", "out of memory");
    return;
  }
  MinuteRecord *batch = batch_mem.get();
  FILE *f = fopen(LFS_MINUTES_PATH, "rb");
  if (f == nullptr && on_file > 0) {
    send_error_json_(req, "500 Internal Server Error", "archive unreadable");
    return;
  }

  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  // The array must outlive this call: the value is only read at the first send.
  char disp[80];
  time_t now = this->timestamp();
  if (now == (time_t) -1) now = time(nullptr);
  struct tm dt{};
  localtime_r(&now, &dt);
  strftime(disp, sizeof(disp), "attachment; filename=\"asgard_minutes_%Y%m%d-%H%M%S.bin\"", &dt);
  httpd_resp_set_hdr(req, "Content-Disposition", disp);
  httpd_resp_set_hdr(req, "Connection", "close");

  // head == count is the chronological layout; a restorer with less room keeps the newest.
  CircularFileHeader hdr{};
  hdr.magic       = HISTORY_MAGIC;
  hdr.version     = HISTORY_VERSION;
  hdr.record_size = sizeof(MinuteRecord);
  hdr.max_records = (uint32_t) max;
  hdr.head        = (uint32_t) total;
  hdr.count       = (uint32_t) total;
  lfs_helper::tag_minute_dump(hdr);

  auto send_records = [&](const MinuteRecord *recs, size_t n) -> bool {
    while (n > 0) {
      const size_t chunk = std::min(n, BATCH);
      if (httpd_resp_send_chunk(req, (const char *) recs, chunk * sizeof(MinuteRecord)) != ESP_OK)
        return false;
      recs += chunk;
      n    -= chunk;
      vTaskDelay(pdMS_TO_TICKS(2));  // a 30-day dump must not hold the socket
    }
    return true;
  };

  size_t sent = 0;
  bool broken = httpd_resp_send_chunk(req, (const char *) &hdr, sizeof(hdr)) != ESP_OK;
  if (!broken && on_file > 0) {
    const size_t oldest = (count == max) ? head : (head + max - count) % max;
    size_t pos = oldest, left = on_file;
    while (left > 0) {
      const size_t chunk = std::min(std::min(left, BATCH), max - pos);  // wrap at the end
      if (fseek(f, (long) (LFS_DATA_OFFSET + pos * sizeof(MinuteRecord)), SEEK_SET) != 0 ||
          fread(batch, sizeof(MinuteRecord), chunk, f) != chunk ||
          !send_records(batch, chunk)) {
        broken = true;
        break;
      }
      pos = (pos + chunk) % max;
      left -= chunk;
      sent += chunk;
    }
  }
  if (!broken && flushing > 0) broken = !send_records(http_fs_snap_, flushing);
  if (!broken && buffered > 0) broken = !send_records(http_wb_snap_, buffered);
  if (f != nullptr) fclose(f);
  httpd_resp_send_chunk(req, nullptr, 0);  // terminates the body

  if (broken) {
    // The client went away; the restore refuses a truncated file.
    ESP_LOGW(TAG, "export minutes: stream interrupted after %zu of %zu records", sent, total);
    return;
  }
  ESP_LOGI(TAG, "export minutes: %zu records sent", total);
}

// Upper bound on lfs_task_ moving a staged archive (up to 2.7 MB) into the ring.
static constexpr uint32_t MINUTE_IMPORT_TIMEOUT_MS = 180000;

// POST /dashboard/import/minutes: closes the transfer, waits for the swap, reports the ring.
void EcodanDashboard::handle_import_minutes_(AsyncWebServerRequest *request) {
  httpd_req_t *req = *request;
  MinuteImport &imp = this->minute_import_;

  if (request->method() != HTTP_POST) {
    send_error_json_(req, "405 Method Not Allowed", "use POST");
    return;
  }

  if (!imp.active && !imp.failed) {
    // Either no body at all, or a body that ended inside the container header.
    send_error_json_(req, "400 Bad Request",
                     imp.hdr_have > 0 ? "the file is shorter than its header" : "no upload received");
    return;
  }

  if (imp.active) {
    const bool flushed = flush_minute_batch_();  // the tail, under a full batch
    if (imp.staging != nullptr) {
      fclose(imp.staging);
      imp.staging = nullptr;
    }
    if (!flushed) {
      abort_minute_import_();
      send_error_json_(req, "400 Bad Request", imp.fail_msg ? imp.fail_msg : "upload failed");
      return;
    }
  }

  if (imp.failed) {
    const char *why = imp.fail_msg ? imp.fail_msg : "upload failed";
    ESP_LOGW(TAG, "import minutes: %s", why);
    abort_minute_import_();
    send_error_json_(req, "400 Bad Request", why);
    return;
  }

  if (imp.staged != imp.keep) {
    ESP_LOGW(TAG, "import minutes: upload ended after %zu of %zu records", imp.staged, imp.keep);
    abort_minute_import_();
    send_error_json_(req, "400 Bad Request", "the upload ended early");
    return;
  }

  if (this->lfs_trigger_ == NULL || this->minute_import_done_ == NULL) {
    abort_minute_import_();
    send_error_json_(req, "503 Service Unavailable", "history task is not running");
    return;
  }

  // Drain a signal left by a swap that never reported back.
  while (xSemaphoreTake(this->minute_import_done_, 0) == pdTRUE) {}

  imp.apply_requested = true;
  xSemaphoreGive(this->lfs_trigger_);
  if (xSemaphoreTake(this->minute_import_done_, pdMS_TO_TICKS(MINUTE_IMPORT_TIMEOUT_MS)) != pdTRUE) {
    // The swap may still be running, so nothing is cleaned up behind it.
    ESP_LOGE(TAG, "import minutes: the restore did not report back within %lu s",
             (unsigned long) (MINUTE_IMPORT_TIMEOUT_MS / 1000));
    send_error_json_(req, "500 Internal Server Error", "the restore did not finish");
    return;
  }

  if (!imp.apply_ok) {
    const char *why = imp.apply_fail ? imp.apply_fail : "restore failed";
    ESP_LOGW(TAG, "import minutes: %s", why);
    send_error_json_(req, "500 Internal Server Error", why);
    return;
  }

  char body[128];
  snprintf(body, sizeof(body),
           "{\"imported\":%u,\"source_count\":%u,\"dropped_oldest\":%u}",
           (unsigned) imp.apply_written, (unsigned) imp.hdr.count, (unsigned) imp.skip);
  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_send(req, body, strlen(body));
}


void EcodanDashboard::capture_daily_perf_(time_t ts) {
  struct tm dt{};
  localtime_r(&ts, &dt);
  const int32_t day_key = dt.tm_year * 366 + dt.tm_yday;
  const int secs_today = dt.tm_hour * 3600 + dt.tm_min * 60 + dt.tm_sec;

  auto get = [](sensor::Sensor *s) -> float {
    return (s && s->has_state() && !std::isnan(s->state)) ? s->state : NAN;
  };
  const float v[6] = { get(heating_consumed_), get(heating_produced_),
                       get(cooling_consumed_), get(cooling_produced_),
                       get(dhw_consumed_),     get(dhw_delivered_) };
  DailyClose closing{};
  if (!daily_perf_.observe(day_key, (uint32_t) ts, secs_today, v, &closing)) return;

  {
    DailyPerfRecord rec{};
    rec.day_ts = closing.day_ts;
    for (int i = 0; i < 6; i++) rec.values[i] = closing.values[i];

    bool wrote = false;
    if (history_mutex_ != NULL &&
        xSemaphoreTake(history_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
      // One record per date: a day measured again rewrites the slot it already owns instead of filing a second record.
      const bool same_day = daily_slot_valid_ && closing.day_ts == daily_last_ts_;
      const size_t pos = same_day ? daily_last_pos_ : daily_head_ % daily_max_;
      if (!same_day) {
        daily_head_ = (daily_head_ + 1) % daily_max_;
        if (daily_count_ < daily_max_) daily_count_++;
      }
      FILE *f = fopen(LFS_DAILY_PATH, "r+b");
      if (f != nullptr) {
        fseek(f, LFS_DATA_OFFSET + pos * sizeof(rec), SEEK_SET);
        wrote = (fwrite(&rec, sizeof(rec), 1, f) == 1);
        if (wrote) {
          daily_slot_valid_ = true;
          daily_last_pos_ = pos;
          daily_last_ts_ = closing.day_ts;
          CircularFileHeader hdr{};
          fseek(f, 0, SEEK_SET);
          if (fread(&hdr, sizeof(hdr), 1, f) == 1) {
            hdr.head  = (uint32_t)daily_head_;
            hdr.count = (uint32_t)daily_count_;
            fseek(f, 0, SEEK_SET);
            fwrite(&hdr, sizeof(hdr), 1, f);
          }
        }
        fclose(f);
      }
      xSemaphoreGive(history_mutex_);
    }
    struct tm day_tm{};
    time_t day_t = (time_t) closing.day_ts;
    localtime_r(&day_t, &day_tm);
    ESP_LOGI(TAG, "daily perf %s %04d-%02d-%02d: h %.1f/%.1f c %.1f/%.1f dhw %.1f/%.1f kWh",
             wrote ? "stored" : "LOST", 1900 + day_tm.tm_year, 1 + day_tm.tm_mon, day_tm.tm_mday,
             rec.values[0], rec.values[1], rec.values[2],
             rec.values[3], rec.values[4], rec.values[5]);
  }
}

void EcodanDashboard::handle_daily_request_(AsyncWebServerRequest *request) {
  httpd_req_t *req = *request;
  httpd_resp_set_status(req, "200 OK");
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

  DailyPerfRecord recs[MAX_DAILY];
  size_t head = 0, count = 0;
  const size_t max = daily_max_;
  if (history_mutex_ != NULL &&
      xSemaphoreTake(history_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
    head = daily_head_; count = daily_count_;
    xSemaphoreGive(history_mutex_);
  }
  if (count > 0) {
    FILE *f = fopen(LFS_DAILY_PATH, "rb");
    if (f == nullptr) {
      count = 0;
    } else {
      const size_t start = (head + max - count) % max;
      const size_t first = std::min(count, max - start);
      fseek(f, LFS_DATA_OFFSET + start * sizeof(DailyPerfRecord), SEEK_SET);
      size_t got = fread(recs, sizeof(DailyPerfRecord), first, f);
      if (count > first) {
        fseek(f, LFS_DATA_OFFSET, SEEK_SET);
        got += fread(recs + first, sizeof(DailyPerfRecord), count - first, f);
      }
      fclose(f);
      count = got;
    }
  }

  std::string out = "[";
  char buf[160];
  for (size_t i = 0; i < count; i++) {
    time_t t = (time_t)recs[i].day_ts;
    struct tm dt{};
    localtime_r(&t, &dt);
    snprintf(buf, sizeof(buf),
             "{\"d\":\"%04d-%02d-%02d\",\"hc\":%.1f,\"hp\":%.1f,\"cc\":%.1f,\"cp\":%.1f,\"dc\":%.1f,\"dp\":%.1f}",
             1900 + dt.tm_year, 1 + dt.tm_mon, dt.tm_mday,
             recs[i].values[0], recs[i].values[1], recs[i].values[2],
             recs[i].values[3], recs[i].values[4], recs[i].values[5]);
    out += buf;
    if (i + 1 < count) out += ",";
  }
  out += "]";
  httpd_resp_send(req, out.c_str(), out.size());
}

}  // namespace asgard_dashboard
}  // namespace esphome