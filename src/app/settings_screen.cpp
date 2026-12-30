#include "settings_screen.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using tui::kKeyDown;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;

namespace {

constexpr const char* kThemeLabel = "Theme";

std::string keyLabel(int code) {
    if (code == 32) return "SPACE";
    if (code >= 33 && code <= 126) return std::string(1, (char)code);
    return "#" + std::to_string(code);
}

// 色相旋轉 degrees 度；接近無彩度的顏色先補上飽和度，否則轉了看不出變化
int rotateHue(int rgb, double degrees) {
    const double r = (rgb >> 16 & 255) / 255.0, g = (rgb >> 8 & 255) / 255.0, b = (rgb & 255) / 255.0;
    const double hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo;
    double h = 0.0;
    if (d > 0.0) {
        if (hi == r) h = 60.0 * (g - b) / d;
        else if (hi == g) h = 60.0 * (b - r) / d + 120.0;
        else h = 60.0 * (r - g) / d + 240.0;
    }
    const double v = std::max(hi, 0.3);
    const double s = std::max(hi > 0.0 ? d / hi : 0.0, 0.4);
    h = std::fmod(h + degrees + 360.0, 360.0);
    auto channel = [&](double n) {
        const double k = std::fmod(n + h / 60.0, 6.0);
        return (int)std::lround(255.0 * (v - v * s * std::clamp(std::min(k, 4.0 - k), 0.0, 1.0)));
    };
    return channel(5) << 16 | channel(3) << 8 | channel(1);
}

// 字母鍵改存大寫，與 GUI（raylib keycode）一致
int toStoredKey(int kittyCode) {
    return (kittyCode >= 'a' && kittyCode <= 'z') ? kittyCode - 32 : kittyCode;
}

}  // namespace

void runSettings(Terminal& term, Settings& settings, std::optional<int> suggestedOffset) {
    struct Item {
        const char* label;
        std::function<std::string()> value;
        std::function<void(int)> adjust;  // -1 / +1
        int* color = nullptr;  // 顏色欄位：enter 可直接輸入 RRGGBB
    };
    auto text = [](const char* format, auto v) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), format, v);
        return std::string(buf);
    };
    auto step = [](auto& field, auto delta, auto lo, auto hi) {
        field = std::clamp(field + delta, lo, hi);
    };
    Settings& s = settings;
    auto colorItem = [&](const char* label, std::size_t index) {
        return Item{label, [&s, text, index] { return text("%06X", s.customColors[index]); },
                    [&s, index](int d) {
                        s.theme = themeCount() - 1;  // 調色即切換到自訂配色
                        s.customColors[index] = rotateHue(s.customColors[index], d * 10.0);
                        applyTheme(s);
                    },
                    &s.customColors[index]};
    };
    const std::vector<Item> items = {
        {"Audio offset", [&] { return text("%+d ms", s.audioOffsetMs); },
         [&](int d) { step(s.audioOffsetMs, d * 5, -300, 300); }},
        {"Auto audio offset",
         [&] {
             std::string v = s.autoOffset ? "ON" : "OFF";
             v += suggestedOffset ? text("   recent plays suggest %+d ms", *suggestedOffset)
                                  : "   needs 3 recent plays";
             return v;
         },
         [&](int) {
             s.autoOffset = !s.autoOffset;
             if (s.autoOffset && suggestedOffset) s.audioOffsetMs = *suggestedOffset;
         }},
        {"Visual offset", [&] { return text("%+d ms", s.visualOffsetMs); },
         [&](int d) { step(s.visualOffsetMs, d * 5, -300, 300); }},
        {"Scroll speed", [&] { return text("%.1fx", s.scrollSpeed); },
         [&](int d) { step(s.scrollSpeed, d * 0.1f, 0.5f, 4.0f); }},
        {"Music volume", [&] { return text("%d%%", (int)std::lround(s.musicVolume * 100)); },
         [&](int d) { step(s.musicVolume, d * 0.05f, 0.0f, 1.0f); }},
        {"Effect volume", [&] { return text("%d%%", (int)std::lround(s.effectVolume * 100)); },
         [&](int d) { step(s.effectVolume, d * 0.05f, 0.0f, 1.0f); }},
        {"Map hit sounds",
         [&] { return std::string(s.mapHitSounds ? "ON" : "OFF (one sound)"); },
         [&](int) { s.mapHitSounds = !s.mapHitSounds; }},
        {"Note height", [&] { return text("%.1fx", s.noteScale); },
         [&](int d) { step(s.noteScale, d * 0.1f, 0.5f, 3.0f); }},
        {"Note shape",
         [&] {
             const char* names[] = {"Bar", "Round", "Round (kitty*)"};
             return std::string(names[std::clamp(s.noteShape, 0, 2)]);
         },
         [&](int d) { s.noteShape = (s.noteShape + d + 3) % 3; }},
        {kThemeLabel, [&] { return std::string(themeName(s.theme)); },
         [&](int d) {
             s.theme = (std::min(s.theme, themeCount() - 1) + d + themeCount()) % themeCount();
             applyTheme(s);
         }},
        colorItem("  outer lanes", 0),
        colorItem("  alternate lanes", 1),
        colorItem("  center lane", 2),
        {"Max lane width", [&] { return text("%d", s.laneWidth); },
         [&](int d) { step(s.laneWidth, d, Settings::kLaneWidthMin, Settings::kLaneWidthMax); }},
        {"Judgment line", [&] { return text("%d rows up", s.judgeLineRow); },
         [&](int d) { step(s.judgeLineRow, d, Settings::kJudgeRowMin, Settings::kJudgeRowMax); }},
        {"Map scroll changes",
         [&] { return std::string(s.scrollVelocity ? "ON  (SV)" : "OFF (constant)"); },
         [&](int) { s.scrollVelocity = !s.scrollVelocity; }},
        {"Replay storage",
         [&] { return s.replayLimitMB > 0 ? text("%d MB", s.replayLimitMB) : "no limit"; },
         [&](int d) {
             constexpr int kLimits[] = {10, 50, 100, 200, 500, 1000, 0};
             constexpr int kCount = static_cast<int>(std::size(kLimits));
             const auto it = std::find(std::begin(kLimits), std::end(kLimits), s.replayLimitMB);
             const int at = it == std::end(kLimits) ? 3 : static_cast<int>(it - kLimits);
             s.replayLimitMB = kLimits[std::clamp(at + d, 0, kCount - 1)];
         }},
    };
    // 數值欄位之後是鍵位，每種鍵數一段
    struct KeyColumn {
        int keys;
        int* slots;
        int firstField;
    };
    const int itemCount = static_cast<int>(items.size());
    const KeyColumn columns[] = {{7, s.keys.data(), itemCount},
                                 {6, s.keys6.data(), itemCount + 7},
                                 {5, s.keys5.data(), itemCount + 13},
                                 {4, s.keys4.data(), itemCount + 18}};
    const int fields = itemCount + 22;
    auto keySlot = [&](int field) -> int* {
        for (const KeyColumn& c : columns)
            if (field >= c.firstField && field < c.firstField + c.keys)
                return c.slots + (field - c.firstField);
        return nullptr;
    };
    // 欄位在內容中的列（未捲動）
    auto rowOf = [&](int field) {
        for (const KeyColumn& c : columns)
            if (field >= c.firstField && field < c.firstField + c.keys)
                return itemCount + 2 + field - c.firstField;
        return field;
    };

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    int selected = 0;
    int rebinding = -1;
    bool typingColor = false;
    std::string hex;
    auto next = Clock::now();
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (rebinding >= 0) {
                if (e.code == 27) {
                    rebinding = -1;  // 取消
                } else if (e.code >= 32 && e.code <= 126) {  // 僅接受可列印鍵
                    if (int* slot = keySlot(rebinding)) *slot = toStoredKey(e.code);
                    rebinding = -1;
                }
                continue;
            }
            if (typingColor) {
                if (e.code == 27) typingColor = false;
                else if ((e.code == 127 || e.code == 8) && !hex.empty()) hex.pop_back();
                else if (e.code > 0 && e.code < 128 && std::isxdigit(e.code)) hex += (char)std::toupper(e.code);
                if (hex.size() == 6) {
                    s.theme = themeCount() - 1;
                    *items[static_cast<std::size_t>(selected)].color = std::stoi(hex, nullptr, 16);
                    applyTheme(s);
                    typingColor = false;
                }
                continue;
            }
            if (e.code == 27 || e.code == 'q' || e.code == 9) return;  // 存檔由呼叫端負責
            if (e.code == 'j' || e.code == kKeyDown) selected = (selected + 1) % fields;
            if (e.code == 'k' || e.code == kKeyUp) selected = (selected + fields - 1) % fields;
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            if (selected < itemCount) {
                const Item& item = items[static_cast<std::size_t>(selected)];
                if (dir != 0) item.adjust(dir);
                if (item.color != nullptr && e.code == 13) {
                    typingColor = true;
                    hex.clear();
                }
            } else if (e.code == 13 || e.code == 32) {
                rebinding = selected;
            }
        }

        // 視窗放不下時跟著選取項捲動
        constexpr int kTop = 3;
        const int visible = std::max(1, term.rows() - kTop - 3);
        const int contentRows = itemCount + 9;
        const int scroll = std::clamp(rowOf(selected) - visible / 2, 0,
                                      std::max(0, contentRows - visible));
        auto put = [&](int x, int row, const std::string& t, Rgb c) {
            if (row >= scroll && row < scroll + visible) canvas.putText(x, kTop + row - scroll, t, c);
        };

        canvas.clear();
        canvas.putText(2, 1, "SETTINGS", kGold);
        for (int i = 0; i < itemCount; ++i) {
            const Item& item = items[static_cast<std::size_t>(i)];
            const bool sel = i == selected;
            put(4, i, (sel ? "> " : "  ") + std::string(item.label), sel ? kWhite : kGray);
            put(28, i, sel && typingColor ? "#" + hex + "_" : item.value(), sel ? kGold : kWhite);
            if (item.color != nullptr)
                put(40, i, "\u2588\u2588\u2588\u2588\u2588", Rgb{static_cast<uint8_t>(*item.color >> 16),
                                             static_cast<uint8_t>(*item.color >> 8),
                                             static_cast<uint8_t>(*item.color)});
            if (item.label == kThemeLabel)  // 7K 配色預覽
                for (int c = 0; c < 7; ++c)
                    put(40 + c * 3, i, "\u2588\u2588", laneColor(c, 7));
        }
        for (int c = 0; c < static_cast<int>(std::size(columns)); ++c) {
            const KeyColumn& column = columns[c];
            const int x = 4 + c * 18;
            put(x, itemCount + 1, std::to_string(column.keys) + "K KEYBINDS", kGray);
            for (int i = 0; i < column.keys; ++i) {
                const int field = column.firstField + i;
                const bool sel = field == selected;
                put(x, rowOf(field), (sel ? "> " : "  ") + std::to_string(i + 1),
                    sel ? kWhite : kGray);
                put(x + 10, rowOf(field),
                    rebinding == field ? "press..." : keyLabel(column.slots[i]),
                    sel ? kGold : kWhite);
            }
        }
        canvas.putText(4, term.rows() - 2,
                       typingColor ? "type a color as RRGGBB   esc cancel"
                                   : "up/down field   left/right adjust   enter rebind or type a color   esc save",
                       kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}

void runModMenu(Terminal& term, Mods& mods) {
    struct Item {
        const char* name;
        const char* help;
        bool* flag;  // nullptr = 非開關項目
    };
    const Item items[] = {
        {"Rate", "song speed and pitch, 0.50x - 2.00x", nullptr},
        {"Mirror", "flip the lanes left to right", &mods.mirror},
        {"Random", "shuffle the lanes, different every play", &mods.random},
        {"No LN", "turn long notes into taps (ranked separately)", &mods.noLongNotes},
        {"Hidden", "notes vanish before the judgment line", &mods.hidden},
        {"Fail", "end the song when health runs out", &mods.failing},
        {"Judgment", "hit window size (ranked separately; pp and rating unaffected)", nullptr},
        {"LN release", "judge when you let go of long notes (ranked separately)",
         &mods.judgeReleases},
        {"Auto-play", "watch a perfect play, not recorded", &mods.autoPlay},
    };
    constexpr int kItems = static_cast<int>(std::size(items));
    constexpr int kJudgeItem = 6;
    constexpr const char* kJudgeNames[] = {"EASY", "NORMAL", "HARD"};

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    int selected = 0;
    auto next = Clock::now();
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());

        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 9 || e.code == 'm') return;
            if (e.code == kKeyDown || e.code == 'j') selected = (selected + 1) % kItems;
            if (e.code == kKeyUp || e.code == 'k') selected = (selected + kItems - 1) % kItems;
            if (e.code == 'a') mods.autoPlay = !mods.autoPlay;
            if (e.code == 'r') mods = Mods{};
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            bool* flag = items[selected].flag;
            if (selected == 0) mods.stepRate(dir);
            else if (selected == kJudgeItem)
                mods.judge = static_cast<JudgeLevel>(
                    std::clamp(static_cast<int>(mods.judge) + dir, 0, 2));
            else if (dir != 0 || e.code == 13 || e.code == 32) *flag = !*flag;
        }

        canvas.clear();
        canvas.putText(2, 1, "MODS", kGold);
        for (int i = 0; i < kItems; ++i) {
            const Item& it = items[i];
            const int y = 3 + i;
            char value[16];
            if (it.flag) std::snprintf(value, sizeof(value), "%s", *it.flag ? "ON" : "OFF");
            else if (i == kJudgeItem)
                std::snprintf(value, sizeof(value), "%s", kJudgeNames[static_cast<int>(mods.judge)]);
            else std::snprintf(value, sizeof(value), "%.2fx", mods.rate());
            const bool on = it.flag ? *it.flag
                                    : (i == kJudgeItem ? mods.judge != JudgeLevel::Normal
                                                       : mods.rateChanged());
            const bool sel = i == selected;
            canvas.putText(4, y, (sel ? "> " : "  ") + std::string(it.name), sel ? kWhite : kGray);
            canvas.putText(20, y, value, on ? kGold : (sel ? kWhite : kGray));
            canvas.putText(28, y, it.help, kGray);
        }
        canvas.putText(4, 4 + kItems,
                       "up/down select   left/right/enter change   a auto   r reset all   esc back",
                       kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}
