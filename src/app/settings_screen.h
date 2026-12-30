#ifndef APP_SETTINGS_SCREEN_H
#define APP_SETTINGS_SCREEN_H

#include "mods.h"
#include "settings.h"
#include "ui_common.h"

// 設定畫面：方向鍵/jk 選欄位、左右/hl 調整、enter 重綁鍵、esc 存檔返回
void runSettings(Terminal& term, Settings& settings);

// Mod 選單：rate（0.5x~2.0x，0.05 一階）+ auto-play 切換。皆為暫時性（不存檔）。
void runModMenu(Terminal& term, Mods& mods);

#endif
