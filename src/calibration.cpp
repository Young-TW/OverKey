#include "calibration.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr std::size_t kPlays = 10;     // 採計的場數
constexpr std::size_t kMinPlays = 3;
constexpr int kMinSamples = 50;        // 打擊數太少的場次不採計
constexpr int kMaxOffsetMs = 300;      // 同設定畫面的範圍

}  // namespace

std::optional<int> suggestAudioOffset(const std::vector<ScoreRecord>& plays) {
    std::vector<std::pair<double, int>> estimates;  // offset、樣本數
    for (auto it = plays.rbegin(); it != plays.rend() && estimates.size() < kPlays; ++it)
        if (!it->failed && it->errSamples >= kMinSamples)
            estimates.push_back({it->audioOffsetMs - it->meanErrMs, it->errSamples});
    if (estimates.size() < kMinPlays) return std::nullopt;
    std::sort(estimates.begin(), estimates.end());
    long long total = 0;
    for (const auto& e : estimates) total += e.second;
    long long seen = 0;
    for (const auto& [offset, samples] : estimates) {
        seen += samples;
        if (seen * 2 >= total)
            return std::clamp(static_cast<int>(std::lround(offset)), -kMaxOffsetMs, kMaxOffsetMs);
    }
    return std::nullopt;
}
