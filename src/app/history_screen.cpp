#include "history_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "foreign_screen.h"
#include "mods.h"
#include "play_screen.h"
#include "pp.h"
#include "replay_store.h"
#include "result_screen.h"
#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyUp;

namespace {

std::string dateLabel(std::int64_t unixSec) {
    if (unixSec == 0) return "(older)";
    const std::time_t t = static_cast<std::time_t>(unixSec);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[24];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
    return buf;
}

// 準度曲線：每場一根長條，由左（舊）到右（新），高度以本譜最低～最高準度為範圍
void drawChart(PixelCanvas& canvas, const std::vector<ScoreRecord>& plays, int selected, int x,
               int topRow, int width, int rows) {
    const int n = static_cast<int>(plays.size());
    const int barW = std::clamp(width / std::max(1, n), 1, 4);
    const int shown = std::min(n, width / barW);
    const int first = std::clamp(selected - shown / 2, 0, n - shown);

    double lo = 100.0, hi = 0.0;
    for (int i = first; i < first + shown; ++i) {
        lo = std::min(lo, plays[i].accuracy);
        hi = std::max(hi, plays[i].accuracy);
    }
    lo = std::min(std::floor(lo), hi - 1.0);
    const int bottom = (topRow + rows) * 8 - 1;
    const int h = rows * 8;
    for (int i = 0; i < shown; ++i) {
        const ScoreRecord& r = plays[first + i];
        const int bar = std::max(1, (int)std::lround((r.accuracy - lo) / (hi - lo) * h));
        const Rgb c = first + i == selected ? kWhite : fadeToBg(gradeRgb(r.grade.c_str()), 0.7f);
        const int x0 = x + i * barW;
        canvas.fillRect(x0, bottom - bar + 1, x0 + std::max(1, barW - 1) - 1, bottom, c);
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%6.2f%%", hi);
    canvas.putText(x - 9, topRow, buf, kGray);
    std::snprintf(buf, sizeof(buf), "%6.2f%%", lo);
    canvas.putText(x - 9, topRow + rows - 1, buf, kGray);
}

}  // namespace

bool runHistory(Terminal& term, const Entry& entry, ScoreBook& scores, const std::string& player,
                int& selected) {
    std::vector<ScoreRecord> plays = scores.history(entry.hash);
    if (plays.empty()) return false;
    const Beatmap original = loadBeatmap(entry.path);
    struct Difficulty {
        double quaver, osu;
    };
    std::map<std::string, Difficulty> byGroup;
    for (const ScoreRecord& r : plays) {
        const auto [it, added] = byGroup.try_emplace(groupLabel(r.group));
        if (!added) continue;
        const Beatmap map = applyRules(original, r.group);
        it->second = {quaverDifficulty(map, r.group.rate),
                      osuStarRating(map.notes, map.keyCount, r.group.rate)};
    }

    const int n = static_cast<int>(plays.size());
    if (selected < 0 || selected >= n) selected = n - 1;
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    bool confirmDelete = false;
    std::string notice;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            const bool confirmed = confirmDelete && e.code == 'd';
            confirmDelete = false;
            notice.clear();
            if (e.code == 'd' && e.type == KeyEvent::Press) {
                ScoreRecord& play = plays[selected];
                if (play.replay.empty()) {
                    notice = "this play has no replay";
                } else if (scores.bestReplays().count(play.replay) != 0) {
                    notice = "this is your best play - its replay is always kept";
                } else if (!confirmed) {
                    confirmDelete = true;
                    notice = "press d again to delete this replay (the score stays)";
                } else if (deleteReplay(kReplayDir, scores, play.replay)) {
                    play.replay.clear();
                    notice = "replay deleted";
                } else {
                    notice = "could not delete the replay";
                }
                continue;
            }
            if (e.code == 'e' && e.type == KeyEvent::Press) {
                notice = exportReplay(entry, plays[selected], kReplayDir, player);
                continue;
            }
            if (e.code == 27 || e.code == 'q' || e.code == 'h' || e.code == 3)
                return false;
            if (e.code == 'w' && !plays[selected].replay.empty()) return true;
            if (e.code == kKeyDown || e.code == 'j') selected = std::max(0, selected - 1);
            if (e.code == kKeyUp || e.code == 'k') selected = std::min(n - 1, selected + 1);
            if (e.code == 13 || e.code == 32) {
                viewResult(term, entry, plays[selected]);
                canvas.forceRedraw();
            }
        }

        canvas.clear();
        canvas.putText(2, 1, "HISTORY", kGold);
        canvas.putText(11, 1, strutil::ellipsizeDisplay(entry.label, term.cols() - 13), kWhite);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%d play%s   up/down select   enter details   w watch   e export   d delete replay   esc back", n,
                      n == 1 ? "" : "s");
        if (notice.empty()) canvas.putText(2, 2, buf, kGray);
        else canvas.putText(2, 2, notice, kGold);

        constexpr int kChartTop = 4;
        const int chartRows = std::clamp(term.rows() / 4, 3, 8);
        drawChart(canvas, plays, selected, 12, kChartTop, std::max(8, term.cols() - 15),
                  chartRows);

        const int listTop = kChartTop + chartRows + 2;
        canvas.putText(4, listTop - 1,
                       "date              grade  accuracy     score   combo      QR       PP   mods", kGray);
        const int visible = std::max(1, term.rows() - listTop - 1);
        const int selRow = n - 1 - selected;  // 清單由新到舊
        const int scroll = std::clamp(selRow - visible / 2, 0, std::max(0, n - visible));
        for (int row = 0; row < visible && scroll + row < n; ++row) {
            const int i = n - 1 - (scroll + row);
            const ScoreRecord& r = plays[i];
            const int y = listTop + row;
            const bool sel = i == selected;
            if (sel) canvas.fillRectBg(1, y, term.cols() - 2, y, kSelBg);
            const Rgb text = sel ? kWhite : kGray;
            canvas.putText(2, y, r.score == scores.best(entry.hash, r.group).score ? "*" : " ", kGold);
            canvas.putText(4, y, dateLabel(r.playedAt), text);
            if (!r.replay.empty()) canvas.putText(21, y, "\xE2\x96\xB6", kSky);  // ▶ 有重播
            canvas.putText(23, y, r.grade, gradeRgb(r.grade.c_str()));
            std::snprintf(buf, sizeof(buf), "%7.2f%% %9d  %5dx", r.accuracy, r.score, r.maxCombo);
            canvas.putText(29, y, buf, text);
            if (r.hasRating()) {
                const Difficulty& d = byGroup[groupLabel(r.group)];
                const RatingEstimate e =
                    makeRating(d.quaver, d.osu, r.quaverCounts, r.osuCounts);
                std::snprintf(buf, sizeof(buf), "%6.2f", e.quaverRating);
                canvas.putText(56, y, buf, sel ? kPurple : fadeToBg(kPurple, 0.7f));
                std::snprintf(buf, sizeof(buf), "%7.2f", e.osuPP);
                canvas.putText(64, y, buf, sel ? kGold : fadeToBg(kGold, 0.7f));
            } else {
                canvas.putText(61, y, "-        -", kGray);
            }
            canvas.putText(74, y, groupLabel(r.group) + (r.mods.empty() ? "" : " " + r.mods), kGold);
        }
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
