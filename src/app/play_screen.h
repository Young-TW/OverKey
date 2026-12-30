#ifndef APP_PLAY_SCREEN_H
#define APP_PLAY_SCREEN_H

#include "entry.h"
#include "mods.h"
#include "practice.h"
#include "replay.h"
#include "rl_compat.h"
#include "scores.h"
#include "settings.h"
#include "ui_common.h"

inline constexpr const char* kReplayDir = "replays";

// 遊玩 + 結算；ESC/q 中途回選單。
// 給 replay 時改為播放該紀錄；給 practice 時只循環該段落，
// 遊玩中調整的範圍與倍率會寫回。兩者都不計成績
void playSong(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
              ScoreBook& scores, const Mods& mods, const Replay* replay = nullptr,
              Practice* practice = nullptr);

#endif
