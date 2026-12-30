#include "settings_screen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

using tui::kKeyDown;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;

namespace {

std::string keyLabel(int code) {
    if (code == 32) return "SPACE";
    if (code >= 33 && code <= 126) return std::string(1, (char)code);
    return "#" + std::to_string(code);
}

// 字母鍵改存大寫，與 GUI（raylib keycode）一致
int toStoredKey(int kittyCode) {
    return (kittyCode >= 'a' && kittyCode <= 'z') ? kittyCode - 32 : kittyCode;
}

}  // namespace

void runSettings(Terminal& term, Settings& settings) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    // 前 7 項為數值欄位，之後每種鍵數一段（7K、6K、5K、4K）
    constexpr int kNumNumeric = 7;
    constexpr int kKeyCounts[] = {7, 6, 5, 4};
    constexpr int kNumKeyCols = 4;
    constexpr int kFieldBase[kNumKeyCols] = {kNumNumeric, kNumNumeric + 7,
                                             kNumNumeric + 7 + 6, kNumNumeric + 7 + 6 + 5};
    constexpr int kFields = kNumNumeric + 7 + 6 + 5 + 4;  // 29
    int selected = 0;
    int rebinding = -1;
    // 欄位索引 → 對應 keybind 槽（nullptr 表非鍵位欄位）
    auto keySlot = [&](int field) -> int* {
        for (int c = 0; c < kNumKeyCols; ++c) {
            if (field >= kFieldBase[c] && field < kFieldBase[c] + kKeyCounts[c]) {
                const int lane = field - kFieldBase[c];
                switch (kKeyCounts[c]) {
                    case 7: return &settings.keys[lane];
                    case 6: return &settings.keys6[lane];
                    case 5: return &settings.keys5[lane];
                    default: return &settings.keys4[lane];
                }
            }
        }
        return nullptr;
    };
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
            if (e.code == 27 || e.code == 'q' || e.code == 9) return;  // 存檔由呼叫端負責
            if (e.code == 'j' || e.code == kKeyDown) selected = (selected + 1) % kFields;
            if (e.code == 'k' || e.code == kKeyUp)
                selected = (selected + kFields - 1) % kFields;
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            if (selected == 0 && dir)
                settings.audioOffsetMs = std::clamp(settings.audioOffsetMs + dir * 5, -300, 300);
            else if (selected == 1 && dir)
                settings.visualOffsetMs = std::clamp(settings.visualOffsetMs + dir * 5, -300, 300);
            else if (selected == 2 && dir)
                settings.scrollSpeed = std::clamp(settings.scrollSpeed + dir * 0.1f, 0.5f, 4.0f);
            else if (selected == 3 && dir)
                settings.musicVolume = std::clamp(settings.musicVolume + dir * 0.05f, 0.0f, 1.0f);
            else if (selected == 4 && dir)
                settings.effectVolume = std::clamp(settings.effectVolume + dir * 0.05f, 0.0f, 1.0f);
            else if (selected == 5 && dir)
                settings.noteScale = std::clamp(settings.noteScale + dir * 0.1f, 0.5f, 3.0f);
            else if (selected == 6 && dir)
                settings.noteShape = (settings.noteShape + (dir > 0 ? 1 : 2)) % 3;
            else if (selected >= kNumNumeric && (e.code == 13 || e.code == 32))
                rebinding = selected;
        }

        canvas.clear();
        canvas.putText(2, 1, "SETTINGS", kGold);
        char buf[64];
        auto row = [&](int idx, const char* label, const std::string& val, int y) {
            const bool sel = (idx == selected);
            const Rgb lc = sel ? kWhite : kGray;
            canvas.putText(4, y, (sel ? "> " : "  ") + std::string(label), lc);
            canvas.putText(28, y, val, sel ? kGold : kWhite);
        };
        int y = 3;
        std::snprintf(buf, sizeof(buf), "%+d ms", settings.audioOffsetMs);
        row(0, "Audio offset", buf, y++);
        std::snprintf(buf, sizeof(buf), "%+d ms", settings.visualOffsetMs);
        row(1, "Visual offset", buf, y++);
        std::snprintf(buf, sizeof(buf), "%.1fx", settings.scrollSpeed);
        row(2, "Scroll speed", buf, y++);
        std::snprintf(buf, sizeof(buf), "%d%%", (int)(settings.musicVolume * 100));
        row(3, "Music volume", buf, y++);
        std::snprintf(buf, sizeof(buf), "%d%%", (int)(settings.effectVolume * 100));
        row(4, "Effect volume", buf, y++);
        std::snprintf(buf, sizeof(buf), "%.1fx", settings.noteScale);
        row(5, "Note height", buf, y++);
        const char* shapeName[] = {"Bar", "Round", "Round (kitty*)"};
        row(6, "Note shape", shapeName[std::clamp(settings.noteShape, 0, 2)], y++);
        ++y;
        // 鍵位區：4 個直欄（7K／6K／5K／4K），欄內由上往下為 Lane 1..N
        auto colRow = [&](int idx, const char* label, const std::string& val, int x, int ry) {
            const bool sel = (idx == selected);
            canvas.putText(x, ry, (sel ? "> " : "  ") + std::string(label),
                           sel ? kWhite : kGray);
            canvas.putText(x + 10, ry, val, rebinding == idx ? kGold : (sel ? kGold : kWhite));
        };
        for (int c = 0; c < kNumKeyCols; ++c) {
            const int kc = kKeyCounts[c];
            const int x = 4 + c * 18;
            std::snprintf(buf, sizeof(buf), "%dK KEYBINDS", kc);
            canvas.putText(x, y, buf, kGray);
            const int* laneKeys = settings.laneKeys(kc).data();
            for (int i = 0; i < kc; ++i) {
                const int field = kFieldBase[c] + i;
                std::snprintf(buf, sizeof(buf), "%d", i + 1);
                const std::string val =
                    (rebinding == field) ? "press..." : keyLabel(laneKeys[i]);
                colRow(field, buf, val, x, y + 1 + i);
            }
        }
        canvas.putText(4, term.rows() - 2,
                       "up/down field   left/right adjust   enter rebind   esc save", kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}

void runModMenu(Terminal& term, float& rate, bool& autoPlay) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    auto next = Clock::now();

    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 9 || e.code == 'm') return;
            if (e.code == 'a') autoPlay = !autoPlay;
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            if (dir) {
                rate = std::clamp(rate + dir * kRateStep, kRateMin, kRateMax);
                rate = std::round(rate / kRateStep) * kRateStep;  // 貼齊階距、去除累積誤差
            }
            if (e.code == 'r') rate = 1.0f;  // 重設
        }

        canvas.clear();
        canvas.putText(2, 1, "MODS", kGold);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2fx", rate);
        const bool rateOn = rateModded(rate);
        canvas.putText(4, 3, "> Rate", rateOn ? kGold : kWhite);
        canvas.putText(20, 3, buf, rateOn ? kGold : kWhite);
        canvas.putText(4, 5, "> Auto-play", autoPlay ? kGold : kWhite);
        canvas.putText(20, 5, autoPlay ? "ON" : "OFF", autoPlay ? kGold : kWhite);
        canvas.putText(4, 7, "left/right rate   a auto   r reset   esc back", kGray);
        canvas.putText(4, 8, "0.5x-2.0x: changes song speed & pitch (difficulty scales)", kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}
