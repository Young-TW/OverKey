#include "stats_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "loader.h"
#include "mods.h"
#include "pp.h"
#include "stats.h"
#include "strutil.h"

namespace {

// 各紀錄的難度；原速的直接取選單已算好的值，其餘讀譜計算（同一範圍只算一次）
class DifficultyLookup {
public:
    explicit DifficultyLookup(const std::vector<Entry>& entries) {
        for (const Entry& e : entries) byHash_.emplace(e.hash, &e);
    }
    std::optional<RatedDifficulty> operator()(const ScoreRecord& r) {
        const auto it = byHash_.find(r.mapHash);
        if (it == byHash_.end()) return std::nullopt;
        const Entry& e = *it->second;
        const std::string label = groupLabel(r.group);
        if (label.empty() && e.metrics.quaverDiff && e.metrics.osuStar)
            return RatedDifficulty{*e.metrics.quaverDiff, *e.metrics.osuStar};
        const auto [cached, added] = cache_.try_emplace(r.mapHash + " " + label);
        if (added) {
            const Beatmap map = applyRules(loadBeatmap(e.path), r.group);
            cached->second = {quaverDifficulty(map.notes, map.keyCount, r.group.rate),
                              osuStarRating(map.notes, map.keyCount, r.group.rate)};
        }
        return cached->second;
    }

private:
    std::unordered_map<std::string, const Entry*> byHash_;
    std::unordered_map<std::string, RatedDifficulty> cache_;
};

void drawStats(PixelCanvas& canvas, const PlayerStats& s,
               const std::unordered_map<std::string, std::string>& labels) {
    char buf[96];
    const int cols = canvas.cols(), rows = canvas.rows();
    auto line = [&](int y, const char* name, const std::string& value, Rgb c) {
        canvas.putText(2, y, name, kGray);
        canvas.putText(20, y, value, c);
    };
    int y = 3;
    std::snprintf(buf, sizeof(buf), "%.2f", s.osuTotal);
    line(y++, "OSU PP TOTAL", buf, kGold);
    std::snprintf(buf, sizeof(buf), "%.2f", s.quaverTotal);
    line(y++, "QUAVER TOTAL", buf, kPurple);
    line(y++, "PLAYS", std::to_string(s.plays) + (s.failed ? "  (" + std::to_string(s.failed) +
                                                                  " failed)" : ""), kWhite);
    line(y++, "MAPS PLAYED", std::to_string(s.maps), kWhite);
    line(y++, "NOTES HIT", std::to_string(s.hits), kWhite);
    std::snprintf(buf, sizeof(buf), "%.2f%%", s.averageAccuracy);
    line(y++, "AVG ACCURACY", buf, kWhite);
    std::vector<double> days(s.playsPerDay.begin(), s.playsPerDay.end());
    line(y++, "LAST 30 DAYS", sparkline(days), kSky);

    ++y;
    canvas.putText(2, y++, "BEST GRADES", kGold);
    const char* names[] = {"SS", "S", "A", "B", "C", "D"};
    const int peak = std::max(1, *std::max_element(s.grades.begin(), s.grades.end()));
    for (std::size_t i = 0; i < s.grades.size(); ++i, ++y) {
        const Rgb c = gradeRgb(names[i]);
        canvas.putText(2, y, names[i], c);
        const int w = s.grades[i] * 24 / peak;
        if (s.grades[i] > 0) canvas.fillRect(5, y * 8 + 2, 5 + w, y * 8 + 6, fadeToBg(c, 0.7f));
        canvas.putText(7 + w, y, std::to_string(s.grades[i]), kGray);
    }

    // 各軌準度：每種玩過的鍵數一列長條（高度為 80%～100%），下方附平均偏移
    ++y;
    canvas.putText(2, y++, "LANE ACCURACY  (mean error in ms, + = late)", kGold);
    int x = 2;
    bool anyLane = false;
    for (int k = 4; k <= 7; ++k) {
        const auto& lanes = s.lanes[static_cast<std::size_t>(k)];
        const int width = k * 6 + 4;
        if (std::all_of(lanes.begin(), lanes.end(), [](const auto& l) { return l.notes == 0; }))
            continue;
        anyLane = true;
        if (x + width > cols) {
            x = 2;
            y += 8;
        }
        if (y + 6 >= rows) break;
        canvas.putText(x, y, std::to_string(k) + "K", kWhite);
        for (int l = 0; l < k; ++l) {
            const PlayerStats::Lane& lane = lanes[static_cast<std::size_t>(l)];
            const int lx = x + 3 + l * 6;
            const double level = std::clamp((lane.accuracy - 80.0) / 20.0, 0.0, 1.0);
            const int bottom = (y + 4) * 8 - 1;
            canvas.fillRect(lx, bottom - (int)std::lround(level * 31.0), lx + 3, bottom,
                            laneColor(l, k));
            std::snprintf(buf, sizeof(buf), "%.0f%%", lane.accuracy);
            canvas.putText(lx, y + 4, buf, kWhite);
            std::snprintf(buf, sizeof(buf), "%+.0f", lane.meanErrMs);
            canvas.putText(lx, y + 5, buf, kGray);
        }
        x += width;
    }
    if (!anyLane) canvas.putText(2, y, "recorded from your next play on", kGray);

    const int tx = std::max(48, cols / 2 - 8);
    if (cols - tx < 40) return;
    canvas.putText(tx, 3, "TOP PLAYS", kGold);
    canvas.putText(cols - 26, 3, "    PP      QR      acc", kGray);
    for (std::size_t i = 0; i < s.top.size() && 4 + (int)i < std::min(rows - 14, 24); ++i) {
        const PlayerStats::Top& t = s.top[i];
        const int ty = 4 + (int)i;
        const auto it = labels.find(t.record->mapHash);
        std::string label = it != labels.end() ? it->second : fs::path(t.record->path).stem().string();
        const std::string mods = groupLabel(t.record->group);
        if (!mods.empty()) label = "[" + mods + "] " + label;
        canvas.putText(tx, ty, strutil::ellipsizeDisplay(label, cols - 28 - tx), kWhite);
        std::snprintf(buf, sizeof(buf), "%7.2f", t.osuPP);
        canvas.putText(cols - 27, ty, buf, kGold);
        std::snprintf(buf, sizeof(buf), "%6.2f", t.quaverRating);
        canvas.putText(cols - 18, ty, buf, kPurple);
        std::snprintf(buf, sizeof(buf), "%7.2f%%", t.record->accuracy);
        canvas.putText(cols - 11, ty, buf, kGray);
    }
}

}  // namespace

void runStats(Terminal& term, const std::vector<Entry>& entries, const ScoreBook& scores) {
    std::unordered_map<std::string, std::string> labels;
    for (const Entry& e : entries) labels.emplace(e.hash, e.label);
    Loader loader;
    std::future<PlayerStats> pending = loader.submit([&] {
        DifficultyLookup lookup{entries};
        return computeStats(scores.all(), std::ref(lookup), std::time(nullptr));
    });
    std::optional<PlayerStats> stats;
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll())
            if (e.type == KeyEvent::Press &&
                (e.code == 27 || e.code == 'q' || e.code == 't' || e.code == 3))
                return;
        if (!stats && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            stats = pending.get();
        canvas.clear();
        canvas.putText(2, 1, "STATISTICS", kGold);
        canvas.putText(14, 1, "esc back", kGray);
        if (stats) drawStats(canvas, *stats, labels);
        else canvas.putText(2, 3, "calculating...", kGray);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
