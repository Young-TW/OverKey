#include "stats.h"

#include <algorithm>
#include <unordered_map>

#include "library.h"
#include "pp.h"

namespace {

// 每張譜面的最佳值，由高到低。官方總分皆以 0.95^n 遞減加權（此處不含 osu! 的遊玩數加成）
class WeightedList {
public:
    // 某張譜面的最佳值由 from 提高到 to（from 為 0 表示第一次）；沒有提高則不變
    void raise(double from, double to) {
        if (to <= from) return;
        if (const auto it = std::find(values_.begin(), values_.end(), from); it != values_.end())
            values_.erase(it);
        values_.insert(std::upper_bound(values_.begin(), values_.end(), to, std::greater<double>()),
                       to);
    }
    double total() const {
        double sum = 0.0, weight = 1.0;
        for (const double v : values_) {
            sum += v * weight;
            weight *= 0.95;
            if (weight < 1e-9) break;
        }
        return sum;
    }

private:
    std::vector<double> values_;
};

}  // namespace

PlayerStats computeStats(
    const std::vector<ScoreRecord>& records,
    const std::function<std::optional<RatedDifficulty>(const ScoreRecord&)>& difficultyOf,
    std::int64_t now, int keyCount, const std::function<int(const ScoreRecord&)>& keyCountOf) {
    struct MapBest {
        int grade = 0;
        double quaver = 0.0;
        PlayerStats::Top top{nullptr, 0.0, -1.0};
    };
    struct LaneSum {
        long long units = 0, points = 0;
        double err = 0.0;
        int errSamples = 0;
    };
    PlayerStats s;
    std::unordered_map<std::string, MapBest> maps;
    std::array<std::array<LaneSum, kMaxKeys>, kMaxKeys + 1> laneSums{};
    double accSum = 0.0;

    WeightedList osuBests, quaverBests;

    for (const ScoreRecord& r : records) {
        if (keyCount != 0 && keyCountOf(r) != keyCount) continue;
        ++s.plays;
        for (std::size_t i = 0; i + 1 < r.counts.size(); ++i) s.hits += r.counts[i];
        if (r.playedAt > 0) {
            const std::int64_t daysAgo = std::max<std::int64_t>(0, now - r.playedAt) / 86400;
            if (daysAgo < PlayerStats::kDays)
                ++s.playsPerDay[static_cast<std::size_t>(PlayerStats::kDays - 1 - daysAgo)];
        }
        if (r.keyCount >= kMinKeys && r.keyCount <= kMaxKeys)
            for (std::size_t l = 0; l < kMaxKeys; ++l) {
                LaneSum& sum = laneSums[static_cast<std::size_t>(r.keyCount)][l];
                sum.units += r.lanes[l].units;
                sum.points += r.lanes[l].points;
                sum.err += r.lanes[l].errSumMs;
                sum.errSamples += r.lanes[l].errSamples;
            }

        MapBest& best = maps[r.mapHash.empty() ? r.path : r.mapHash];
        if (r.failed) {
            ++s.failed;
            continue;
        }
        accSum += r.accuracy;
        best.grade = std::max(best.grade, gradeRank(&r));
        if (!r.hasRating()) continue;
        const auto diff = difficultyOf(r);
        if (!diff) continue;
        const RatingEstimate e = makeRating(diff->quaver, diff->osu, r.quaverCounts, r.osuCounts);
        quaverBests.raise(best.quaver, e.quaverRating);
        osuBests.raise(std::max(0.0, best.top.osuPP), e.osuPP);
        s.progress.push_back({r.playedAt, osuBests.total(), quaverBests.total()});
        best.quaver = std::max(best.quaver, e.quaverRating);
        if (e.osuPP > best.top.osuPP) best.top = {&r, e.quaverRating, e.osuPP};
    }

    s.maps = static_cast<int>(maps.size());
    if (s.plays > s.failed) s.averageAccuracy = accSum / (s.plays - s.failed);
    for (const auto& [hash, m] : maps) {
        if (m.grade > 0) ++s.grades[static_cast<std::size_t>(6 - m.grade)];
        if (!m.top.record) continue;
        s.top.push_back(m.top);
    }
    s.quaverTotal = quaverBests.total();
    s.osuTotal = osuBests.total();
    std::sort(s.top.begin(), s.top.end(), [](const auto& a, const auto& b) {
        return a.osuPP != b.osuPP ? a.osuPP > b.osuPP : a.record < b.record;
    });
    for (std::size_t k = 0; k < laneSums.size(); ++k)
        for (std::size_t l = 0; l < kMaxKeys; ++l) {
            const LaneSum& sum = laneSums[k][l];
            if (sum.units == 0) continue;
            s.lanes[k][l] = {static_cast<int>(sum.units),
                             100.0 * static_cast<double>(sum.points) /
                                 (300.0 * static_cast<double>(sum.units)),
                             sum.errSamples > 0 ? sum.err / sum.errSamples : 0.0};
        }
    return s;
}
