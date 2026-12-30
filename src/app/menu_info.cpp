#include "menu_info.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>

#include "pp.h"
#include "strutil.h"

MenuInfo loadMenuInfo(const fs::path& path, const Mods& mods, bool scrollVelocity) {
    MenuInfo mi;
    mi.info = loadBeatmapInfo(path);
    const Beatmap map = loadBeatmap(path);
    mi.notes = mods.apply(map, std::random_device{}()).notes;
    if (scrollVelocity) mi.scroll = ScrollMap{map};
    mi.positions = NotePositions{mi.notes, mi.scroll};
    const ScoreGroup group = mods.scoreGroup();
    const Beatmap rated = applyRules(map, group);
    mi.quaverDiff = quaverDifficulty(rated.notes, rated.keyCount, group.rate);
    mi.osuStar = osuStarRating(rated.notes, rated.keyCount, group.rate);
    return mi;
}

void drawInfoPanel(PixelCanvas& canvas, int x, int y, const MenuInfo& info,
                   const ScoreGroup& group, const ScoreRecord& best,
                   const std::vector<ScoreRecord>& plays) {
    const int pw = canvas.cols() - x - 1;  // 詳情面板文字寬（以顯示格數截斷）
    canvas.putText(x, y++, strutil::ellipsizeDisplay(info.info.title, pw), kWhite);
    canvas.putText(x, y++, strutil::ellipsizeDisplay(info.info.artist, pw), kGray);
    canvas.putText(x, y++, strutil::ellipsizeDisplay(info.info.version, pw), kGold);
    char difbuf[48];
    std::snprintf(difbuf, sizeof(difbuf), "Q Diff  %.2f", info.quaverDiff);
    canvas.putText(x, y++, difbuf, kSky);
    std::snprintf(difbuf, sizeof(difbuf), "osu!    %.2f*", info.osuStar);
    canvas.putText(x, y++, difbuf, kSky);
    ++y;
    const int sec = info.info.lengthMs / 1000;
    canvas.putText(x, y++, "notes  " + std::to_string(info.info.noteCount), kWhite);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "length %d:%02d", sec / 60, sec % 60);
    canvas.putText(x, y++, buf, kWhite);
    ++y;
    canvas.putText(x, y++, "BEST  " + groupLabel(group), kGray);
    if (best.valid) {
        std::snprintf(buf, sizeof(buf), "%s  %.2f%%", best.grade.c_str(),
                      best.accuracy);
        canvas.putText(x, y++, buf, kGold);
        std::snprintf(buf, sizeof(buf), "%d  x%d", best.score, best.maxCombo);
        canvas.putText(x, y++, buf, kWhite);
    } else {
        canvas.putText(x, y++, "not played", kGray);
    }
    if (plays.size() > 1) {  // 最近幾場的準度走勢與紀錄
        constexpr std::size_t kTrend = 20, kRecent = 5;
        std::vector<double> trend;
        for (std::size_t i = plays.size() - std::min(plays.size(), kTrend);
             i < plays.size(); ++i)
            trend.push_back(plays[i].accuracy);
        ++y;
        std::snprintf(buf, sizeof(buf), "RECENT  (%zu plays)", plays.size());
        canvas.putText(x, y++, buf, kGray);
        canvas.putText(x, y++, sparkline(trend), kSky);
        for (std::size_t i = 0;
             i < std::min(plays.size(), kRecent) && y < canvas.rows() - 1; ++i) {
            const ScoreRecord& r = plays[plays.size() - 1 - i];
            canvas.putText(x, y, r.grade, gradeRgb(r.grade.c_str()));
            std::snprintf(buf, sizeof(buf), "%6.2f%%  %d  %s", r.accuracy, r.score,
                          groupLabel(r.group).c_str());
            canvas.putText(x + 3, y++, buf, kGray);
        }
    }
}
