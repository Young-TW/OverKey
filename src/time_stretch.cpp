#include "time_stretch.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kHopSec = 0.020;        // 每段輸出長度，也是交叉淡化的長度
constexpr double kToleranceSec = 0.008;  // 搜尋範圍；越大越平順，但鼓點會偏離原位越多
constexpr double kPi = 3.14159265358979323846;
constexpr int kCoarse = 4;               // 先每 4 格找一次，再細找
constexpr std::int64_t kOnsetBlock = 64;
constexpr double kOnsetWeight = 1.0;     // 保留敲擊聲相對於波形吻合的重要性

}  // namespace

TimeStretch::TimeStretch(const std::int16_t* pcm, std::size_t frames, int channels, int sampleRate)
    : pcm_(pcm),
      frames_(static_cast<std::int64_t>(frames)),
      channels_(channels),
      hop_(std::max(16, static_cast<int>(sampleRate * kHopSec))),
      tolerance_(static_cast<std::int64_t>(sampleRate * kToleranceSec)) {
    for (std::int64_t i = 0; i < hop_; ++i)
        fadeIn_.push_back(static_cast<float>(
            0.5 - 0.5 * std::cos(kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(hop_))));
    hopOut_.resize(static_cast<std::size_t>(hop_ * channels_));
    hopUsed_ = static_cast<std::size_t>(hop_);
    findOnsets();
}

void TimeStretch::seek(double frame) {
    position_ = std::max(0.0, frame);
    stretching_ = false;
    hopUsed_ = static_cast<std::size_t>(hop_);
}

void TimeStretch::setSpeed(double speed) { speed_ = std::clamp(speed, 0.1, 10.0); }

int TimeStretch::sample(std::int64_t frame, int channel) const {
    return frame >= 0 && frame < frames_ ? pcm_[frame * channels_ + channel] : 0;
}

int TimeStretch::mono(std::int64_t frame) const {
    return channels_ > 1 ? (sample(frame, 0) + sample(frame, 1)) / 2 : sample(frame, 0);
}

// 敲擊強度：高頻能量突然上升的程度，每 kOnsetBlock 格一個值
void TimeStretch::findOnsets() {
    float previous = 0.0f;
    for (std::int64_t from = 0; from < frames_; from += kOnsetBlock) {
        float energy = 0.0f;
        for (std::int64_t i = from; i < from + kOnsetBlock; ++i) {
            const float d = static_cast<float>(mono(i) - mono(i - 1));
            energy += d * d;
        }
        energy = std::sqrt(energy);
        onsets_.push_back(std::max(0.0f, energy - previous * 1.5f));
        previous = energy;
    }
}

// 從 start 開始的一段（淡入 + 淡出）能完整保留多少敲擊聲
double TimeStretch::onsetsKept(std::int64_t start) const {
    double sum = 0.0;
    for (std::int64_t b = std::max<std::int64_t>(0, start / kOnsetBlock);
         b < static_cast<std::int64_t>(onsets_.size()) && b * kOnsetBlock < start + 2 * hop_; ++b) {
        const std::int64_t at = b * kOnsetBlock - start;
        if (at < 0) continue;
        const std::int64_t rising = at < hop_ ? at : 2 * hop_ - 1 - at;
        sum += onsets_[static_cast<std::size_t>(b)] * fadeIn_[static_cast<std::size_t>(rising)];
    }
    return sum;
}

// 選擇與前一段的自然延續最相似（正規化互相關）、又不漏掉敲擊聲的起點
std::int64_t TimeStretch::bestMatch(std::int64_t around) const {
    double reference = 1.0;
    for (std::int64_t i = 0; i < hop_; i += 2) {
        const double a = mono(continuation_ + i);
        reference += a * a;
    }
    double strongest = 1.0;
    if (speed_ > 1.0)  // 加速時才會有內容被略過
        for (std::int64_t d = -tolerance_; d <= tolerance_; d += kOnsetBlock)
            strongest = std::max(strongest, onsetsKept(around + d));
    auto score = [&](std::int64_t start) {
        double cross = 0.0, energy = 1.0;
        for (std::int64_t i = 0; i < hop_; i += 2) {
            const double a = mono(continuation_ + i), b = mono(start + i);
            cross += a * b;
            energy += b * b;
        }
        const double onset = speed_ > 1.0 ? onsetsKept(start) / strongest : 0.0;
        return cross / std::sqrt(energy * reference) + kOnsetWeight * onset;
    };
    std::int64_t best = around;
    double bestScore = score(around);
    auto consider = [&](std::int64_t start) {
        const double s = score(start);
        if (s > bestScore) {
            bestScore = s;
            best = start;
        }
    };
    for (std::int64_t d = -tolerance_; d <= tolerance_; d += kCoarse) consider(around + d);
    const std::int64_t coarse = best;
    for (std::int64_t d = 1 - kCoarse; d < kCoarse; ++d) consider(coarse + d);
    return best;
}

void TimeStretch::nextHop() {
    if (!stretching_) {
        stretching_ = true;
        continuation_ = std::llround(position_);
    }
    // 每段會播放兩個 hop（淡入、淡出），讓它的中點落在理想位置
    const double ideal = position_ + static_cast<double>(hop_) * (speed_ - 1.0);
    const std::int64_t start = bestMatch(std::llround(ideal));
    for (std::int64_t i = 0; i < hop_; ++i) {
        const float in = fadeIn_[static_cast<std::size_t>(i)];
        for (int c = 0; c < channels_; ++c) {
            const float v = static_cast<float>(sample(continuation_ + i, c)) * (1.0f - in) +
                            static_cast<float>(sample(start + i, c)) * in;
            hopOut_[static_cast<std::size_t>(i * channels_ + c)] =
                static_cast<std::int16_t>(std::lround(std::clamp(v, -32768.0f, 32767.0f)));
        }
    }
    continuation_ = start + hop_;
    hopUsed_ = 0;
}

std::size_t TimeStretch::read(std::int16_t* out, std::size_t count) {
    std::size_t done = 0;
    while (done < count && position_ < static_cast<double>(frames_)) {
        if (!stretching_ && speed_ == 1.0) {
            const std::int64_t from = std::llround(position_);
            const std::size_t n = static_cast<std::size_t>(std::min<std::int64_t>(
                static_cast<std::int64_t>(count - done), frames_ - from));
            if (n == 0) break;
            std::copy_n(pcm_ + from * channels_, n * static_cast<std::size_t>(channels_),
                        out + done * static_cast<std::size_t>(channels_));
            position_ = static_cast<double>(from) + static_cast<double>(n);
            done += n;
            continue;
        }
        if (hopUsed_ >= static_cast<std::size_t>(hop_)) nextHop();
        const std::size_t n = std::min(count - done, static_cast<std::size_t>(hop_) - hopUsed_);
        std::copy_n(hopOut_.data() + hopUsed_ * static_cast<std::size_t>(channels_),
                    n * static_cast<std::size_t>(channels_),
                    out + done * static_cast<std::size_t>(channels_));
        hopUsed_ += n;
        position_ += static_cast<double>(n) * speed_;
        done += n;
    }
    return done;
}
