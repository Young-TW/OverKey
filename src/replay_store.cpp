#include "replay_store.h"

#include <algorithm>

std::vector<std::string> replaysToRemove(std::vector<ReplayFile> files,
                                         const std::set<std::string>& kept,
                                         std::uintmax_t limitBytes) {
    std::uintmax_t total = 0;
    for (const ReplayFile& f : files) total += f.bytes;
    std::stable_sort(files.begin(), files.end(), [](const ReplayFile& a, const ReplayFile& b) {
        return a.playedAt < b.playedAt;
    });
    std::vector<std::string> out;
    for (const ReplayFile& f : files) {
        if (total <= limitBytes) break;
        if (kept.count(f.name) != 0) continue;
        total -= f.bytes;
        out.push_back(f.name);
    }
    return out;
}

int cleanReplays(const std::filesystem::path& dir, ScoreBook& scores, int limitMB) {
    if (limitMB <= 0) return 0;
    std::vector<ReplayFile> files;
    for (const ScoreRecord& r : scores.all()) {
        if (r.replay.empty()) continue;
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(dir / r.replay, ec);
        if (!ec) files.push_back({r.replay, r.playedAt, bytes});
    }
    std::set<std::string> removed;
    for (const std::string& name : replaysToRemove(
             std::move(files), scores.bestReplays(), static_cast<std::uintmax_t>(limitMB) << 20)) {
        std::error_code ec;
        if (std::filesystem::remove(dir / name, ec)) removed.insert(name);
    }
    scores.forgetReplays(removed);
    return static_cast<int>(removed.size());
}

bool deleteReplay(const std::filesystem::path& dir, ScoreBook& scores, const std::string& name) {
    if (name.empty() || scores.bestReplays().count(name) != 0) return false;
    std::error_code ec;
    std::filesystem::remove(dir / name, ec);
    if (ec) return false;
    scores.forgetReplays({name});  // 檔案早已不在時也清掉紀錄
    return true;
}
