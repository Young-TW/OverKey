#include "result_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#include "mods.h"
#include "strutil.h"

void drawResultScreen(PixelCanvas& canvas, int cols, int rows, const ResultScreenData& d) {
    const int cx = cols / 2;
    // 無背景圖（包含歷史成績）時仍明確使用純黑。遊玩後有背景圖時，placeBackground
    // 會另放一張完整的不透明黑面板；不能只靠這裡的字元背景遮住負 z-index 圖片。
    const ResultPanelArea panel = resultPanelArea(cols, rows);
    canvas.fillRectBg(panel.x, panel.y, panel.x + panel.w - 1, panel.y + panel.h - 1,
                      {0, 0, 0});

    canvas.putText(cx - 3, 1, "RESULT", kWhite);
    canvas.putText(cx + 5, 1, d.mods, kGold);
    {  // 譜面標題（對齊 GUI；CJK 已有寬字元排版）
        const std::string t = strutil::ellipsizeDisplay(d.title, cols - 12);
        canvas.putText(cx - strutil::displayWidth(t) / 2, 2, t, kGray);
    }

    // 大評級（色塊字，佔 4..8 列）：終端太矮時退回一般文字
    const bool big = rows >= 20;
    const char* g = d.grade.c_str();
    if (big) {
        drawBigText(canvas, g, cx, 4 * 8 + 20, gradeRgb(g));  // 佔 4..8 列
    } else {
        canvas.putText(cx - (int)d.grade.size() / 2, 4, g, gradeRgb(g));
    }

    // 左欄：總體數據（同 GUI 的標籤與配色）
    char buf[64];
    const int statsTop = big ? 10 : 6;
    const int lx = std::max(1, cx - 22);
    int ly = statsTop;
    auto stat = [&](const char* label, const char* fmt, auto v, Rgb c) {
        // 最長標籤 13 字（QUAVER RATING）+ 2 格間隔，數值再長（QR 可到 60+）也不貼字
        std::snprintf(buf, sizeof(buf), "%-15s", label);
        canvas.putText(lx, ly, buf, kGray);
        std::snprintf(buf, sizeof(buf), fmt, v);
        canvas.putText(lx + 15, ly++, buf, c);
    };
    stat("ACCURACY", "%.2f%%", d.accuracy, kWhite);
    stat("SCORE", "%d", d.score, kWhite);
    stat("MAX COMBO", "%d", d.maxCombo, kGold);
    stat("QUAVER DIFF", "%.2f", d.rating.quaverDiff, kWhite);
    if (d.hasRating) stat("QUAVER RATING", "%.2f", d.rating.quaverRating, kPurple);
    else stat("QUAVER RATING", "%s", "-", kGray);
    stat("OSU STAR", "%.2f\xE2\x98\x85", d.rating.osuStar, kWhite);
    if (d.hasRating) stat("OSU PP", "%.2f", d.rating.osuPP, kGold);
    else stat("OSU PP", "%s", "-", kGray);

    // 右欄：各判定等級次數（依判定著色）
    const Judgment tiers[] = {Judgment::Perfect, Judgment::Great, Judgment::Good,
                              Judgment::Bad, Judgment::Miss};
    const int rx = std::min(cols - 14, cx + 4);
    int ry = statsTop;
    for (int t = 0; t < 5; ++t) {
        std::snprintf(buf, sizeof(buf), "%-8s %d", judgeName(tiers[t]), d.counts[t]);
        canvas.putText(rx, ry++, buf, judgeRgb(tiers[t]));
    }

    // 誤差直方圖（對齊 GUI）：41 bin 以 0ms 為中心，中央藍、中距金、兩端紅；
    // 空間不足（圖 + 下方 4 列文字排不下）時略過，mean 行仍照常顯示。
    const int histTop = statsTop + 8;
    const bool fitHist = rows - histTop >= 8 && cols >= 50 && d.errSamples > 0;
    int afterHist = histTop;
    if (fitHist) {
        const auto& hist = d.hist;
        int peak = 1;
        for (int v : hist) peak = std::max(peak, v);
        const int histRows = std::min(5, rows - histTop - 5);
        const int gw = std::min(cols - 16, 61);  // 圖寬（格）
        const int gx = (cols - gw) / 2;
        const int gBottom = (histTop + histRows) * 8 - 1;  // 圖底像素（含）
        const int gh = histRows * 8;
        canvas.fillRect(gx + gw / 2, gBottom - gh + 1, gx + gw / 2, gBottom,
                        {70, 70, 80});  // 0ms 中線
        constexpr int bins = PlaySession::kHistBins;
        for (int i = 0; i < bins; ++i) {
            if (hist[i] == 0) continue;
            const int x0 = gx + i * gw / bins;
            const int x1 = gx + (i + 1) * gw / bins - 1;
            const int h =
                std::max(1, static_cast<int>(std::lround(static_cast<double>(hist[i]) / peak * gh)));
            const double off = std::abs(i - bins / 2) / (bins / 2.0);
            const Rgb c = off < 0.35 ? kSky : (off < 0.7 ? kGold : Rgb{230, 41, 55});
            canvas.fillRect(x0, gBottom - h + 1, x1, gBottom, c);
        }
        const int labelRow = histTop + histRows;
        canvas.putText(gx, labelRow, "early", kGray);
        canvas.putText(gx + gw - 4, labelRow, "late", kGray);
        canvas.putText(cx - 6, labelRow, "timing error", kGray);
        afterHist = labelRow + 1;
    }
    if (d.errSamples > 0) {
        std::snprintf(buf, sizeof(buf), "mean %+.1fms  suggested offset %+dms", d.meanErrMs,
                      d.suggestedOffsetMs);
        canvas.putText(cx - (int)std::strlen(buf) / 2, afterHist++, buf, kGold);
    }
    ++afterHist;
    if (!d.footer.empty()) {
        if (d.footerHighlight)  // 破紀錄：金字 + 暗金底條（選單高亮手法）
            canvas.fillRectBg(cx - 8, afterHist, cx + 7, afterHist, {60, 48, 16});
        canvas.putText(cx - (int)d.footer.size() / 2, afterHist, d.footer, d.footerColor);
    }
    canvas.putText(cx - 10, rows - 1, "enter / esc to return", kGray);
}

void viewResult(Terminal& term, const Entry& entry, const ScoreRecord& rec) {
    const Beatmap map = applyRules(loadBeatmap(entry.path), rec.group);

    ResultScreenData rd;
    rd.title = map.title.empty() ? entry.label : map.title;
    rd.grade = rec.grade;
    rd.mods = groupLabel(rec.group) + (rec.mods.empty() ? "" : " " + rec.mods);
    rd.accuracy = rec.accuracy;
    rd.score = rec.score;
    rd.maxCombo = rec.maxCombo;
    rd.rating = makeRating(quaverDifficulty(map, rec.group.rate),
                           osuStarRating(map.notes, map.keyCount, rec.group.rate), rec.quaverCounts,
                           rec.osuCounts);
    rd.hasRating = rec.hasRating();
    rd.counts = rec.counts;
    rd.hist = rec.hist;
    rd.errSamples = rec.errSamples;
    rd.meanErrMs = rec.meanErrMs;
    rd.suggestedOffsetMs = rec.audioOffsetMs - (int)std::lround(rec.meanErrMs);
    if (!rec.hasRating()) {  // 舊存檔缺判定明細：提示重打以取得完整統計
        rd.footer = "old record - replay for full stats";
        rd.footerColor = kGray;
    }

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll())
            if (e.type == KeyEvent::Press &&
                (e.code == 13 || e.code == 32 || e.code == 27 || e.code == 'q' || e.code == 3))
                return;
        canvas.clear();
        drawResultScreen(canvas, term.cols(), term.rows(), rd);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
