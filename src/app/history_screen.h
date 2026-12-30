#ifndef APP_HISTORY_SCREEN_H
#define APP_HISTORY_SCREEN_H

#include "entry.h"
#include "scores.h"
#include "ui_common.h"

// 單一譜面的所有遊玩紀錄：準度曲線 + 清單（新到舊）；enter 看該場結算，esc 返回選單。
// selected 為選取的紀錄索引（-1 = 最新），離開時寫回。回傳 true 表示要播放選取的重播
bool runHistory(Terminal& term, const Entry& entry, ScoreBook& scores, const std::string& player, int& selected);

#endif
