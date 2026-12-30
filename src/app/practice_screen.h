#ifndef APP_PRACTICE_SCREEN_H
#define APP_PRACTICE_SCREEN_H

#include "entry.h"
#include "mods.h"
#include "practice.h"
#include "ui_common.h"

// 練習設定：在密度圖上選循環段落與倍率。toMs <= 0 時先填入最密集的段落。
// 回傳 true 開始練習，false 返回選單
bool runPracticeSetup(Terminal& term, const Entry& entry, Mods& mods, PracticeRange& range);

#endif
