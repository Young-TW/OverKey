#include "stats.h"

#include <algorithm>
#include <unordered_map>

#include "library.h"
#include "pp.h"

namespace {

// 官方總分皆以 0.95^n 遞減加權（此處不含 osu! 的遊玩數加成）
double weightedTotal(std::vector<double> values) {
    std::sort(values.begin(), values.end(), std::greater<double>());
    double total = 0.0, weight = 1.0;
    for (const double v : values) {
        total += v * weight;
        weight *= 0.95;
    }
    return total;
}

}  // namespace

PlayerStats computeStats(
    const std::vector<ScoreRecord>& records,
    const std::function<std::optional<RatedDifficulty>(const ScoreRecord&)>& difficultyOf,
    std::int64_t now) {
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

    for (const ScoreRecord& r : records) {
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
        best.quaver = std::max(best.quaver, e.quaverRating);
        if (e.osuPP > best.top.osuPP) best.top = {&r, e.quaverRating, e.osuPP};
    }

    s.maps = static_cast<int>(maps.size());
    if (s.plays > s.failed) s.averageAccuracy = accSum / (s.plays - s.failed);
    std::vector<double> quaver, osu;
    for (const auto& [hash, m] : maps) {
        if (m.grade > 0) ++s.grades[static_cast<std::size_t>(6 - m.grade)];
        if (!m.top.record) continue;
        quaver.push_back(m.quaver);
        osu.push_back(m.top.osuPP);
        s.top.push_back(m.top);
    }
    s.quaverTotal = weightedTotal(std::move(quaver));
    s.osuTotal = weightedTotal(std::move(osu));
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
