#pragma once
// Day close for /dashboard/daily. A1/A2 hold the previous day's totals until midnight replaces them.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace esphome {
namespace asgard_dashboard {

struct DailyClose {
    uint32_t day_ts;    // midnight (local) of the day the values belong to
    float    values[6]; // kWh that day added to each register
};

class DailyPerfTracker {
public:
    // One sample per minute; returns true once a day, with the day that just ended.
    bool observe(int32_t day_key, uint32_t ts, int secs_today, const float v[6],
                 DailyClose *out) {
        bool any_valid = false;
        for (size_t i = 0; i < 6; i++) if (!std::isnan(v[i])) any_valid = true;
        if (!any_valid) return false;

        if (last_seen_day_ == DAY_NONE) {
            remember(v);
            last_seen_day_ = day_key;
            return false;
        }
        if (day_key < last_seen_day_) return false;  // clock stepped back: a visit, not a day
        if (day_key == last_seen_day_) {
            remember(v);
            return false;
        }
        // Close only once the snapshot has refreshed; ten minutes past midnight is the fallback.
        if (secs_today > CLOSE_WINDOW_S) return false;
        if (!rolled(v) && secs_today < CLOSE_AT_S) return false;

        DailyClose closing{};
        closing.day_ts = ts - (uint32_t) secs_today - SECONDS_PER_DAY;
        bool measured = false;
        for (size_t i = 0; i < 6; i++) {
            closing.values[i] = value_or(v[i]);
            if (closing.values[i] > 0.0f) measured = true;
        }
        remember(v);
        last_seen_day_ = day_key;
        if (!measured) return false;
        *out = closing;
        return true;
    }

private:
    static constexpr int32_t DAY_NONE = -2147483647 - 1;
    static constexpr uint32_t SECONDS_PER_DAY = 86400u;
    static constexpr int CLOSE_AT_S = 10 * 60;
    static constexpr int CLOSE_WINDOW_S = 30 * 60;
    static constexpr float ROLL_EPS = 0.005f;

    static float value_or(float x) { return std::isnan(x) ? 0.0f : std::max(x, 0.0f); }

    void remember(const float v[6]) {
        for (size_t i = 0; i < 6; i++) held_[i] = v[i];
    }

    // Refreshed once every readable register has moved off yesterday's number.
    bool rolled(const float v[6]) const {
        for (size_t i = 0; i < 6; i++) {
            if (std::isnan(v[i]) || std::isnan(held_[i])) continue;
            if (std::fabs(v[i] - held_[i]) <= ROLL_EPS) return false;
        }
        return true;
    }

    int32_t last_seen_day_ = DAY_NONE;
    float   held_[6]       = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
};

}  // namespace asgard_dashboard
}  // namespace esphome