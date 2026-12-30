#ifndef APP_STATS_SCREEN_H
#define APP_STATS_SCREEN_H

#include <vector>

#include "entry.h"
#include "scores.h"
#include "ui_common.h"

// 個人統計：總覽、評級分布、最佳成績、各軌準度。esc 返回選單
void runStats(Terminal& term, const std::vector<Entry>& entries, const ScoreBook& scores);

#endif
