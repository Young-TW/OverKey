#ifndef APP_PLAY_SCREEN_H
#define APP_PLAY_SCREEN_H

#include "entry.h"
#include "mods.h"
#include "rl_compat.h"
#include "scores.h"
#include "settings.h"
#include "ui_common.h"

// 遊玩 + 結算；ESC/q 中途回選單
void playSong(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
              ScoreBook& scores, const Mods& mods);

#endif
