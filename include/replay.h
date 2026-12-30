#ifndef REPLAY_H
#define REPLAY_H

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mods.h"

struct ReplayEvent {
    double timeMs;  // 歌曲時間（含當時的 audio offset），精度 0.001ms
    int lane;
    bool press;
};

// 一場遊玩的按鍵紀錄。搭配同一張譜面（以雜湊確認）即可完整重現判定。
struct Replay {
    std::string mapHash;
    Mods mods;
    unsigned seed = 0;  // Random mod 的軌道排列
    std::vector<ReplayEvent> events;

    // 四捨五入到存檔精度；遊玩時先取整再判定，重播才會逐一相同
    static double quantize(double timeMs);

    bool save(const std::filesystem::path& file) const;
    static std::optional<Replay> load(const std::filesystem::path& file);
};

#endif
