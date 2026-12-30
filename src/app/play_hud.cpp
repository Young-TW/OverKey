#include "play_hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

constexpr double kErrMarkFade = 2.0;  // 刻度停留漸淡秒數

}  // namespace

PlayLayout::PlayLayout(int cols, int rows, int keys, const Settings& settings)
    : keyCount(keys),
      laneCells(laneCellsFor(cols, keys, settings)),
      playCells(laneCells * keys),
      originCol((cols - playCells) / 2),
      judgeRow(judgeRowFor(rows, settings)),
      judgePxY(judgeRow * 8) {}

void drawErrorMeter(PixelCanvas& canvas, const std::deque<ErrMark>& marks,
                    Clock::time_point frameNow, const PlayLayout& layout, double windowScale) {
    const double windowMs = PlaySession::kWindowMs.back() * windowScale;
    const int cols = canvas.cols();
    const int pxH = canvas.pxH();
    const int originCol = layout.originCol, playCells = layout.playCells;
    const int margin = cols - (originCol + playCells);  // 右側留白格數
    if (margin < 1) return;
    const int barCx = originCol + playCells + margin / 2;
    const bool wide = margin >= 4;  // 夠寬才有伸出刻度、平均槓與早/晚標籤
    const int cy = pxH / 2;
    const int halfH = pxH / 2 - 8;
    if (halfH <= 8) return;  // 終端機太矮就不畫
    const double pxPerMs = halfH / windowMs;

    // 判定視窗分段：由中心向外 Perfect→Bad，上下鏡像
    double prevEdge = 0.0;
    for (std::size_t i = 0; i < PlaySession::kWindowMs.size(); ++i) {
        const double edgeMs = PlaySession::kWindowMs[i] * windowScale;
        const Judgment tier = static_cast<Judgment>(static_cast<int>(Judgment::Perfect) + i);
        const int yEdge = (int)std::lround(edgeMs * pxPerMs);
        const int yPrev = (int)std::lround(prevEdge * pxPerMs);
        const Rgb c = fadeToBg(judgeRgb(tier), 0.45f);  // 分段帶：淡色
        canvas.fillRect(barCx, cy - yEdge, barCx, cy - yPrev - 1, c);   // 上（early）
        canvas.fillRect(barCx, cy + yPrev + 1, barCx, cy + yEdge, c);   // 下（late）
        // 分段邊界刻度
        canvas.fillRect(barCx - (wide ? 1 : 0), cy - yEdge, barCx + (wide ? 1 : 0),
                        cy - yEdge, kGray);
        canvas.fillRect(barCx - (wide ? 1 : 0), cy + yEdge, barCx + (wide ? 1 : 0),
                        cy + yEdge, kGray);
        prevEdge = edgeMs;
    }
    // 0ms 中線
    canvas.fillRect(barCx - (wide ? 1 : 0), cy, barCx + (wide ? 1 : 0), cy, kWhite);

    // 命中刻度：依有號誤差定位，依判定著色，隨時間漸淡
    double visSum = 0.0;
    int visN = 0;
    for (const ErrMark& m : marks) {
        const double dt = std::chrono::duration<double>(frameNow - m.t).count();
        if (dt < 0.0 || dt >= kErrMarkFade) continue;
        const float a = static_cast<float>(1.0 - dt / kErrMarkFade);
        const double e = std::clamp(m.errMs, -windowMs, windowMs);
        const int y = cy + (int)std::lround(e * pxPerMs);
        canvas.fillRect(barCx - (wide ? 1 : 0), y - 1, barCx + (wide ? 1 : 0), y,
                        fadeToBg(judgeRgb(m.j), a));
        visSum += m.errMs;
        ++visN;
    }
    // 近期平均誤差（左側白短槓；不伸進軌道）
    if (wide && visN > 0) {
        const double mean = std::clamp(visSum / visN, -windowMs, windowMs);
        const int y = cy + (int)std::lround(mean * pxPerMs);
        const int dashCol = std::max(barCx - 3, originCol + playCells);
        canvas.fillRect(dashCol, y, dashCol, y, kWhite);
    }
    // 早/晚標籤（5 格寬，barCx-2 起算）
    if (wide) {
        canvas.putText(barCx - 2, (cy - halfH) / 8 - 1, "early", kGray);
        canvas.putText(barCx - 2, (cy + halfH) / 8 + 1, "late", kGray);
    }
}

void drawHealthBar(PixelCanvas& canvas, const PlayLayout& layout, double health) {
    const double h = health / 100.0;
    const Rgb c = h > 0.5 ? judgeRgb(Judgment::Great)
                          : (h > 0.25 ? kGold : judgeRgb(Judgment::Miss));
    const int x = layout.originCol - 2, bottom = layout.judgePxY;
    canvas.fillRect(x, 0, x, bottom, kScrollTrack);
    if (h > 0.0) canvas.fillRect(x, bottom - (int)std::lround(h * bottom), x, bottom, c);
}

void drawLaneKeys(PixelCanvas& canvas, const PlayLayout& layout, const int* laneKeys,
                  const std::array<bool, kMaxKeys>& held) {
    for (int c = 0; c < layout.keyCount; ++c) {
        const std::string k =
            laneKeys[c] == 32 ? "SP" : std::string(1, (char)normKey(laneKeys[c]));
        const int x = layout.originCol + c * layout.laneCells, y = layout.judgeRow + 1;
        if (held[c]) canvas.fillRectBg(x, y, x + layout.laneCells - 1, y, laneColor(c, layout.keyCount));
        canvas.putText(x + layout.laneCells / 2, y, k, held[c] ? Rgb{0, 0, 0} : kGray);
    }
}

void drawReplayStatus(PixelCanvas& canvas, int x, int y, double timeMs, double endMs,
                      double speed, bool paused) {
    const int now = static_cast<int>(std::max(0.0, timeMs) / 1000.0);
    const int end = static_cast<int>(endMs / 1000.0);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%d:%02d / %d:%02d  %gx%s", now / 60, now % 60, end / 60,
                  end % 60, speed, paused ? "  PAUSED" : "");
    canvas.putText(x, y, buf, kWhite);
    canvas.putText(x, y + 1, "space pause", kGray);
    canvas.putText(x, y + 2, "\u2190 \u2192 5s  h l 30s", kGray);
    canvas.putText(x, y + 3, "\u2191 \u2193 speed", kGray);
}

void drawPauseMenu(PixelCanvas& canvas, int selected) {
    const std::string lines[] = {"PAUSED", "RESUME", "RETRY", "QUIT"};
    constexpr int kLines = 4;
    const std::string marker = ">";
    // 與 combo 同尺寸；視窗放不下時縮成一半
    const auto pitch = [](int scale) { return scale == 2 ? 6 : 4; };  // 字高 + 1 列間隔
    const int fullWidth = bigLabelWidth(marker + lines[1], 2);
    const int scale = canvas.cols() >= fullWidth && canvas.rows() >= kLines * pitch(2) ? 2 : 1;
    const int left = (canvas.cols() - bigLabelWidth(lines[0], scale)) / 2;
    const int top = std::max(0, (canvas.rows() - kLines * pitch(scale) + 1) / 2);
    for (int i = 0; i < kLines; ++i) {
        const int y = top + i * pitch(scale);
        const bool sel = i == selected + 1;
        // 清空字後方，筆畫縫隙才不會露出 HUD 與色塊音符
        const int boxLeft = left - (sel ? 4 * scale : 0) - 1;
        const int boxWidth = left + bigLabelWidth(lines[i], scale) + 1 - boxLeft;
        for (int row = 0; row < pitch(scale) - 1; ++row)
            canvas.putText(boxLeft, y + row, std::string(static_cast<std::size_t>(boxWidth), ' '),
                           kGray);
        if (sel) drawBigLabel(canvas, marker, left - 4 * scale, y, kGold, scale);
        drawBigLabel(canvas, lines[i], left, y, i == 0 ? kWhite : (sel ? kGold : kGray), scale);
    }
}
