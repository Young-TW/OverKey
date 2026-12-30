#include <algorithm>
#include <cmath>
#include <utility>

#include "play.h"

namespace {

// 五級判定：依 |誤差| 由嚴到鬆，超過最後一級即 Miss
constexpr Judgment kTiers[] = {Judgment::Perfect, Judgment::Great, Judgment::Good,
                               Judgment::Bad};
constexpr double kHitWindowMs = PlaySession::kWindowMs.back();  // 最大判定視窗
constexpr double kHealth[] = {0, 0.5, 0.2, -1.5, -4.0, -6.0};  // 每次判定的血量增減
constexpr int kPoints[] = {0, 300, 200, 100, 50, 0};        // 對應 Judgment 列舉
constexpr double kReleaseLenience = 1.5;                    // 尾端判定窗的放寬倍數
constexpr double kEndPadMs = 1500.0;                        // 最後音符後到結算的餘量
constexpr double kMaxBackwardAlignMs = 500.0;               // 音訊錨點允許的回拉上限

constexpr double kHardAlignMs = 100.0;                      // 誤差超過此值直接對齊
constexpr double kSlewTimeMs = 500.0;                       // 小誤差的收斂時間常數
constexpr double kMaxSlewRate = 0.01;                       // 修正時最多快／慢 1%

}  // namespace

const char* judgeName(Judgment j) {
    switch (j) {
        case Judgment::Perfect: return "PERFECT";
        case Judgment::Great:   return "GREAT";
        case Judgment::Good:    return "GOOD";
        case Judgment::Bad:     return "BAD";
        case Judgment::Miss:    return "MISS";
        default:                return "";
    }
}

void SongClock::tick(double frameDeltaMs, double audioPosMs) {
    startedThisTick_ = false;
    if (!started_) {
        timeMs_ += frameDeltaMs;  // 開場倒數（由負數推進到 0）
        if (timeMs_ >= 0.0) {
            started_ = true;
            startedThisTick_ = true;
            timeMs_ = 0.0;
        }
        return;
    }

    timeMs_ += frameDeltaMs * rate_;
    // 小誤差以微幅變速收斂，大幅失準（卡頓等）才硬對齊。
    //
    // 但音訊播完後回報的位置不可信，跟著它走會把時鐘釘住而進不了結算
    // （循環播放會繞回 ~0；播完即停則游標凍結在檔尾）。
    // 因此只接受「位置仍在推進」且「回拉幅度小」的校正；往前的大跳（lag 恢復）保留。
    // 音訊耗盡後時鐘改靠 frame delta 自由前進，保證抵達 songEnd。
    if (audioPosMs >= 0.0 && audioPosMs > lastAudioPosMs_ &&
        timeMs_ - audioPosMs <= kMaxBackwardAlignMs) {
        const double err = audioPosMs - timeMs_;
        if (anchorPending_ || std::abs(err) > kHardAlignMs) timeMs_ = audioPosMs;
        else timeMs_ += slew(err, frameDeltaMs);
        anchorPending_ = false;
    }
    if (audioPosMs >= 0.0) lastAudioPosMs_ = audioPosMs;
}

double SongClock::slew(double errMs, double frameDeltaMs) {
    const double limit = frameDeltaMs * kMaxSlewRate;
    return std::clamp(errMs * std::min(1.0, frameDeltaMs / kSlewTimeMs), -limit, limit);
}

PlaySession::PlaySession(std::vector<ManiaNote> notes, PlayRules rules)
    : rules_(rules), hitWindowMs_(kHitWindowMs * rules.rate * rules.windowScale), notes_(std::move(notes)), state_(notes_.size(), NoteState::Idle) {
    std::stable_sort(notes_.begin(), notes_.end(), [](const ManiaNote& a, const ManiaNote& b) {
        return a.startTime < b.startTime;
    });
    holding_.fill(-1);
    for (const ManiaNote& n : notes_) {
        const int last = (n.endTime > 0) ? n.endTime : n.startTime;
        songEndMs_ = std::max(songEndMs_, static_cast<double>(last));
        if (firstNoteMs_ < 0 || n.startTime < firstNoteMs_) firstNoteMs_ = n.startTime;
        totalUnits_ += (n.endTime > 0) ? 2 : 1;  // 長押算頭、尾兩個判定單位
    }
    songEndMs_ += kEndPadMs * rules_.rate;
}

void PlaySession::press(int lane, double songTimeMs) {
    // 找該軌道中最接近現在、落在判定視窗內、尚未判定的音符頭
    int best = -1;
    double bestAbs = hitWindowMs_ + 1.0;
    for (std::size_t i = firstActive_; i < notes_.size(); ++i) {
        if (notes_[i].startTime > songTimeMs + hitWindowMs_) break;
        if (state_[i] != NoteState::Idle || notes_[i].column != lane) continue;
        const double d = std::abs(notes_[i].startTime - songTimeMs);
        if (d <= hitWindowMs_ && d < bestAbs) {
            bestAbs = d;
            best = static_cast<int>(i);
        }
    }
    if (best < 0) return;

    const double err = songTimeMs - notes_[best].startTime;
    recordError(lane, err);  // >0 = 偏晚按

    const Judgment headJ = judgeByError(bestAbs);
    addJudgment(lane, headJ);
    if (headJ != Judgment::Miss) 
        events_.push_back({lane, headJ, err / rules_.rate, static_cast<std::size_t>(best), false});

    if (notes_[best].endTime > 0) {
        state_[best] = NoteState::Holding;  // 長押：開始按住，尾部待判
        holding_[lane] = best;
    } else {
        state_[best] = NoteState::Done;
    }
}

void PlaySession::release(int lane, double songTimeMs) {
    const int idx = holding_[lane];
    if (idx < 0) return;  // 該軌道沒有正在按住的長押

    const ManiaNote& n = notes_[idx];
    state_[idx] = NoteState::Done;
    holding_[lane] = -1;

    const double lenience = rules_.judgeReleases ? kReleaseLenience : 1.0;
    if (songTimeMs < n.endTime - hitWindowMs_ * lenience) {
        addJudgment(lane, Judgment::Miss);  // 提早放開
    } else {
        const double err = songTimeMs - n.endTime;
        recordError(lane, err);
        const Judgment tailJ = judgeByError(std::abs(err) / lenience);
        addJudgment(lane, tailJ);
        if (tailJ != Judgment::Miss) 
            events_.push_back({lane, tailJ, err / rules_.rate, static_cast<std::size_t>(idx), true});
    }
}

void PlaySession::advance(double songTimeMs) {
    for (std::size_t i = firstActive_; i < notes_.size(); ++i) {
        const ManiaNote& n = notes_[i];
        if (n.startTime > songTimeMs + hitWindowMs_) break;
        switch (state_[i]) {
            case NoteState::Idle:
                // 頭部通過最大視窗仍未按 → Miss（長押則頭尾都算漏）
                if (songTimeMs - n.startTime > hitWindowMs_) {
                    state_[i] = NoteState::Done;
                    addJudgment(n.column, Judgment::Miss);
                    if (n.endTime > 0) addJudgment(n.column, Judgment::Miss);
                }
                break;
            case NoteState::Holding:
                if (rules_.judgeReleases) {
                    if (songTimeMs > n.endTime + hitWindowMs_ * kReleaseLenience) {
                        state_[i] = NoteState::Done;
                        holding_[n.column] = -1;
                        addJudgment(n.column, Judgment::Miss);
                    }
                } else if (songTimeMs >= n.endTime) {  // 一路按到尾端 → 尾部 Perfect
                    state_[i] = NoteState::Done;
                    holding_[n.column] = -1;
                    addJudgment(n.column, Judgment::Perfect);
                    events_.push_back({n.column, Judgment::Perfect, 0.0, i, true});
                }
                break;
            case NoteState::Done:
                break;
        }
    }
    while (firstActive_ < notes_.size() && state_[firstActive_] == NoteState::Done)
        ++firstActive_;
}

std::vector<PlaySession::HitEvent> PlaySession::drainEvents() {
    return std::exchange(events_, {});
}

Judgment PlaySession::judgeByError(double absErrMs) const {
    for (int i = 0; i < 4; ++i) {
        if (absErrMs <= kWindowMs[i] * rules_.rate * rules_.windowScale) return kTiers[i];
    }
    return Judgment::Miss;
}

void PlaySession::recordError(int lane, double signedErrMs) {
    signedErrMs /= rules_.rate;
    signedErrSum_ += signedErrMs;
    ++errSamples_;
    ++lanes_[static_cast<std::size_t>(lane)].errSamples;
    lanes_[static_cast<std::size_t>(lane)].errSumMs += signedErrMs;
    const double half = kHistBins / 2.0;
    int bin = static_cast<int>(std::lround(signedErrMs / kHitWindowMs * half) + half);
    bin = std::clamp(bin, 0, kHistBins - 1);
    ++hist_[bin];
}

void PlaySession::addJudgment(int lane, Judgment j) {
    if (j == Judgment::None) return;
    lastJudge_ = j;
    ++counts_[static_cast<int>(j)];
    health_ = std::clamp(health_ + kHealth[static_cast<int>(j)], 0.0, 100.0);
    depleted_ = depleted_ || health_ <= 0.0;
    const int pts = kPoints[static_cast<int>(j)];
    score_ += pts;
    ++lanes_[static_cast<std::size_t>(lane)].units;
    lanes_[static_cast<std::size_t>(lane)].points += pts;
    pointsAccum_ += pts;
    if (j == Judgment::Miss) {
        combo_ = 0;
    } else {
        ++combo_;
        maxCombo_ = std::max(maxCombo_, combo_);
    }
}

double PlaySession::accuracy() const {
    if (totalUnits_ == 0) return 0.0;
    return static_cast<double>(pointsAccum_) / (totalUnits_ * 300) * 100.0;
}

const char* PlaySession::grade() const {
    const auto c = [&](Judgment j) { return counts_[static_cast<int>(j)]; };
    if (c(Judgment::Miss) == 0 && c(Judgment::Bad) == 0 && c(Judgment::Good) == 0 &&
        c(Judgment::Great) == 0 && c(Judgment::Perfect) > 0) {
        return "SS";
    }
    const double acc = accuracy();
    if (acc >= 95.0) return "S";
    if (acc >= 90.0) return "A";
    if (acc >= 80.0) return "B";
    if (acc >= 70.0) return "C";
    return "D";
}
