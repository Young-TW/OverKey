#ifndef RATING_TRACKER_H
#define RATING_TRACKER_H

#include <array>
#include <cstddef>
#include <vector>

#include "map.h"
#include "pp.h"

// 以 osu!mania（lazer）規則判定按鍵：判定窗依 OD，長押尾端放寬 1.5 倍，
// 中途放開過或漏掉頭部時尾端最高只給 50。
class OsuManiaJudge {
public:
    OsuManiaJudge(const std::vector<ManiaNote>& notes, double overallDifficulty, double rate);

    void press(int lane, double timeMs);
    void release(int lane, double timeMs);
    void advance(double timeMs);
    const HitCounts& counts() const { return counts_; }
    int maxCombo() const { return maxCombo_; }
    int totalScore() const;  // lazer 標準化分數（不含 mod 倍率）；打完整張譜面後才有意義

private:
    void count(int result);
    struct Object {
        int start = 0, end = 0;
        bool isHold = false;
        bool headJudged = false, headHit = false, tailJudged = false;
        bool holding = false, holdBroken = false;
        bool done() const { return headJudged && (!isHold || tailJudged); }
    };
    struct Lane {
        std::vector<Object> objects;
        std::size_t first = 0;  // 此前皆已判定完畢
    };
    static constexpr int kMiss = 5;
    static constexpr int kNone = 6;

    int resultFor(double offsetMs) const;
    void judgeHead(Lane& lane, std::size_t i, int result);
    void judgeTail(Lane& lane, std::size_t i, int result);
    void missBefore(Lane& lane, int targetMs);  // 命中後，更早的未判定物件強制 miss

    std::array<double, 6> windows_{};
    std::array<Lane, kMaxKeys> lanes_;
    HitCounts counts_{};
    int combo_ = 0, maxCombo_ = 0;
    double comboPortion_ = 0.0;
};

// 以 Quaver（Standard 判定窗）規則判定按鍵：每軌依序佇列，長押太晚放只降為 Good。
class QuaverJudge {
public:
    static constexpr float kOkayWindowMs = 127.0f;

    QuaverJudge(const std::vector<ManiaNote>& notes, double rate);

    void press(int lane, double timeMs);
    void release(int lane, double timeMs);
    void advance(double timeMs);
    const HitCounts& counts() const { return counts_; }
    int maxCombo() const { return maxCombo_; }
    int totalScore() const;  // Quaver 的分數（滿分一百萬）；打完整張譜面後才有意義

private:
    void count(std::size_t result);
    struct Lane {
        std::vector<ManiaNote> notes;
        std::size_t next = 0;
        std::vector<int> heldEnds;  // 按住中的長押尾端時間（先進先出）
    };
    std::array<float, 6> windows_{};
    std::array<Lane, kMaxKeys> lanes_;
    HitCounts counts_{};
    int combo_ = 0, maxCombo_ = 0;
    int multiplier_ = 0;
    long long scoreSum_ = 0;
};

// 遊玩中的 osu!mania pp 與 Quaver rating。與 PlaySession 吃同一串按鍵事件，
// 但各自依原遊戲規則判定，因此數字與在該遊戲打出同樣操作時一致。
class RatingTracker {
public:
    // rated：計算難度用的譜面。鏡像／隨機只換軌道，官方難度仍以原譜計
    RatingTracker(const Beatmap& map, double rate, const Beatmap& rated);
    RatingTracker(const Beatmap& map, double rate) : RatingTracker(map, rate, map) {}

    void reset();  // 重新開始同一張譜面（難度不重算）
    void press(int lane, double timeMs);
    void release(int lane, double timeMs);
    void advance(double timeMs);

    // 即時值。同官方計數器：osu 用打到目前為止的星數，Quaver 用整張譜面的難度
    RatingEstimate live(double timeMs) const;
    RatingEstimate final() const;

    const HitCounts& osuCounts() const { return osu_.counts(); }
    const HitCounts& quaverCounts() const { return quaver_.counts(); }

private:
    double quaverDiff_;
    OsuTimedStars stars_;
    OsuManiaJudge osuInitial_, osu_;
    QuaverJudge quaverInitial_, quaver_;
};

#endif
