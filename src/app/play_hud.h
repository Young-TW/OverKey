#ifndef APP_PLAY_HUD_H
#define APP_PLAY_HUD_H

#include <array>
#include <deque>

#include "mods.h"
#include "play.h"
#include "ui_common.h"

// 遊玩畫面的版面（依終端尺寸計算）。水平單位＝格，垂直單位＝像素(rows*8)
struct PlayLayout {
    int keyCount, laneCells, playCells, originCol, judgeRow, judgePxY;
    PlayLayout(int cols, int rows, int keys, const Settings& settings);
};

// 命中誤差條上的一個刻度
struct ErrMark {
    double errMs;  // >0 = 偏晚按
    Judgment j;
    Clock::time_point t;
};
inline constexpr std::size_t kMaxErrMarks = 24;  // 同時保留的命中刻度上限

// osu 風垂直命中誤差條（譜面右側，上 = 早 / 下 = 晚）：中線 0ms，
// 判定視窗分段著色，每次命中留下漸淡刻度，左側白短槓為近期平均誤差。
void drawErrorMeter(PixelCanvas& canvas, const std::deque<ErrMark>& marks,
                    Clock::time_point frameNow, const PlayLayout& layout, double windowScale);

// 血量條：軌道左側，由下往上
void drawHealthBar(PixelCanvas& canvas, const PlayLayout& layout, double health);

// held：各軌是否按住，按住的鍵位以亮底顯示（重播用）
void drawLaneKeys(PixelCanvas& canvas, const PlayLayout& layout, const int* laneKeys,
                  const std::array<bool, kMaxKeys>& held);

// 重播的播放進度與操作說明；左上角為第 (x, y) 格
void drawReplayStatus(PixelCanvas& canvas, int x, int y, double timeMs, double endMs,
                      double speed, bool paused);

// 疊在凍結畫面上的暫停選單；selected 為 0 Resume / 1 Retry / 2 Quit
void drawPauseMenu(PixelCanvas& canvas, int selected);

#endif
