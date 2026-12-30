#ifndef APP_COLLECTIONS_SCREEN_H
#define APP_COLLECTIONS_SCREEN_H

#include <string>
#include <vector>

#include "collections.h"
#include "entry.h"
#include "ui_common.h"

// 收藏分組：把 entry 加入或移出分組、建立與刪除分組、匯入 osu! 的收藏，
// 以及選擇選單要顯示哪一組。shown 為目前顯示的分組名稱，空字串 = 全部譜面
void runCollections(Terminal& term, const std::vector<Entry>& entries, int selected,
                    const fs::path& mapsDir, Collections& collections, std::string& shown);

#endif
