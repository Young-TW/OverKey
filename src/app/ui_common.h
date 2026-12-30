#ifndef APP_UI_COMMON_H
#define APP_UI_COMMON_H

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "play.h"
#include "tui.h"

// 各畫面共用的配色、大字與按鍵工具

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using tui::KeyEvent;
using tui::PixelCanvas;
using tui::Rgb;
using tui::Terminal;

inline constexpr Rgb kWhite{235, 235, 235};
inline constexpr Rgb kGray{130, 130, 130};
inline constexpr Rgb kGold{255, 203, 0};
inline constexpr Rgb kSky{102, 191, 255};
inline constexpr Rgb kPurple{200, 122, 255};  // 同 raylib PURPLE，HUD Quaver rating 用
inline constexpr Rgb kComboDim{70, 70, 80};   // 軌道中央大字 combo 的暗灰藍
inline constexpr Rgb kSelBg{70, 55, 80};      // 選單選取列背景（同 GUI 高亮色系）
inline constexpr Rgb kRule{52, 44, 64};       // 群組標頭延伸細線
inline constexpr Rgb kScrollTrack{48, 48, 58};
inline constexpr Rgb kScrollThumb{150, 150, 170};

inline constexpr double kBaseApproachMs = 550.0;
inline constexpr auto kFramePeriod = std::chrono::microseconds(1000000 / 500);  // 目標 500fps（螢幕上限）
inline constexpr auto kMenuPeriod = std::chrono::milliseconds(8);  // 選單／預覽 125fps

inline constexpr float kRateMin = 0.5f;
inline constexpr float kRateMax = 2.0f;
inline constexpr float kRateStep = 0.05f;

// rate 是否偏離 1.0x（用容差，避免 0.05f 累積誤差誤判 1.00x 為 mod）
bool rateModded(float r);

Rgb diffRgb(double diff);                 // Quaver 難度值的配色階
Rgb laneColor(int col, int keyCount);     // 奇數鍵正中央為金色，其餘藍/白交替
Rgb judgeRgb(Judgment j);
Rgb gradeRgb(const char* g);
Rgb fadeToBg(Rgb c, float a);             // 往背景色縮淡（a=1 原色，a=0 背景）

// 以色塊字元畫出放大文字（數字 + 評級字母）：cx 為水平中心（格），cyPx 為垂直中心
// （像素）。每個字形點放大為 nx 格寬 × ny 像素高（ny=8＝一格高）。
void drawBigText(PixelCanvas& canvas, std::string s, int cx, int cyPx, Rgb color, int nx = 2,
                 int ny = 8);
void drawBigDigits(PixelCanvas& canvas, int value, int cx, int cyPx, Rgb color, int nx = 2,
                   int ny = 8);

// 一列高的迷你折線（▁▂▃▄▅▆▇█），高度以輸入的最小～最大值為範圍
std::string sparkline(const std::vector<double>& values);

int normKey(int k);  // 大寫字母轉小寫
int laneOf(int code, const int* keys, int keyCount);  // 按鍵對應的軌道，無則 -1

#endif
