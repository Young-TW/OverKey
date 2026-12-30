#ifndef APP_FPS_METER_H
#define APP_FPS_METER_H

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <vector>

#include "ui_common.h"

// 重繪率統計：avg / 1% low / 0.1% low（取最差幀時間換算）。
// 只計實際送往終端機的幀，因終端機跟不上而略過的不算。
struct FpsMeter {
    static constexpr std::size_t N = 2000;  // 取樣視窗（幀）
    static constexpr auto kStatInterval = std::chrono::milliseconds(500);
    double avg = 0, low1 = 0, low01 = 0;

    FpsMeter() {
        s_.reserve(N);
        worst_.reserve(N);
    }
    void frame(Clock::time_point now) {
        if (last_ != Clock::time_point{}) {
            const double ms = std::chrono::duration<double, std::milli>(now - last_).count();
            if (s_.size() < N) s_.push_back(ms);
            else { s_[idx_] = ms; idx_ = (idx_ + 1) % N; }
        }
        last_ = now;
        if (now - statAt_ >= kStatInterval) {
            statAt_ = now;
            updateStats();
        }
    }

private:
    void updateStats() {
        if (s_.empty()) return;
        double sum = 0;
        for (double v : s_) sum += v;
        avg = 1000.0 * s_.size() / sum;
        // 只需最差的 1%，部分排序即可；緩衝重用，統計本身不製造尖刺
        const std::size_t k1 = std::max<std::size_t>(1, s_.size() / 100);
        const std::size_t k01 = std::max<std::size_t>(1, s_.size() / 1000);
        worst_.assign(s_.begin(), s_.end());
        std::partial_sort(worst_.begin(), worst_.begin() + k1, worst_.end(),
                          std::greater<double>());
        auto low = [&](std::size_t k) {
            double a = 0;
            for (std::size_t i = 0; i < k; ++i) a += worst_[i];
            return 1000.0 * k / a;
        };
        low1 = low(k1);
        low01 = low(k01);
    }
    std::vector<double> s_;  // 幀時間(ms)
    std::vector<double> worst_;
    std::size_t idx_ = 0;
    Clock::time_point last_{}, statAt_{};
};


#endif
