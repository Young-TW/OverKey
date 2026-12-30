#include "rating_tracker.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kTailLenience = 1.5;

// osu! DifficultyRange：OD 0 / 5 / 10 對應的值之間線性內插
double difficultyRange(double od, double min, double mid, double max) {
    if (od > 5.0) return mid + (max - mid) * (od - 5.0) / 5.0;
    if (od < 5.0) return mid + (mid - min) * (od - 5.0) / 5.0;
    return mid;
}

}  // namespace

OsuManiaJudge::OsuManiaJudge(const std::vector<ManiaNote>& notes, double overallDifficulty,
                             double rate) {
    constexpr double kRanges[6][3] = {{22.4, 19.4, 13.9}, {64, 49, 34},    {97, 82, 67},
                                      {127, 112, 97},     {151, 136, 121}, {188, 173, 158}};
    for (std::size_t i = 0; i < windows_.size(); ++i)
        windows_[i] = std::floor(difficultyRange(overallDifficulty, kRanges[i][0], kRanges[i][1],
                                                 kRanges[i][2]) *
                                 rate) +
                      0.5;
    for (const ManiaNote& n : notes) {
        Object o;
        o.start = n.startTime;
        o.isHold = n.endTime > 0;
        o.end = std::max(n.startTime, n.endTime);
        lanes_[static_cast<std::size_t>(n.column)].objects.push_back(o);
    }
    for (Lane& l : lanes_)
        std::stable_sort(l.objects.begin(), l.objects.end(),
                         [](const Object& a, const Object& b) { return a.start < b.start; });
}

namespace {

double osuComboScore(int result, int combo) {
    constexpr double kBase[] = {300, 300, 200, 100, 50, 0};
    return kBase[result] *
           std::min(std::max(0.5, std::log(static_cast<double>(combo)) / std::log(4.0)),
                    std::log(400.0) / std::log(4.0));
}

}  // namespace

void OsuManiaJudge::count(int result) {
    ++counts_[static_cast<std::size_t>(result)];
    combo_ = result < kMiss ? combo_ + 1 : 0;
    maxCombo_ = std::max(maxCombo_, combo_);
    if (combo_ > 0) comboPortion_ += osuComboScore(result, combo_);
}

int OsuManiaJudge::totalScore() const {
    constexpr double kWeights[] = {305, 300, 200, 100, 50, 0};
    double sum = 0.0, best = 0.0;
    int total = 0;
    for (std::size_t i = 0; i < counts_.size(); ++i) {
        sum += counts_[i] * kWeights[i];
        total += counts_[i];
    }
    if (total == 0) return 0;
    for (int combo = 1; combo <= total; ++combo) best += osuComboScore(0, combo);
    const double acc = sum / (total * 305.0);
    return static_cast<int>(std::lround(150000.0 * comboPortion_ / best +
                                        850000.0 * std::pow(acc, 2.0 + 2.0 * acc)));
}

int OsuManiaJudge::resultFor(double offsetMs) const {
    const double off = std::abs(offsetMs);
    for (int i = 0; i <= kMiss; ++i)
        if (off <= windows_[static_cast<std::size_t>(i)]) return i;
    return kNone;
}

void OsuManiaJudge::judgeHead(Lane& lane, std::size_t i, int result) {
    Object& o = lane.objects[i];
    o.headJudged = true;
    o.headHit = result < kMiss;
    count(result);
    if (o.headHit) missBefore(lane, o.start);
}

void OsuManiaJudge::judgeTail(Lane& lane, std::size_t i, int result) {
    Object& o = lane.objects[i];
    o.tailJudged = true;
    count(result);
    if (result < kMiss) missBefore(lane, o.end);
}

void OsuManiaJudge::missBefore(Lane& lane, int targetMs) {
    for (std::size_t i = lane.first; i < lane.objects.size(); ++i) {
        Object& o = lane.objects[i];
        if (o.end >= targetMs) return;
        if (!o.headJudged) judgeHead(lane, i, kMiss);
        if (o.isHold && !o.tailJudged) judgeTail(lane, i, kMiss);
        o.holding = false;
    }
}

void OsuManiaJudge::press(int laneIdx, double timeMs) {
    advance(timeMs);
    Lane& lane = lanes_[static_cast<std::size_t>(laneIdx)];
    const double missWindow = windows_[kMiss], mehWindow = windows_[4];
    for (std::size_t i = lane.first; i < lane.objects.size(); ++i) {
        Object& o = lane.objects[i];
        if (o.start - timeMs > missWindow) return;
        if (o.done()) continue;
        // 下一個物件已到時間，這個就不能再按
        if (i + 1 < lane.objects.size() && timeMs >= lane.objects[i + 1].start) continue;
        if (o.isHold) {
            if (timeMs - o.end > mehWindow) continue;
            o.holding = true;
        }
        if (o.headJudged) continue;  // 重新按住長押：不算判定，按鍵繼續往後傳
        const int result = resultFor(timeMs - o.start);
        if (result == kNone) continue;
        judgeHead(lane, i, result);
        return;
    }
}

void OsuManiaJudge::release(int laneIdx, double timeMs) {
    advance(timeMs);
    Lane& lane = lanes_[static_cast<std::size_t>(laneIdx)];
    for (std::size_t i = lane.first; i < lane.objects.size(); ++i) {
        Object& o = lane.objects[i];
        if (o.start - timeMs > windows_[kMiss]) return;
        if (!o.holding || o.tailJudged) continue;
        int result = resultFor((timeMs - o.end) / kTailLenience);
        if (result < 4 && (!o.headHit || o.holdBroken)) result = 4;
        if (result != kNone) judgeTail(lane, i, result);
        if (result >= kMiss) {
            o.holdBroken = true;
            combo_ = 0;  // 中途放開會斷連，但不算一次判定
        }
        o.holding = false;
    }
}

void OsuManiaJudge::advance(double timeMs) {
    const double mehWindow = windows_[4];
    for (Lane& lane : lanes_) {
        for (std::size_t i = lane.first; i < lane.objects.size(); ++i) {
            Object& o = lane.objects[i];
            if (timeMs - o.start <= mehWindow) break;
            if (!o.headJudged) judgeHead(lane, i, kMiss);
            if (o.isHold && !o.tailJudged && (timeMs - o.end) / kTailLenience > mehWindow)
                judgeTail(lane, i, kMiss);
        }
        while (lane.first < lane.objects.size() && lane.objects[lane.first].done()) ++lane.first;
    }
}

QuaverJudge::QuaverJudge(const std::vector<ManiaNote>& notes, double rate) {
    constexpr float kWindows[6] = {18, 43, 76, 106, kOkayWindowMs, 164};
    for (std::size_t i = 0; i < windows_.size(); ++i)
        windows_[i] = kWindows[i] * static_cast<float>(rate);
    for (const ManiaNote& n : notes) lanes_[static_cast<std::size_t>(n.column)].notes.push_back(n);
    for (Lane& l : lanes_)
        std::stable_sort(
            l.notes.begin(), l.notes.end(),
            [](const ManiaNote& a, const ManiaNote& b) { return a.startTime < b.startTime; });
}

void QuaverJudge::count(std::size_t result) {
    constexpr int kScores[] = {100, 50, 25, 10, 5, 0};
    ++counts_[result];
    combo_ = result < 5 ? combo_ + 1 : 0;
    maxCombo_ = std::max(maxCombo_, combo_);
    // 連擊倍率：每 10 個升一級，最高 15 級；Good 降一級、miss 降兩級
    multiplier_ += result == 5 ? -20 : (result == 3 ? -10 : 1);
    multiplier_ = std::clamp(multiplier_, 0, 150);
    scoreSum_ += kScores[result] + multiplier_ / 10 * 10;
}

int QuaverJudge::totalScore() const {
    int total = 0;
    for (const int c : counts_) total += c;
    long long best = 0;
    for (int i = 1; i <= total; ++i) best += 100 + std::min(i, 150) / 10 * 10;
    return best > 0 ? static_cast<int>(1000000.0 * (static_cast<double>(scoreSum_) /
                                                    static_cast<double>(best)))
                    : 0;
}

void QuaverJudge::press(int laneIdx, double timeMs) {
    advance(timeMs);
    Lane& lane = lanes_[static_cast<std::size_t>(laneIdx)];
    const int now = static_cast<int>(timeMs);
    // 剛好晚到 Okay 邊界的音符已選不到（官方用嚴格不等式），必定成為 miss
    while (lane.next < lane.notes.size() &&
           static_cast<float>(lane.notes[lane.next].startTime - now) <= -windows_[4]) {
        for (int n = lane.notes[lane.next].endTime > 0 ? 2 : 1; n > 0; --n) count(5);
        ++lane.next;
    }
    if (lane.next >= lane.notes.size()) return;
    const ManiaNote& n = lane.notes[lane.next];
    const int diff = std::abs(n.startTime - now);
    for (std::size_t i = 0; i < windows_.size(); ++i) {
        if (static_cast<float>(diff) > windows_[i]) continue;
        ++lane.next;
        count(i);
        if (n.endTime > 0) {
            if (i == 5) count(5);  // 太早按掉長押：頭尾都算 miss
            else lane.heldEnds.push_back(n.endTime);
        }
        return;
    }
}

void QuaverJudge::release(int laneIdx, double timeMs) {
    advance(static_cast<int>(timeMs) - 1);  // 官方同一毫秒內先處理按鍵、再處理逾時
    Lane& lane = lanes_[static_cast<std::size_t>(laneIdx)];
    if (lane.heldEnds.empty()) return;
    const int diff = std::abs(lane.heldEnds.front() - static_cast<int>(timeMs));
    lane.heldEnds.erase(lane.heldEnds.begin());
    std::size_t result = 5;
    for (std::size_t i = 0; i < 5; ++i) {
        if (static_cast<float>(diff) > windows_[i] * static_cast<float>(kTailLenience)) continue;
        result = std::min<std::size_t>(i, 3);  // 放開沒有 Okay，一律升為 Good
        break;
    }
    count(result);
}

void QuaverJudge::advance(double timeMs) {
    const float now = static_cast<float>(static_cast<int>(timeMs));
    const float okay = windows_[4];
    for (Lane& lane : lanes_) {
        while (lane.next < lane.notes.size() &&
               now > static_cast<float>(lane.notes[lane.next].startTime) + okay) {
            for (int n = lane.notes[lane.next].endTime > 0 ? 2 : 1; n > 0; --n) count(5);
            ++lane.next;
        }
        while (!lane.heldEnds.empty() &&
               now > static_cast<float>(lane.heldEnds.front()) +
                         okay * static_cast<float>(kTailLenience)) {
            count(3);  // 一直沒放：給 Good
            lane.heldEnds.erase(lane.heldEnds.begin());
        }
    }
}

RatingTracker::RatingTracker(const Beatmap& map, double rate, const Beatmap& rated)
    : quaverDiff_(quaverDifficulty(rated, rate)),
      stars_(rated.notes, rated.keyCount, rate),
      osuInitial_(map.notes, map.overallDifficulty, rate),
      osu_(osuInitial_),
      quaverInitial_(map.notes, rate),
      quaver_(quaverInitial_) {}

void RatingTracker::reset() {
    osu_ = osuInitial_;
    quaver_ = quaverInitial_;
}

void RatingTracker::press(int lane, double timeMs) {
    osu_.press(lane, timeMs);
    quaver_.press(lane, timeMs);
}

void RatingTracker::release(int lane, double timeMs) {
    osu_.release(lane, timeMs);
    quaver_.release(lane, timeMs);
}

void RatingTracker::advance(double timeMs) {
    osu_.advance(timeMs);
    quaver_.advance(timeMs);
}

RatingEstimate RatingTracker::live(double timeMs) const {
    return makeRating(quaverDiff_, stars_.at(timeMs), quaver_.counts(), osu_.counts());
}

RatingEstimate RatingTracker::final() const {
    return makeRating(quaverDiff_, stars_.full(), quaver_.counts(), osu_.counts());
}
