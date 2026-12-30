#ifndef SCROLL_H
#define SCROLL_H

#include <vector>

#include "map.h"

// 時間 → 捲動位置（SV / BPM 變速）。兩個時間點的位置差即為音符與判定線的距離，
// 單位為「等速捲動時的毫秒」；倍率恆為 1 時位置等於時間。
class ScrollMap {
public:
    ScrollMap() = default;  // 等速
    explicit ScrollMap(const Beatmap& map);  // 預設群組
    ScrollMap(double initialSpeed, const std::vector<ScrollPoint>& changes);

    double at(double timeMs) const;
    bool constant() const { return segments_.empty(); }
    // 沒有倒退捲動：位置隨時間遞增，可依時間提早結束掃描
    bool monotonic() const { return monotonic_; }

private:
    struct Segment {
        double time, position, speed;
    };
    std::vector<Segment> segments_;
    double initialSpeed_ = 1.0;
    bool monotonic_ = true;
};

// 整張譜面的捲動：預設群組與各 timing group
class ScrollField {
public:
    // 某一時刻、某一群組的狀態
    struct View {
        double position = 0.0;
        double factor = 1.0;
        double distance(double notePosition) const { return (notePosition - position) * factor; }
    };

    ScrollField() : groups_(1) {}  // 等速
    explicit ScrollField(const Beatmap& map);

    const ScrollMap& group(int index) const { return groups_[index_(index)].map; }
    void viewAt(double timeMs, std::vector<View>& out) const;  // out[n] = 群組 n
    // 全部音符的位置隨時間遞增，可依時間提早結束掃描
    bool ordered() const;
    int groupOf(const ManiaNote& n) const { return static_cast<int>(index_(n.scrollGroup)); }

private:
    struct Group {
        ScrollMap map;
        std::vector<ScrollPoint> factors;
    };
    // 關閉變速時只有一組，所有音符都用它
    std::size_t index_(int g) const {
        return g >= 0 && g < static_cast<int>(groups_.size()) ? static_cast<std::size_t>(g) : 0;
    }
    std::vector<Group> groups_;
};

// 每個音符頭尾的捲動位置，與 notes 同順序
struct NotePositions {
    std::vector<double> head, tail;
    NotePositions() = default;
    NotePositions(const std::vector<ManiaNote>& notes, const ScrollField& field);
};

#endif
