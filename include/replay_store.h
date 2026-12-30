#ifndef REPLAY_STORE_H
#define REPLAY_STORE_H

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "scores.h"

// replays/ 的容量管理。只處理成績簿記得的檔案，使用者自行放進去的不碰；
// 各譜面、各比較範圍的最佳成績重播一律保留。

struct ReplayFile {
    std::string name;
    std::int64_t playedAt;
    std::uintmax_t bytes;
};

// 要刪除哪些檔案才能降到 limitBytes 以下：由最舊的開始，略過 kept
std::vector<std::string> replaysToRemove(std::vector<ReplayFile> files,
                                         const std::set<std::string>& kept,
                                         std::uintmax_t limitBytes);

// 超過上限時清理；limitMB 為 0 表示不限。回傳刪除的數量
int cleanReplays(const std::filesystem::path& dir, ScoreBook& scores, int limitMB);

// 刪除一場的重播檔（成績保留）；最佳成績的重播或刪除失敗時回傳 false
bool deleteReplay(const std::filesystem::path& dir, ScoreBook& scores, const std::string& name);

#endif
