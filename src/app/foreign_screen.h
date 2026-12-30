#ifndef APP_FOREIGN_SCREEN_H
#define APP_FOREIGN_SCREEN_H

#include <optional>
#include <string>
#include <vector>

#include "entry.h"
#include "replay.h"
#include "ui_common.h"

struct ForeignChoice {
    Entry entry;
    Replay replay;
};

// 列出 replays/ 內的 osu!（.osr）與 Quaver（.qr）重播；回傳要觀看的一場，無值 = 返回選單。
// row 為選取列，跨次保留
std::optional<ForeignChoice> runForeignReplays(Terminal& term, const std::vector<Entry>& entries,
                                               const fs::path& replayDir, int& row);

// 把一場重播匯出成譜面所屬遊戲的格式，存進 replays/exported/；回傳給使用者看的結果訊息
std::string exportReplay(const Entry& entry, const ScoreRecord& play, const fs::path& replayDir,
                         const std::string& player);

#endif
