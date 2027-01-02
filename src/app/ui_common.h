#ifndef APP_UI_COMMON_H
#define APP_UI_COMMON_H

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "play.h"
#include "settings.h"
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

// 只包覆結算兩欄數值的黑面板，避免遮住整張背景與中央軌道。
struct ResultPanelArea {
    int x, y, w, h;
};
ResultPanelArea resultPanelArea(int cols, int rows);

inline constexpr double kBaseApproachMs = 550.0;
inline constexpr auto kFramePeriod = std::chrono::microseconds(1000000 / 500);  // 目標 500fps（螢幕上限）
inline constexpr auto kMenuPeriod = std::chrono::milliseconds(8);  // 選單／預覽 125fps

Rgb diffRgb(double diff);                 // Quaver 難度值的配色階

// 軌道配色：外側起交替使用 a / b，奇數鍵的正中央用 center
struct Theme {
    const char* name;
    Rgb a, b, center;
};
int themeCount();
const char* themeName(int index);
void applyTheme(const Settings& settings);  // 設定變更後呼叫
Rgb laneColor(int col, int keyCount);
// 軌道寬度（格）與判定線所在列，依終端尺寸與設定計算
int laneCellsFor(int cols, int keyCount, const Settings& settings);
int judgeRowFor(int rows, const Settings& settings);

Rgb judgeRgb(Judgment j);
Rgb gradeRgb(const char* g);
Rgb fadeToBg(Rgb c, float a);             // 往背景色縮淡（a=1 原色，a=0 背景）

// 以色塊字元畫出放大文字（數字 + 評級字母）：cx 為水平中心（格），cyPx 為垂直中心
// （像素）。每個字形點放大為 nx 格寬 × ny 像素高（ny=8＝一格高）。
void drawBigText(PixelCanvas& canvas, std::string s, int cx, int cyPx, Rgb color, int nx = 2,
                 int ny = 8);
void drawBigDigits(PixelCanvas& canvas, int value, int cx, int cyPx, Rgb color, int nx = 2,
                   int ny = 8);

// 畫在文字層的大字：蓋過色塊與先前的文字。左上角為第 x 格、第 y 列；
// scale 2 與 combo 大字同尺寸（高 5 列），scale 1 為一半（高 3 列）
void drawBigLabel(PixelCanvas& canvas, const std::string& s, int x, int y, Rgb color, int scale);
int bigLabelWidth(const std::string& s, int scale);

// 一列高的迷你折線（▁▂▃▄▅▆▇█），高度以輸入的最小～最大值為範圍
std::string sparkline(const std::vector<double>& values);

int normKey(int k);  // 大寫字母轉小寫
int laneOf(int code, const int* keys, int keyCount);  // 按鍵對應的軌道，無則 -1

#endif
