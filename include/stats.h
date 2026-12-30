#ifndef STATS_H
#define STATS_H

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "scores.h"

// 單一紀錄在其倍率與規則下的難度
struct RatedDifficulty {
    double quaver = 0.0;
    double osu = 0.0;
};

// 跨譜面的個人統計（純邏輯）
struct PlayerStats {
    static constexpr int kDays = 30;

    struct Top {
        const ScoreRecord* record;
        double quaverRating;
        double osuPP;
    };
    struct Lane {
        int notes = 0;
        double accuracy = 0.0;   // 0..100
        double meanErrMs = 0.0;  // >0 = 偏晚
    };

    int plays = 0, failed = 0, maps = 0;
    long long hits = 0;
    double averageAccuracy = 0.0;         // 完成場次的平均
    std::array<int, 6> grades{};          // SS S A B C D：每張譜取最好的一次
    double quaverTotal = 0.0, osuTotal = 0.0;  // 每張譜最佳一場，由高到低以 0.95^n 加權
    std::vector<Top> top;                 // 依 osu pp 由高到低，每張譜一筆
    std::array<int, kDays> playsPerDay{}; // 最後一格 = 最近 24 小時
    std::array<std::array<Lane, kMaxKeys>, kMaxKeys + 1> lanes{};  // [鍵數][軌道]
};

// difficultyOf 回傳空值（譜面已不存在）的紀錄不列入 pp / rating。
// top 內的指標指向 records，使用期間 records 不得變動。
PlayerStats computeStats(
    const std::vector<ScoreRecord>& records,
    const std::function<std::optional<RatedDifficulty>(const ScoreRecord&)>& difficultyOf,
    std::int64_t now);

#endif
