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
            // The day key steps into tomorrow and back at the FTC clock's hour==24 clamp, so a filed day is continued and only re-reported once it measures more.
            const uint32_t enter_ts = ts - (uint32_t) secs_today;
            const float *filed = filed_for(day_ts_);
            DailyClose closing{};
            closing.day_ts = day_ts_;
            bool grew = filed == nullptr;
            for (size_t i = 0; i < 6; i++) {
                closing.values[i] = filed ? std::max(filed[i], acc_[i]) : acc_[i];
                if (filed && closing.values[i] > filed[i] + 0.001f) grew = true;
            }
            const float *carry = filed_for(enter_ts);
            last_day_ = day_key;
            day_ts_ = enter_ts;
            for (size_t i = 0; i < 6; i++) {
                acc_[i] = carry ? carry[i] : 0.0f;
                last_seen_[i] = v[i];
            }
            if (!grew) return false;
            remember(closing.day_ts, closing.values, enter_ts);
            *out = closing;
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

    // Filed totals of the two most recent days: the excursion files the day it stepped into in between.
    const float *filed_for(uint32_t day_ts) const {
        if (filed_ts_[0] == day_ts) return filed_[0];
        if (filed_ts_[1] == day_ts) return filed_[1];
        return nullptr;
    }
    void remember(uint32_t day_ts, const float values[6], uint32_t running_ts) {
        int at;
        if (filed_ts_[0] == day_ts)     at = 0;
        else if (filed_ts_[1] == day_ts) at = 1;
        else if (filed_ts_[0] == 0)      at = 0;
        else if (filed_ts_[1] == 0)      at = 1;
        else                             at = filed_ts_[0] == running_ts ? 1 : 0;
        filed_ts_[at] = day_ts;
        for (size_t i = 0; i < 6; i++) filed_[at][i] = values[i];
    }

    float    last_seen_[6] = {NAN, NAN, NAN, NAN, NAN, NAN};
    float    acc_[6]       = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float    filed_[2][6]  = {{0.0f}, {0.0f}};
    uint32_t filed_ts_[2]  = {0, 0};
    int32_t  last_day_     = -1;
    uint32_t day_ts_       = 0;
};

}  // namespace asgard_dashboard
}  // namespace esphome
