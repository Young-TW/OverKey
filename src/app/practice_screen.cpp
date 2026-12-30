#include "practice_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;

namespace {

std::string timeLabel(double ms) {
    char buf[24];
    const int tenths = static_cast<int>(std::lround(ms / 100.0));
    std::snprintf(buf, sizeof(buf), "%d:%02d.%d", tenths / 600, tenths / 10 % 60, tenths % 10);
    return buf;
}

}  // namespace

bool runPracticeSetup(Terminal& term, const Entry& entry, Mods& mods, Practice& practice) {
    PracticeRange& range = practice.range;
    const Beatmap map = loadBeatmap(entry.path);
    if (map.notes.empty()) return false;
    const double endMs = std::max(PracticeRange::kMinLengthMs, mapEndMs(map));
    if (range.toMs <= 0.0) range = densestRange(map);

    bool editEnd = false;
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 3) return false;
            if (e.type == KeyEvent::Press && (e.code == 13 || e.code == 32)) return true;
            if (e.code == kKeyUp || e.code == kKeyDown || e.code == 9) editEnd = !editEnd;
            if (e.code == '-') mods.stepRate(-1);
            if (e.code == '=' || e.code == '+') mods.stepRate(1);
            if (e.code == 't') practice.stepTarget(1);
            if (e.code == 'g') practice.stepTarget(-1);
            double delta = 0.0;
            if (e.code == kKeyLeft) delta = -500.0;
            if (e.code == kKeyRight) delta = 500.0;
            if (e.code == 'h') delta = -5000.0;
            if (e.code == 'l') delta = 5000.0;
            if (delta == 0.0) continue;
            if (editEnd) range.moveTo(delta, endMs);
            else range.moveFrom(delta);
        }

        canvas.clear();
        canvas.putText(2, 1, "PRACTICE", kGold);
        canvas.putText(12, 1, strutil::ellipsizeDisplay(entry.label, term.cols() - 14), kWhite);
        canvas.putText(2, 2,
                       "up/down start or end   left/right 0.5s   h/l 5s   -/= rate   t/g target   enter play   "
                       "esc back",
                       kGray);

        // 全曲密度圖；選取段落以亮色顯示
        const int gx = 2, gw = std::max(10, term.cols() - 4);
        const int top = 5, chartRows = std::clamp(term.rows() / 3, 3, 10);
        std::vector<int> density(static_cast<std::size_t>(gw), 0);
        auto columnOf = [&](double ms) {
            return std::clamp(static_cast<int>(ms / endMs * (gw - 1)), 0, gw - 1);
        };
        for (const ManiaNote& n : map.notes) ++density[static_cast<std::size_t>(columnOf(n.startTime))];
        const int peak = std::max(1, *std::max_element(density.begin(), density.end()));
        const int bottom = (top + chartRows) * 8 - 1;
        const int from = columnOf(range.fromMs), to = columnOf(range.toMs);
        for (int i = 0; i < gw; ++i) {
            const int h = density[static_cast<std::size_t>(i)] * (chartRows * 8 - 1) / peak;
            const bool inside = i >= from && i <= to;
            canvas.fillRect(gx + i, bottom - h, gx + i, bottom, inside ? kSky : kScrollTrack);
        }
        canvas.putText(gx + from, top + chartRows, "A", editEnd ? kGray : kGold);
        canvas.putText(gx + to, top + chartRows, "B", editEnd ? kGold : kGray);

        const int y = top + chartRows + 2;
        const int notes = static_cast<int>(clipToRange(map, range).notes.size());
        const double seconds = (range.toMs - range.fromMs) / 1000.0;
        char buf[96];
        canvas.putText(4, y, (editEnd ? "  Start   " : "> Start   ") + timeLabel(range.fromMs),
                       editEnd ? kGray : kWhite);
        canvas.putText(4, y + 1, (editEnd ? "> End     " : "  End     ") + timeLabel(range.toMs),
                       editEnd ? kWhite : kGray);
        std::snprintf(buf, sizeof(buf), "  Rate    %.2fx", mods.rate());
        canvas.putText(4, y + 2, buf, mods.rateChanged() ? kGold : kGray);
        if (practice.targetAccuracy > 0.0)
            std::snprintf(buf, sizeof(buf), "  Target  %.0f%%, then +0.05x", practice.targetAccuracy);
        else
            std::snprintf(buf, sizeof(buf), "  Target  off (speed up after a good loop)");
        canvas.putText(4, y + 3, buf, practice.targetAccuracy > 0.0 ? kGold : kGray);
        std::snprintf(buf, sizeof(buf), "  %d notes in %.1fs  (%.1f per second)", notes,
                      seconds / mods.rate(), notes / seconds * mods.rate());
        canvas.putText(4, y + 5, buf, kGray);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
