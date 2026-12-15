#pragma once
// Day close for /dashboard/daily: a day is the sum of the increments its registers made while it ran, never the level they held (as in delta_energy_consumed_increasing, confs/base.yaml).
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
    // Observe one minute; returns true with the finished day when a sample falls in a new day.
    bool observe(int32_t day_key, uint32_t ts, int secs_today, const float v[6],
                 DailyClose *out) {
        bool any_valid = false;
        for (size_t i = 0; i < 6; i++) if (!std::isnan(v[i])) any_valid = true;
        if (!any_valid) return false;

        if (last_day_ < 0) {
            last_day_ = day_key;
            day_ts_ = ts - (uint32_t) secs_today;
            for (size_t i = 0; i < 6; i++) last_seen_[i] = v[i];
            return false;
        }

        if (day_key != last_day_) {
            out->day_ts = day_ts_;
            for (size_t i = 0; i < 6; i++) out->values[i] = acc_[i];
            // The new day starts here; nothing carries over from the old one.
            last_day_ = day_key;
            day_ts_ = ts - (uint32_t) secs_today;
            for (size_t i = 0; i < 6; i++) {
                acc_[i] = 0.0f;
                last_seen_[i] = v[i];
            }
            return true;
        }

        for (size_t i = 0; i < 6; i++) {
            if (std::isnan(v[i])) continue;
            if (!std::isnan(last_seen_[i])) {
                const float d = value_or(v[i]) - value_or(last_seen_[i]);
                if (d > 0.0f) acc_[i] += d;
            }
            last_seen_[i] = v[i];
        }
        return false;
    }

private:
    static float value_or(float x) { return std::isnan(x) ? 0.0f : std::max(x, 0.0f); }

    float    last_seen_[6] = {NAN, NAN, NAN, NAN, NAN, NAN};
    float    acc_[6]       = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    int32_t  last_day_     = -1;
    uint32_t day_ts_       = 0;
};

}  // namespace asgard_dashboard
}  // namespace esphome
