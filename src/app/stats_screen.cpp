#include "stats_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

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
            cached->second = {quaverDifficulty(map, r.group.rate),
                              osuStarRating(map.notes, map.keyCount, r.group.rate)};
        }
        return cached->second;
    }

private:
    std::unordered_map<std::string, const Entry*> byHash_;
    std::unordered_map<std::string, RatedDifficulty> cache_;
};

constexpr int kCurveRows = 5;

std::string dayLabel(std::int64_t unixSec) {
    if (unixSec == 0) return "";
    const std::time_t t = static_cast<std::time_t>(unixSec);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

// 總分的成長曲線：橫軸為場次（由舊到新），縱軸由 0 到目前最高
void drawCurve(PixelCanvas& canvas, const char* title,
               const std::vector<PlayerStats::Progress>& points,
               double PlayerStats::Progress::*value, Rgb color, int x, int y, int width) {
    if (y + kCurveRows + 1 >= canvas.rows() || width < 24) return;
    canvas.putText(x, y, title, kGold);
    if (points.size() < 2) {
        canvas.putText(x, y + 1, "needs at least two plays", kGray);
        return;
    }
    char buf[24];
    double peak = 1e-9;
    for (const auto& p : points) peak = std::max(peak, p.*value);
    std::snprintf(buf, sizeof(buf), "%.1f", points.back().*value);
    canvas.putText(x + width - (int)std::string(buf).size(), y, buf, color);
    const int bottom = (y + 1 + kCurveRows) * 8 - 1, height = kCurveRows * 8;
    for (int i = 0; i < width; ++i) {
        const std::size_t at = static_cast<std::size_t>(i) * (points.size() - 1) /
                               static_cast<std::size_t>(width - 1);
        const int h = static_cast<int>(std::lround(points[at].*value / peak * height));
        if (h > 0) canvas.fillRect(x + i, bottom - h + 1, x + i, bottom, fadeToBg(color, 0.6f));
    }
    const std::string last = dayLabel(points.back().playedAt);
    canvas.putText(x, y + 1 + kCurveRows, dayLabel(points.front().playedAt), kGray);
    canvas.putText(x + width - (int)last.size(), y + 1 + kCurveRows, last, kGray);
}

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

    const int tx = std::max(48, cols / 2 - 8);  // 右半部起點
    const bool wide = cols - tx >= 40;

    // 各軌準度：每種玩過的鍵數一列長條（高度為 80%～100%），下方附平均偏移
    ++y;
    canvas.putText(2, y++, "LANE ACCURACY  (mean error in ms, + = late)", kGold);
    int x = 2;
    bool anyLane = false;
    for (int k = kMinKeys; k <= kMaxKeys; ++k) {
        const auto& lanes = s.lanes[static_cast<std::size_t>(k)];
        const int pitch = k > 7 ? 4 : 6;  // 鍵數多時縮窄，讓一種鍵數不超出左半部
        const int width = k * pitch + 5;
        if (std::all_of(lanes.begin(), lanes.end(), [](const auto& l) { return l.notes == 0; }))
            continue;
        anyLane = true;
        if (x > 2 && x + width > (wide ? tx : cols)) {
            x = 2;
            y += 8;
        }
        if (y + 6 >= rows) break;
        canvas.putText(x, y, std::to_string(k) + "K", kWhite);
        for (int l = 0; l < k; ++l) {
            const PlayerStats::Lane& lane = lanes[static_cast<std::size_t>(l)];
            const int lx = x + 4 + l * pitch;
            const double level = std::clamp((lane.accuracy - 80.0) / 20.0, 0.0, 1.0);
            const int bottom = (y + 4) * 8 - 1;
            canvas.fillRect(lx, bottom - (int)std::lround(level * 31.0), lx + pitch - 3, bottom,
                            laneColor(l, k));
            std::snprintf(buf, sizeof(buf), pitch > 4 ? "%.0f%%" : "%.0f", lane.accuracy);
            canvas.putText(lx, y + 4, buf, kWhite);
            std::snprintf(buf, sizeof(buf), "%+.0f", lane.meanErrMs);
            canvas.putText(lx, y + 5, buf, kGray);
        }
        x += width;
    }
    if (!anyLane) canvas.putText(2, y, "recorded from your next play on", kGray);

    if (!wide) return;
    canvas.putText(tx, 3, "TOP PLAYS", kGold);
    canvas.putText(cols - 26, 3, "    PP      QR      acc", kGray);
    const int topRows = std::clamp(rows - 2 * kCurveRows - 10, 3, 20);
    for (std::size_t i = 0; i < s.top.size() && static_cast<int>(i) < topRows; ++i) {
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
    const int curveTop = 4 + topRows + 1;
    drawCurve(canvas, "OSU PP OVER TIME", s.progress, &PlayerStats::Progress::osuTotal, kGold, tx,
              curveTop, cols - tx - 2);
    drawCurve(canvas, "QUAVER RATING OVER TIME", s.progress, &PlayerStats::Progress::quaverTotal,
              kPurple, tx, curveTop + kCurveRows + 2, cols - tx - 2);
}

}  // namespace

void runStats(Terminal& term, const std::vector<Entry>& entries, const ScoreBook& scores) {
    std::unordered_map<std::string, std::string> labels;
    for (const Entry& e : entries) labels.emplace(e.hash, e.label);
    // 分頁：全部，以及玩過的每種鍵數。切換到時才在背景計算
    std::unordered_map<std::string, int> keyCounts;
    for (const Entry& e : entries) keyCounts.emplace(e.hash, e.keyCount);
    auto keyCountOf = [&](const ScoreRecord& r) {
        if (r.keyCount != 0) return r.keyCount;
        const auto it = keyCounts.find(r.mapHash);
        return it == keyCounts.end() ? 0 : it->second;
    };
    std::vector<int> tabs{0};
    {
        std::set<int> played;
        for (const ScoreRecord& r : scores.all()) played.insert(keyCountOf(r));
        played.erase(0);
        tabs.insert(tabs.end(), played.begin(), played.end());
    }
    std::size_t tab = 0;
    std::map<int, PlayerStats> ready;
    DifficultyLookup lookup{entries};  // 只在背景執行緒使用
    std::future<PlayerStats> pending;
    int pendingKeys = 0;
    Loader loader;  // 最後宣告：最先結束，之後其他資料才會消失

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 't' || e.code == 3) return;
            if (e.code == tui::kKeyRight || e.code == 'l' || e.code == 9) tab = (tab + 1) % tabs.size();
            if (e.code == tui::kKeyLeft || e.code == 'h') tab = (tab + tabs.size() - 1) % tabs.size();
        }
        if (pending.valid() && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            ready.emplace(pendingKeys, pending.get());
        const int keys = tabs[tab];
        if (ready.count(keys) == 0 && !pending.valid()) {
            pendingKeys = keys;
            pending = loader.submit([&, keys] {
                return computeStats(scores.all(), std::ref(lookup), std::time(nullptr), keys,
                                    keyCountOf);
            });
        }

        canvas.clear();
        canvas.putText(2, 1, "STATISTICS", kGold);
        int x = 14;
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            const std::string name = tabs[i] == 0 ? "ALL" : std::to_string(tabs[i]) + "K";
            if (i == tab) canvas.fillRectBg(x, 1, x + (int)name.size() + 1, 1, kSelBg);
            canvas.putText(x + 1, 1, name, i == tab ? kWhite : kGray);
            x += (int)name.size() + 3;
        }
        canvas.putText(x + 1, 1, "left/right key count   esc back", kGray);
        if (const auto it = ready.find(keys); it != ready.end()) drawStats(canvas, it->second, labels);
        else canvas.putText(2, 3, "calculating...", kGray);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
