#pragma once
// Day close for /dashboard/daily. Yesterday is written once, on the first sample after
// midnight: what its own register reached, either the count it climbed to after it cleared or
// the level it never left. Nothing is summed from samples, so a lost minute, a restart or the
// FTC clock stepping out of the day and back cannot delete energy (2026-12-17 filed 5.7 kWh of
// the 119 kWh the minute ring metered).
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

        if (last_day_ == day_key || last_day_ == DAY_NONE) {
            watch(day_key, v);
            return false;
        }
        // Only a sample near midnight ends a day: the FTC clock's hour==24 clamp dates samples
        // into the next day and back, and those must not close anything.
        if (secs_today > CLOSE_WINDOW_S) {
            watch(last_day_, v);
            return false;
        }

        DailyClose closing{};
        closing.day_ts = ts - (uint32_t) secs_today - SECONDS_PER_DAY;
        bool measured = false;
        for (size_t i = 0; i < 6; i++) {
            if (peak_[i] < v[i]) peak_[i] = v[i];
            closing.values[i] = day_value(i);
            if (closing.values[i] > 0.0f) measured = true;
        }
        // Re-seed on the level this sample reports: it is where today starts.
        for (size_t i = 0; i < 6; i++) {
            base_[i] = value_or(v[i]);
            peak_[i] = base_[i];
            cleared_[i] = false;
        }
        last_day_ = day_key;
        if (!measured) return false;
        *out = closing;
        return true;
    }

private:
    static constexpr int32_t DAY_NONE = -2147483647 - 1;
    static constexpr uint32_t SECONDS_PER_DAY = 86400u;
    // A day is written on the first sample of the next one, up to this far into it.
    static constexpr int CLOSE_WINDOW_S = 10 * 60;

    static float value_or(float x) { return std::isnan(x) ? 0.0f : std::max(x, 0.0f); }

    void watch(int32_t day_key, const float v[6]) {
        if (last_day_ == DAY_NONE) {
            for (size_t i = 0; i < 6; i++) {
                base_[i] = value_or(v[i]);
                peak_[i] = base_[i];
            }
            last_day_ = day_key;
            return;
        }
        for (size_t i = 0; i < 6; i++) {
            if (std::isnan(v[i])) continue;
            const float level = value_or(v[i]);
            // Below the level the day started on the register can only be if it cleared; from
            // there its own climb is what the day is worth.
            if (level < base_[i]) {
                cleared_[i] = true;
                base_[i] = level;
                peak_[i] = level;
            } else if (level > peak_[i]) {
                peak_[i] = level;
            }
        }
    }

    // A register that cleared counts the day itself; one that never did holds another day's
    // total, so only its change over the day counts.
    float day_value(size_t i) const {
        return cleared_[i] ? peak_[i] : std::max(0.0f, peak_[i] - base_[i]);
    }

    int32_t last_day_ = DAY_NONE;
    float   base_[6]  = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float   peak_[6]  = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    bool    cleared_[6] = {false, false, false, false, false, false};
};

}  // namespace asgard_dashboard
}  // namespace esphome
