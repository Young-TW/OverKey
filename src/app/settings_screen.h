#ifndef APP_SETTINGS_SCREEN_H
#define APP_SETTINGS_SCREEN_H

#include <optional>

#include "mods.h"
#include "settings.h"
#include "ui_common.h"

// 設定畫面：方向鍵/jk 選欄位、左右/hl 調整、enter 重綁鍵、esc 存檔返回
// keyCount：一開始顯示哪種鍵數的鍵位。suggestedOffset：依最近成績推算的 audio offset（無值 = 場次不足）
void runSettings(Terminal& term, Settings& settings, std::optional<int> suggestedOffset,
                 int keyCount);

// Mod 選單；r 重設全部
void runModMenu(Terminal& term, Mods& mods);

#endif
