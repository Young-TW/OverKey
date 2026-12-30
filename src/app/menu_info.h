#ifndef APP_MENU_INFO_H
#define APP_MENU_INFO_H

#include <vector>

#include "map.h"
#include "mods.h"
#include "scores.h"
#include "scroll.h"
#include "ui_common.h"

// 選單詳情：摘要 + 預先算好的難度（背景執行緒產生）
struct MenuInfo {
    BeatmapInfo info;
    std::vector<ManiaNote> notes;  // 套用 Mods 後的完整音符（F1 預覽用；摘要解析時順便載入）
    ScrollField scroll;
    NotePositions positions;
    double quaverDiff = 0.0;
    double osuStar = 0.0;
};

MenuInfo loadMenuInfo(const fs::path& path, const Mods& mods, bool scrollVelocity);

// 右側詳情面板；左上角為 (x, y)，畫到畫布右緣
void drawInfoPanel(PixelCanvas& canvas, int x, int y, const MenuInfo& info,
                   const ScoreGroup& group, const ScoreRecord& best,
                   const std::vector<ScoreRecord>& plays);

#endif
