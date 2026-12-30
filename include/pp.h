#ifndef PP_H
#define PP_H

// osu!mania star rating / pp 與 Quaver 難度 / rating（純邏輯，無圖形/音訊依賴）。
//
// 皆為官方開源實作的逐式移植，並以官方程式的輸出對照驗證：
//  - osu!mania 星數：ppy/osu ManiaDifficultyCalculator（Version 20241007）
//  - osu!mania pp：ppy/osu ManiaPerformanceCalculator
//  - Quaver 難度：Quaver.API DifficultyProcessorKeys v0.0.5
//  - Quaver rating：Quaver.API RatingProcessorKeys v0.0.1
// 判定（320/300/…、Marv/Perf/…）的取得見 rating_tracker.h。

#include <array>
#include <vector>

#include "map.h"

// 演算法版本：任一難度公式變動時加一，讓磁碟快取的舊難度失效
inline constexpr int kDifficultyVersion = 3;

// 判定次數，由最好到最差：osu 為 320/300/200/100/50/miss，
// Quaver 為 Marv/Perf/Great/Good/Okay/Miss
using HitCounts = std::array<int, 6>;

// notes 為 0-based column、ms 時間，順序須為譜面檔內順序；rate 為播放速率。
// keyCount 不含刮盤軌；column 超出的音符視為刮盤（官方只計入密度）
double quaverDifficulty(const std::vector<ManiaNote>& notes, int keyCount, double rate = 1.0);
double quaverDifficulty(const Beatmap& map, double rate = 1.0);
double quaverAccuracy(const HitCounts& counts);  // 0..100
double quaverRating(double difficulty, double accuracy);

double osuStarRating(const std::vector<ManiaNote>& notes, int keyCount, double rate = 1.0);
double osuManiaPP(double starRating, const HitCounts& counts);

// 打到某個時間點為止的星數（同 osu! 的 CalculateTimed），供遊戲中的 pp 計數器查表。
class OsuTimedStars {
public:
    OsuTimedStars() = default;
    OsuTimedStars(const std::vector<ManiaNote>& notes, int keyCount, double rate = 1.0);

    double at(double timeMs) const;  // timeMs 為未除 rate 的歌曲時間
    double full() const { return stars_.empty() ? 0.0 : stars_.back(); }

private:
    std::vector<int> times_;
    std::vector<double> stars_;
};

struct RatingEstimate {
    double quaverDiff = 0.0;
    double quaverAcc = 0.0;     // 0..100
    double quaverRating = 0.0;
    double osuStar = 0.0;
    double osuPP = 0.0;
};
RatingEstimate makeRating(double quaverDiff, double osuStar, const HitCounts& quaver,
                          const HitCounts& osu);

#endif
