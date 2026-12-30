#ifndef APP_MENU_H
#define APP_MENU_H

#include <vector>

#include "entry.h"
#include "favorites.h"
#include "mods.h"
#include "scores.h"
#include "settings.h"
#include "song_list.h"
#include "ui_common.h"

inline constexpr int kMenuQuit = -1;
inline constexpr int kMenuSettings = -2;
inline constexpr int kMenuMods = -3;
inline constexpr int kMenuResult = -4;  // 回放選取譜面的歷史最佳結算
inline constexpr int kMenuStats = -6;
inline constexpr int kMenuPractice = -7;
inline constexpr int kMenuCollections = -8;
inline constexpr int kMenuForeign = -9;  // osu! / Quaver 的重播
inline constexpr int kMenuHistory = -5;  // 選取譜面的所有遊玩紀錄

// 回傳 kMenuQuit 等負值，或要遊玩的譜面 index。view 由呼叫端持有，跨場次保留
int runMenu(Terminal& term, std::vector<Entry>& entries, int& selected,
            const Settings& settings, const Mods& mods, ScoreBook& scores,
            MapImporter& importer, const fs::path& mapsDir, SongListView& view,
            MenuCache& cache, Favorites& favorites, const Collections& collections);

#endif
