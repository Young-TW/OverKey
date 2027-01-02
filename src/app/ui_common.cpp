#include "ui_common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace {

// 大數字點陣字型（3x5）：經 pixel layer 放大輸出即呈現色塊字元效果
constexpr uint8_t kDigitFont[10][5] = {
    {0b111, 0b101, 0b101, 0b101, 0b111},  // 0
    {0b010, 0b110, 0b010, 0b010, 0b111},  // 1
    {0b111, 0b001, 0b111, 0b100, 0b111},  // 2
    {0b111, 0b001, 0b111, 0b001, 0b111},  // 3
    {0b101, 0b101, 0b111, 0b001, 0b001},  // 4
    {0b111, 0b100, 0b111, 0b001, 0b111},  // 5
    {0b111, 0b100, 0b111, 0b101, 0b111},  // 6
    {0b111, 0b001, 0b010, 0b010, 0b010},  // 7
    {0b111, 0b101, 0b111, 0b101, 0b111},  // 8
    {0b111, 0b101, 0b111, 0b001, 0b111},  // 9
};

// 大字母點陣（3x5）：結算評級與暫停選單用，只收錄用得到的字
constexpr uint8_t kLetterFont[][5] = {
    {0b111, 0b100, 0b111, 0b001, 0b111},  // S
    {0b010, 0b101, 0b111, 0b101, 0b101},  // A
    {0b110, 0b101, 0b110, 0b101, 0b110},  // B
    {0b011, 0b100, 0b100, 0b100, 0b011},  // C
    {0b110, 0b101, 0b101, 0b101, 0b110},  // D
    {0b111, 0b100, 0b111, 0b100, 0b100},  // F
    {0b111, 0b100, 0b111, 0b100, 0b111},  // E
    {0b111, 0b010, 0b010, 0b010, 0b111},  // I
    {0b101, 0b111, 0b111, 0b101, 0b101},  // M
    {0b111, 0b101, 0b111, 0b100, 0b100},  // P
    {0b111, 0b101, 0b101, 0b111, 0b001},  // Q
    {0b110, 0b101, 0b110, 0b101, 0b101},  // R
    {0b111, 0b010, 0b010, 0b010, 0b010},  // T
    {0b101, 0b101, 0b101, 0b101, 0b111},  // U
    {0b101, 0b101, 0b010, 0b010, 0b010},  // Y
    {0b100, 0b010, 0b001, 0b010, 0b100},  // >
};

const uint8_t* bigGlyphOf(char c) {
    if (c >= '0' && c <= '9') return kDigitFont[c - '0'];
    switch (c) {
        case 'S': return kLetterFont[0];
        case 'A': return kLetterFont[1];
        case 'B': return kLetterFont[2];
        case 'C': return kLetterFont[3];
        case 'D': return kLetterFont[4];
        case 'F': return kLetterFont[5];
        case 'E': return kLetterFont[6];
        case 'I': return kLetterFont[7];
        case 'M': return kLetterFont[8];
        case 'P': return kLetterFont[9];
        case 'Q': return kLetterFont[10];
        case 'R': return kLetterFont[11];
        case 'T': return kLetterFont[12];
        case 'U': return kLetterFont[13];
        case 'Y': return kLetterFont[14];
        case '>': return kLetterFont[15];
        default: return nullptr;
    }
}

constexpr Theme kThemes[] = {
    {"Classic", kSky, kWhite, kGold},
    {"Ocean", {64, 224, 208}, {70, 130, 220}, {235, 235, 235}},
    {"Sakura", {255, 150, 190}, {250, 225, 235}, {190, 110, 220}},
    {"Forest", {120, 200, 90}, {225, 235, 190}, {235, 150, 60}},
    {"Mono", {200, 200, 200}, {140, 140, 140}, {240, 240, 240}},
    {"Custom", kSky, kWhite, kGold},  // 顏色取自設定檔的 customColors
};
Theme g_theme = kThemes[0];

}  // namespace

// Quaver 難度值的配色階（藍→綠→黃→橘→紅→紫，對應約 0–25+ 的 rating 帶）
Rgb diffRgb(double diff) {
    if (diff < 5.0) return {102, 191, 255};
    if (diff < 10.0) return {0, 228, 48};
    if (diff < 15.0) return {255, 203, 0};
    if (diff < 20.0) return {255, 161, 0};
    if (diff < 25.0) return {230, 41, 55};
    return kPurple;
}

int themeCount() { return static_cast<int>(std::size(kThemes)); }

const char* themeName(int index) { return kThemes[std::clamp(index, 0, themeCount() - 1)].name; }

void applyTheme(const Settings& settings) {
    g_theme = kThemes[std::clamp(settings.theme, 0, themeCount() - 1)];
    if (settings.theme < themeCount() - 1) return;
    auto rgb = [](int hex) {
        return Rgb{static_cast<uint8_t>(hex >> 16), static_cast<uint8_t>(hex >> 8),
                   static_cast<uint8_t>(hex)};
    };
    g_theme.a = rgb(settings.customColors[0]);
    g_theme.b = rgb(settings.customColors[1]);
    g_theme.center = rgb(settings.customColors[2]);
}

Rgb laneColor(int col, int keyCount) {
    if (keyCount % 2 == 1 && col == keyCount / 2) return g_theme.center;
    return (col % 2 == 0) ? g_theme.a : g_theme.b;
}

int laneCellsFor(int cols, int keyCount, const Settings& settings) {
    return std::clamp((cols - 4) / keyCount, 2, settings.laneWidth);
}

int judgeRowFor(int rows, const Settings& settings) {
    return std::max(rows / 2, rows - settings.judgeLineRow);
}

ResultPanelArea resultPanelArea(int cols, int rows) {
    const int cx = cols / 2;
    const int statsTop = rows >= 20 ? 10 : 6;
    const int left = std::max(0, cx - 24);
    const int right = std::min(cols - 1, cx + 18);
    const int top = std::max(0, statsTop - 1);
    const int bottom = std::min(rows - 1, statsTop + 7);
    return {left, top, right - left + 1, bottom - top + 1};
}

Rgb judgeRgb(Judgment j) {
    switch (j) {
        case Judgment::Perfect: return {102, 191, 255};
        case Judgment::Great:   return {0, 228, 48};
        case Judgment::Good:    return {255, 203, 0};
        case Judgment::Bad:     return {255, 161, 0};
        case Judgment::Miss:    return {230, 41, 55};
        default:                return kGray;
    }
}

// 把顏色往背景色 18/24/30 縮淡（a=1 原色，a=0 背景）；命中閃光與誤差刻度共用公式
Rgb fadeToBg(Rgb c, float a) {
    return {static_cast<uint8_t>(18 + (c.r - 18) * a),
            static_cast<uint8_t>(24 + (c.g - 24) * a),
            static_cast<uint8_t>(30 + (c.b - 30) * a)};
}

void drawBigText(PixelCanvas& canvas, std::string s, int cx, int cyPx, Rgb color, int nx,
                 int ny) {
    if (s.size() > 6) s.resize(6);  // 避免超出版面
    const int glyphW = 3 * nx;
    const int gap = nx;
    const int totalW = (int)s.size() * (glyphW + gap) - gap;
    const int x0 = cx - totalW / 2;
    const int y0 = cyPx - (5 * ny) / 2;
    for (std::size_t d = 0; d < s.size(); ++d) {
        const uint8_t* glyph = bigGlyphOf(s[d]);
        if (!glyph) return;  // 非預期字元整個不畫（評級只會是 SABCD）
        const int dx = x0 + (int)d * (glyphW + gap);
        for (int row = 0; row < 5; ++row)
            for (int col = 0; col < 3; ++col)
                if (glyph[row] & (1 << (2 - col)))
                    canvas.fillRect(dx + col * nx, y0 + row * ny,
                                    dx + col * nx + nx - 1, y0 + row * ny + ny - 1,
                                    color);
    }
}

int bigLabelWidth(const std::string& s, int scale) {
    return (static_cast<int>(s.size()) * 4 - 1) * scale;
}

void drawBigLabel(PixelCanvas& canvas, const std::string& s, int x, int y, Rgb color, int scale) {
    for (const char ch : s) {
        const uint8_t* glyph = bigGlyphOf(ch);
        for (int half = 0; glyph != nullptr && half < 5 * scale; half += 2) {
            for (int col = 0; col < 3 * scale; ++col) {
                const int bit = 1 << (2 - col / scale);
                const bool top = (glyph[half / scale] & bit) != 0;
                const bool bottom =
                    half + 1 < 5 * scale && (glyph[(half + 1) / scale] & bit) != 0;
                if (!top && !bottom) continue;
                canvas.putText(x + col, y + half / 2,
                               top && bottom ? "\u2588" : (top ? "\u2580" : "\u2584"), color);
            }
        }
        x += 4 * scale;
    }
}

void drawBigDigits(PixelCanvas& canvas, int value, int cx, int cyPx, Rgb color, int nx,
                   int ny) {
    drawBigText(canvas, std::to_string(value), cx, cyPx, color, nx, ny);
}

// 評級配色（同 GUI）：SS/S 金、A 綠、D 紅、B/C 天藍
Rgb gradeRgb(const char* g) {
    if (g[0] == 'S') return kGold;
    if (g[0] == 'A') return {0, 228, 48};
    if (g[0] == 'D' || g[0] == 'F') return {230, 41, 55};
    return kSky;
}

std::string sparkline(const std::vector<double>& values) {
    if (values.empty()) return "";
    const auto [lo, hi] = std::minmax_element(values.begin(), values.end());
    std::string out;
    for (const double v : values) {
        const int level = *hi > *lo ? (int)std::lround((v - *lo) / (*hi - *lo) * 7.0) : 3;
        out += {'\xE2', '\x96', static_cast<char>(0x81 + level)};
    }
    return out;
}

int normKey(int k) { return (k >= 'A' && k <= 'Z') ? k + 32 : k; }

int laneOf(int code, const int* keys, int keyCount) {
    for (int c = 0; c < keyCount; ++c)
        if (normKey(keys[c]) == normKey(code)) return c;
    return -1;
}
