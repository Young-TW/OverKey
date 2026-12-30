// 難度與 pp / rating 的數學核心，移植自：
//   https://github.com/Quaver/Quaver.API（MPL-2.0）
//   https://github.com/ppy/osu（MIT）
// 目標是與官方輸出一致，因此上游看似 bug 的行為也原樣保留。
// 本檔須以 -ffp-contract=off 編譯：C# 不會把乘加合併成 FMA。

#include "pp.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

namespace {

// ---- Quaver（StrainConstantsKeys 預設值）----
constexpr float kLnEndThresholdMs = 42.0f;
constexpr float kChordClumpToleranceMs = 8.0f;

struct Curve {
    float lower, upper, max, exp;
};
constexpr Curve kSJack{40, 320, 68, 1.17f};
constexpr Curve kTJack{40, 330, 70, 1.14f};
constexpr Curve kRoll{30, 230, 55, 1.13f};
constexpr Curve kBracket{30, 230, 56, 1.13f};

constexpr float kLnBaseMult = 0.6f, kLnLayerTolerance = 60.0f, kLnLayerThreshold = 93.7f;
constexpr float kLnReleaseAfter = 1.0f, kLnReleaseBefore = 1.3f, kLnTap = 1.05f;

constexpr float kVibroDuration = 88.2f, kVibroTolerance = 88.2f;
constexpr float kVibroMult = 0.75f, kVibroLengthMult = 0.3f, kVibroMaxLength = 6.0f;

constexpr float kRollRatioTolerance = 2.0f, kRollRatioMult = 0.25f;
constexpr float kRollLengthMult = 0.6f, kRollMaxLength = 14.0f;

enum class QHand { Left, Right };
enum class QAction { None, SimpleJack, TechnicalJack, Roll, Bracket };

constexpr int kThumb = 16;  // Index=1 Middle=2 Ring=4 Pinkie=8

struct QHit {
    int finger = 0;
    float lnMult = 1.0f;
};

struct QData {
    std::array<QHit, 5> hits{};  // 同手和弦；手指不重複，至多 5 個
    int hitCount = 0;
    int next = -1;  // 同手下一個資料點（pool 索引）
    float startTime = 0, endTime = 0;
    float coeff = 1.0f;
    float manipMult = 1.0f;  // roll 與 jack manipulation 共用（上游把 jack 也寫進 roll 欄位）
    float totalStrain = 0.0f;
    QHand hand = QHand::Right;
    QAction action = QAction::None;
    float actionDurMs = 0.0f;
    int fingerState = 0;
};

int laneToFinger(int column, int keyCount) {
    const int lane = column + 1;
    const int half = keyCount / 2;
    if (keyCount == 10) {  // 中間兩軌由兩手拇指負責
        if (lane == half || lane == half + 1) return kThumb;
        return lane < half ? 1 << (half - 1 - lane) : 1 << (lane - (half + 2));
    }
    if (lane <= half) return 1 << (half - lane);
    if (keyCount % 2 == 0) return 1 << (lane - (half + 1));
    if (lane == half + 1) return kThumb;
    return 1 << (lane - (half + 2));
}

QHand laneToHand(int column, int keyCount, QHand assumeHand) {
    const int half = keyCount / 2;
    if (column < half) return QHand::Left;
    if (keyCount % 2 == 1 && column == half) return assumeHand;
    return QHand::Right;
}

class Qss {
public:
    Qss(const std::vector<ManiaNote>& notes, int keyCount, float rate)
        : notes_(notes), keyCount_(keyCount), rate_(rate) {
        for (const ManiaNote& n : notes_)
            mapLength_ = std::max(mapLength_, std::max(n.startTime, n.endTime));
        pool_.reserve(notes_.size() * (keyCount % 2 == 0 ? 1 : 2));
        avgDensity_ = 1000.0f * static_cast<float>(notes_.size()) /
                      (static_cast<float>(mapLength_) * (-0.5f * rate_ + 1.5f));
    }

    // 奇數鍵數會呼叫兩次。上游不清空清單：第二次把整份音符再接在後面，
    // 並沿用前一次的合併結果、倍率與累積 strain。
    float compute(QHand assumeHand) {
        addNotes(assumeHand);
        mergeChords();
        computeFingerActions();
        computeRollManipulation();
        computeJackManipulation();
        computeLnMultiplier();
        return overallDifficulty();
    }

private:
    void addNotes(QHand assumeHand) {
        for (const ManiaNote& n : notes_) {
            if (n.column >= keyCount_) continue;  // 刮盤軌只計入密度，不計入難度
            QData d;
            d.hits[0].finger = laneToFinger(n.column, keyCount_);
            d.hitCount = 1;
            d.startTime = static_cast<float>(n.startTime) / rate_;
            d.endTime = static_cast<float>(std::max(n.endTime, 0)) / rate_;
            d.hand = laneToHand(n.column, keyCount_, assumeHand);
            list_.push_back(static_cast<int>(pool_.size()));
            pool_.push_back(d);
        }
    }

    void mergeChords() {
        for (std::size_t i = 0; i + 1 < list_.size(); ++i) {
            QData& cur = pool_[list_[i]];
            for (std::size_t j = i + 1; j < list_.size(); ++j) {
                const QData& other = pool_[list_[j]];
                const float msDiff = other.startTime - cur.startTime;
                if (msDiff > kChordClumpToleranceMs) break;
                if (std::fabs(msDiff) > kChordClumpToleranceMs || cur.hand != other.hand)
                    continue;
                for (int k = 0; k < other.hitCount; ++k) {
                    const auto end = cur.hits.begin() + cur.hitCount;
                    const bool stacked = std::any_of(cur.hits.begin(), end, [&](const QHit& h) {
                        return h.finger == other.hits[k].finger;
                    });
                    if (!stacked) cur.hits[cur.hitCount++] = other.hits[k];
                }
                // 上游移除後 j 照常遞增，會跳過補位的元素
                list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(j));
            }
        }
        for (const int idx : list_) {
            QData& d = pool_[idx];
            for (int k = 0; k < d.hitCount; ++k) d.fingerState |= d.hits[k].finger;
        }
    }

    float coefficient(float duration, const Curve& c) const {
        const float ratio = std::max(0.0f, 1.0f - (duration - c.lower) / (c.upper - c.lower));
        if (ratio == 0.0f && avgDensity_ < 4.0f) {
            if (avgDensity_ < 1.0f) return 0.4f;
            return avgDensity_ * 0.266f + 0.134f;
        }
        return 1.0f + (c.max - 1.0f) * static_cast<float>(std::pow(static_cast<double>(ratio),
                                                                   static_cast<double>(c.exp)));
    }

    void computeFingerActions() {
        for (std::size_t i = 0; i + 1 < list_.size(); ++i) {
            QData& cur = pool_[list_[i]];
            for (std::size_t j = i + 1; j < list_.size(); ++j) {
                const QData& nxt = pool_[list_[j]];
                if (cur.hand != nxt.hand || nxt.startTime <= cur.startTime) continue;

                const bool chord = cur.hitCount > 1 || nxt.hitCount > 1;
                const bool sameState = cur.fingerState == nxt.fingerState;
                cur.next = list_[j];
                cur.actionDurMs = nxt.startTime - cur.startTime;
                if (!chord && !sameState) {
                    cur.action = QAction::Roll;
                    cur.coeff = coefficient(cur.actionDurMs, kRoll);
                } else if (sameState) {
                    cur.action = QAction::SimpleJack;
                    cur.coeff = coefficient(cur.actionDurMs, kSJack);
                } else if ((cur.fingerState & nxt.fingerState) != 0) {
                    cur.action = QAction::TechnicalJack;
                    cur.coeff = coefficient(cur.actionDurMs, kTJack);
                } else {
                    cur.action = QAction::Bracket;
                    cur.coeff = coefficient(cur.actionDurMs, kBracket);
                }
                break;
            }
        }
    }

    void computeRollManipulation() {
        int index = 0;
        for (const int idx : list_) {
            QData& d = pool_[idx];
            bool found = false;
            if (d.next >= 0 && pool_[d.next].next >= 0) {
                const QData& middle = pool_[d.next];
                const QData& last = pool_[middle.next];
                if (d.action == QAction::Roll && middle.action == QAction::Roll &&
                    d.fingerState == last.fingerState) {
                    const float ratio = std::max(d.actionDurMs / middle.actionDurMs,
                                                 middle.actionDurMs / d.actionDurMs);
                    if (ratio >= kRollRatioTolerance) {
                        const float durationMult = 1.0f / (1.0f + (ratio - 1.0f) * kRollRatioMult);
                        const float foundRatio = 1.0f - static_cast<float>(index) /
                                                            kRollMaxLength *
                                                            (1.0f - kRollLengthMult);
                        d.manipMult = durationMult * foundRatio;
                        found = true;
                        if (static_cast<float>(index) < kRollMaxLength) ++index;
                    }
                }
            }
            if (!found && index > 0) --index;
        }
    }

    void computeJackManipulation() {
        int size = 0;
        for (const int idx : list_) {
            QData& d = pool_[idx];
            bool found = false;
            if (d.next >= 0 && d.action == QAction::SimpleJack &&
                pool_[d.next].action == QAction::SimpleJack) {
                const float durationValue =
                    std::min(1.0f, std::max(0.0f, (kVibroDuration + kVibroTolerance -
                                                   d.actionDurMs) /
                                                      kVibroTolerance));
                const float durationMult = 1.0f - durationValue * (1.0f - kVibroMult);
                const float foundRatio = 1.0f - static_cast<float>(size) / kVibroMaxLength *
                                                    (1.0f - kVibroLengthMult);
                d.manipMult = durationMult * foundRatio;
                found = true;
                if (static_cast<float>(size) < kVibroMaxLength) ++size;
            }
            if (!found) size = 0;
        }
    }

    void computeLnMultiplier() {
        for (const int idx : list_) {
            QData& d = pool_[idx];
            if (d.endTime <= d.startTime) continue;
            const float durationValue =
                1.0f - std::min(1.0f, std::max(0.0f, (kLnLayerThreshold + kLnLayerTolerance -
                                                      (d.endTime - d.startTime)) /
                                                         kLnLayerTolerance));
            float mult = 1.0f + durationValue * kLnBaseMult;
            if (d.next >= 0) {
                const QData& nxt = pool_[d.next];
                if (nxt.startTime < d.endTime - kLnEndThresholdMs &&
                    nxt.startTime >= d.startTime + kLnEndThresholdMs) {
                    if (nxt.endTime > d.endTime + kLnEndThresholdMs) mult *= kLnReleaseAfter;
                    else if (nxt.endTime > 0.0f) mult *= kLnReleaseBefore;
                    else mult *= kLnTap;
                }
            }
            for (int k = 0; k < d.hitCount; ++k) d.hits[k].lnMult = mult;
        }
    }

    float overallDifficulty() {
        if (list_.empty()) return 0.0f;

        double sum = 0.0;
        float mapStart = pool_[list_[0]].startTime, mapEnd = 0.0f;
        for (const int idx : list_) {
            QData& d = pool_[idx];
            for (int k = 0; k < d.hitCount; ++k)
                d.totalStrain += d.coeff * d.manipMult * d.hits[k].lnMult;
            d.totalStrain /= static_cast<float>(d.hitCount);
            sum += d.totalStrain;
            mapStart = std::min(mapStart, d.startTime);
            mapEnd = std::max(mapEnd, std::max(d.startTime, d.endTime));
        }
        float difficulty = static_cast<float>(sum / static_cast<double>(list_.size()));

        // 每秒一格取平均 strain
        constexpr float binSize = 1000.0f;
        std::vector<float> binStart;
        for (float t = mapStart; t < mapEnd; t += binSize) binStart.push_back(t);
        const int binCount = static_cast<int>(binStart.size());
        std::vector<double> binSum(binStart.size(), 0.0);
        std::vector<int> binHits(binStart.size(), 0);
        for (const int idx : list_) {
            const QData& d = pool_[idx];
            int b = static_cast<int>((d.startTime - mapStart) / binSize);
            while (b > 0 && (b >= binCount || d.startTime < binStart[b])) --b;
            while (b < binCount && d.startTime >= binStart[b] + binSize) ++b;
            if (b >= binCount) continue;
            binSum[b] += d.totalStrain;
            ++binHits[b];
        }
        std::vector<float> bins(binStart.size(), 0.0f);
        for (int b = 0; b < binCount; ++b)
            if (binHits[b] > 0) bins[b] = static_cast<float>(binSum[b] / binHits[b]);
        if (std::none_of(bins.begin(), bins.end(), [](float s) { return s > 0.0f; })) return 0.0f;

        // continuity：各段相對於最難 40% 平均值的比例；越高代表越少輕鬆段落
        std::vector<float> sorted = bins;
        std::sort(sorted.begin(), sorted.end(), std::greater<float>());
        const std::size_t cutoffCount = sorted.size() * 2 / 5;
        const float cutoff =
            cutoffCount == 0
                ? 0.0f
                : static_cast<float>(std::accumulate(sorted.begin(),
                                                     sorted.begin() +
                                                         static_cast<std::ptrdiff_t>(cutoffCount),
                                                     0.0) /
                                     static_cast<double>(cutoffCount));
        double contSum = 0.0;
        int contCount = 0;
        for (const float s : bins) {
            if (s <= 0.0f) continue;
            contSum += std::sqrt(static_cast<double>(s / cutoff));
            ++contCount;
        }
        const float continuity = static_cast<float>(contSum / contCount);

        constexpr float maxCont = 1.00f, avgCont = 0.85f, minCont = 0.60f;
        constexpr float maxAdj = 1.05f, avgAdj = 1.00f, minAdj = 0.90f;
        if (continuity > avgCont) {
            const float f = 1.0f - (continuity - avgCont) / (maxCont - avgCont);
            difficulty *= std::min(avgAdj, std::max(minAdj, f * (avgAdj - minAdj) + minAdj));
        } else {
            const float f = 1.0f - (continuity - minCont) / (avgCont - minCont);
            difficulty *= std::min(maxAdj, std::max(avgAdj, f * (maxAdj - avgAdj) + avgAdj));
        }

        // 實際遊玩時間不足 60 秒的譜面降權
        const float drainTime = static_cast<float>(binCount) * continuity * binSize;
        difficulty *= static_cast<float>(std::min(
            1.0, std::max(0.75, 0.25 * std::sqrt(static_cast<double>(drainTime / 60000.0f)) +
                                    0.75)));
        return difficulty;
    }

    const std::vector<ManiaNote>& notes_;
    int keyCount_;
    float rate_;
    int mapLength_ = 0;
    float avgDensity_ = 0.0f;
    std::vector<QData> pool_;
    std::vector<int> list_;  // 上游的 StrainSolverData，元素為 pool_ 索引
};

bool startsBefore(const ManiaNote& a, const ManiaNote& b) { return a.startTime < b.startTime; }

// ---- osu!mania ----

// 上游刻意使用舊版 .NET 的不穩定排序；同時間音符的順序會影響星數，必須逐步重現
class LegacySort {
public:
    static void sort(std::vector<ManiaNote>& v) {
        if (!v.empty()) quickSort(v, 0, static_cast<int>(v.size()) - 1, 32);
    }

private:
    using Notes = std::vector<ManiaNote>;

    static void swapIfGreater(Notes& v, int a, int b) {
        if (a != b && startsBefore(v[b], v[a])) std::swap(v[a], v[b]);
    }

    static void quickSort(Notes& v, int left, int right, int depth) {
        do {
            if (depth == 0) {
                heapSort(v, left, right);
                return;
            }
            int i = left, j = right;
            const int middle = i + ((j - i) >> 1);
            swapIfGreater(v, i, middle);
            swapIfGreater(v, i, j);
            swapIfGreater(v, middle, j);
            const ManiaNote pivot = v[middle];
            do {
                while (startsBefore(v[i], pivot)) ++i;
                while (startsBefore(pivot, v[j])) --j;
                if (i > j) break;
                if (i < j) std::swap(v[i], v[j]);
                ++i;
                --j;
            } while (i <= j);
            --depth;
            if (j - left <= right - i) {
                if (left < j) quickSort(v, left, j, depth);
                left = i;
            } else {
                if (i < right) quickSort(v, i, right, depth);
                right = j;
            }
        } while (left < right);
    }

    static void heapSort(Notes& v, int lo, int hi) {
        const int n = hi - lo + 1;
        for (int i = n / 2; i >= 1; --i) downHeap(v, i, n, lo);
        for (int i = n; i > 1; --i) {
            std::swap(v[lo], v[lo + i - 1]);
            downHeap(v, 1, i - 1, lo);
        }
    }

    static void downHeap(Notes& v, int i, int n, int lo) {
        const ManiaNote d = v[lo + i - 1];
        while (i <= n / 2) {
            int child = 2 * i;
            if (child < n && startsBefore(v[lo + child - 1], v[lo + child])) ++child;
            if (!startsBefore(d, v[lo + child - 1])) break;
            v[lo + i - 1] = v[lo + child - 1];
            i = child;
        }
        v[lo + i - 1] = d;
    }
};

int endOf(const ManiaNote& n) { return std::max(n.startTime, n.endTime); }

bool definitelyBigger(double a, double b) { return a - 1.0 > b; }

double decay(double value, double deltaMs, double base) {
    return value * std::pow(base, deltaMs / 1000.0);
}

// ManiaDifficultyCalculator + Strain skill；逐一餵入排序後的音符
class OsuStrain {
public:
    OsuStrain(int keyCount, double rate)
        : rate_(rate), columns_(static_cast<std::size_t>(keyCount)) {}

    void process(const ManiaNote& note, const ManiaNote& last) {
        const double start = note.startTime / rate_;
        const double end = endOf(note) / rate_;
        const double delta = (note.startTime - last.startTime) / rate_;
        Column& col = columns_[static_cast<std::size_t>(note.column)];

        if (!any_) sectionEnd_ = std::ceil(start / kSection) * kSection;
        any_ = true;
        while (start > sectionEnd_) {
            savePeak();
            sectionPeak_ = decay(highestIndividual_, sectionEnd_ - prevStart_, kIndividualDecay) +
                           decay(overall_, sectionEnd_ - prevStart_, kOverallDecay);
            sectionEnd_ += kSection;
        }

        bool overlapping = false;
        double closestEnd = std::abs(end - start);
        double holdFactor = 1.0;
        for (const Column& c : columns_) {
            if (!c.seen) continue;
            const bool startedEarlier = definitelyBigger(start, c.start);
            overlapping |= definitelyBigger(c.end, start) && definitelyBigger(end, c.end) &&
                           startedEarlier;
            if (definitelyBigger(c.end, end) && startedEarlier) holdFactor = 1.25;
            closestEnd = std::min(closestEnd, std::abs(end - c.end));
        }
        const double holdAddition =
            overlapping ? 1.0 / (1.0 + std::exp(0.27 * (30.0 - closestEnd))) : 0.0;

        col.strain = decay(col.strain, col.seen ? start - col.start : start, kIndividualDecay);
        col.strain += 2.0 * holdFactor;
        highestIndividual_ = delta <= 1.0 ? std::max(highestIndividual_, col.strain) : col.strain;
        overall_ = decay(overall_, delta, kOverallDecay) + (1.0 + holdAddition) * holdFactor;
        current_ += highestIndividual_ + overall_ - current_;
        sectionPeak_ = std::max(current_, sectionPeak_);

        col.seen = true;
        col.start = start;
        col.end = end;
        prevStart_ = start;
    }

    double starRating() const {
        double difficulty = 0.0, weight = 1.0;
        bool peakUsed = sectionPeak_ <= 0.0;
        auto add = [&](double strain) {
            difficulty += strain * weight;
            weight *= 0.9;
        };
        for (const double p : peaks_) {
            if (!peakUsed && sectionPeak_ >= p) {
                add(sectionPeak_);
                peakUsed = true;
            }
            add(p);
        }
        if (!peakUsed) add(sectionPeak_);
        return difficulty * 0.018;
    }

private:
    struct Column {
        bool seen = false;
        double start = 0, end = 0, strain = 0;
    };

    void savePeak() {
        if (sectionPeak_ > 0.0)
            peaks_.insert(std::upper_bound(peaks_.begin(), peaks_.end(), sectionPeak_,
                                           std::greater<double>()),
                          sectionPeak_);
    }

    static constexpr double kSection = 400.0;
    static constexpr double kIndividualDecay = 0.125;
    static constexpr double kOverallDecay = 0.30;

    double rate_;
    std::vector<Column> columns_;
    std::vector<double> peaks_;  // 由大到小
    double sectionPeak_ = 0.0, sectionEnd_ = 0.0, prevStart_ = 0.0;
    double highestIndividual_ = 0.0, overall_ = 1.0, current_ = 0.0;
    bool any_ = false;
};

}  // namespace

double quaverDifficulty(const std::vector<ManiaNote>& notes, int keyCount, double rate) {
    if (notes.size() < 2) return 0.0;
    std::vector<ManiaNote> sorted = notes;
    std::stable_sort(sorted.begin(), sorted.end(), startsBefore);
    Qss solver(sorted, keyCount, static_cast<float>(rate));
    if (keyCount % 2 == 0) return solver.compute(QHand::Right);
    const float left = solver.compute(QHand::Left);
    const float right = solver.compute(QHand::Right);
    return (left + right) / 2.0f;
}

double quaverDifficulty(const Beatmap& map, double rate) {
    return quaverDifficulty(map.notes, map.keyCount - (map.hasScratch ? 1 : 0), rate);
}

double quaverAccuracy(const HitCounts& counts) {
    constexpr float kWeights[] = {100.0f, 98.25f, 65.0f, 25.0f, -100.0f, -50.0f};
    float sum = 0.0f;
    int total = 0;
    for (std::size_t i = 0; i < counts.size(); ++i) {
        sum += static_cast<float>(counts[i]) * kWeights[i];
        total += counts[i];
    }
    if (total == 0) return 0.0;
    return std::max(sum / (static_cast<float>(total) * 100.0f), 0.0f) * 100.0f;
}

double quaverRating(double difficulty, double accuracy) {
    return difficulty * std::pow(accuracy / 98.0, 6.0);
}

double osuStarRating(const std::vector<ManiaNote>& notes, int keyCount, double rate) {
    std::vector<ManiaNote> sorted = notes;
    std::stable_sort(sorted.begin(), sorted.end(), startsBefore);
    LegacySort::sort(sorted);
    OsuStrain strain(keyCount, rate);
    for (std::size_t i = 1; i < sorted.size(); ++i) strain.process(sorted[i], sorted[i - 1]);
    return strain.starRating();
}

double osuManiaPP(double starRating, const HitCounts& counts) {
    constexpr int kWeights[] = {320, 300, 200, 100, 50, 0};
    double sum = 0.0, total = 0.0;
    for (std::size_t i = 0; i < counts.size(); ++i) {
        sum += counts[i] * kWeights[i];
        total += counts[i];
    }
    const double acc = total > 0.0 ? std::clamp(sum / (total * 320.0), 0.0, 1.0) : 0.0;
    return 8.0 * std::pow(std::max(starRating - 0.15, 0.05), 2.2) *
           std::max(0.0, 5.0 * acc - 4.0) * (1.0 + 0.1 * std::min(1.0, total / 1500.0));
}

OsuTimedStars::OsuTimedStars(const std::vector<ManiaNote>& notes, int keyCount, double rate) {
    std::vector<ManiaNote> inOrder = notes;
    std::stable_sort(inOrder.begin(), inOrder.end(), startsBefore);
    std::vector<ManiaNote> sorted = inOrder;
    LegacySort::sort(sorted);

    OsuStrain strain(keyCount, rate);
    std::size_t next = 1;
    int latest = 0;
    for (const ManiaNote& n : inOrder) {
        for (; next < sorted.size() && endOf(sorted[next]) <= endOf(n); ++next)
            strain.process(sorted[next], sorted[next - 1]);
        latest = std::max(latest, endOf(n));
        times_.push_back(latest);
        stars_.push_back(strain.starRating());
    }
}

double OsuTimedStars::at(double timeMs) const {
    const auto it = std::upper_bound(times_.begin(), times_.end(), timeMs,
                                     [](double t, int v) { return t < v; });
    return it == times_.begin() ? 0.0 : stars_[static_cast<std::size_t>(it - times_.begin()) - 1];
}

RatingEstimate makeRating(double quaverDiff, double osuStar, const HitCounts& quaver,
                          const HitCounts& osu) {
    RatingEstimate r;
    r.quaverDiff = quaverDiff;
    r.quaverAcc = quaverAccuracy(quaver);
    r.quaverRating = quaverRating(quaverDiff, r.quaverAcc);
    r.osuStar = osuStar;
    r.osuPP = osuManiaPP(osuStar, osu);
    return r;
}
