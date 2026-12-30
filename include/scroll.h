#ifndef SCROLL_H
#define SCROLL_H

#include <vector>

#include "map.h"

// 時間 → 捲動位置（SV / BPM 變速）。兩個時間點的位置差即為音符與判定線的距離，
// 單位為「等速捲動時的毫秒」；倍率恆為 1 時位置等於時間。
class ScrollMap {
public:
    ScrollMap() = default;  // 等速
    explicit ScrollMap(const Beatmap& map);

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

// 每個音符頭尾的捲動位置，與 notes 同順序
struct NotePositions {
    std::vector<double> head, tail;
    NotePositions() = default;
    NotePositions(const std::vector<ManiaNote>& notes, const ScrollMap& scroll);
};

#endif
