#include "scroll.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace {

// 佔用時間最長的一拍長度；osu! 與 Quaver 都以它作為 1.0 倍的基準
double commonBeatLength(const Beatmap& map) {
    double last = 0.0;
    for (const ManiaNote& n : map.notes)
        last = std::max<double>(last, std::max(n.startTime, n.endTime));
    std::map<double, double> durations;
    const auto& points = map.timingPoints;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (points[i].time > last) break;
        const double from = i == 0 ? 0.0 : points[i].time;
        const double to = i + 1 < points.size() ? std::min(points[i + 1].time, last) : last;
        durations[std::round(points[i].beatLength * 1000.0) / 1000.0] += to - from;
    }
    double best = points.front().beatLength, longest = -1.0;
    for (const auto& [beat, duration] : durations)
        if (duration > longest) {
            longest = duration;
            best = beat;
        }
    return best;
}

}  // namespace

ScrollMap::ScrollMap(const Beatmap& map) {
    struct Change {
        double time, speed;
    };
    std::vector<Change> changes;
    const auto& bpm = map.timingPoints;
    const auto& sv = map.scrollPoints;
    if (map.bpmAffectsScroll && !bpm.empty()) {
        // BPM 變化會改變捲動速度，且把 SV 重設為 1（同時刻另有 SV 時以該 SV 為準）
        const double base = commonBeatLength(map);
        double beat = bpm.front().beatLength, multiplier = 1.0;
        std::size_t b = 0, s = 0;
        while (b < bpm.size() || s < sv.size()) {
            const bool takeBpm =
                b < bpm.size() && (s >= sv.size() || bpm[b].time <= sv[s].time);
            const double time = takeBpm ? bpm[b].time : sv[s].time;
            if (takeBpm) {
                beat = bpm[b++].beatLength;
                multiplier = 1.0;
            } else {
                multiplier = sv[s++].multiplier;
            }
            changes.push_back({time, multiplier * base / beat});
        }
        initialSpeed_ = changes.front().speed;
    } else {
        initialSpeed_ = map.initialScroll;
        for (const ScrollPoint& p : sv) changes.push_back({p.time, p.multiplier});
    }

    double time = 0.0, position = 0.0, speed = initialSpeed_;
    bool constant = std::abs(initialSpeed_ - 1.0) < 1e-6;
    if (initialSpeed_ < 0.0) monotonic_ = false;
    for (const Change& c : changes) {
        position += (c.time - time) * speed;
        time = c.time;
        speed = c.speed;
        if (speed < 0.0) monotonic_ = false;
        if (std::abs(speed - 1.0) > 1e-6) constant = false;
        if (!segments_.empty() && segments_.back().time == time) segments_.back().speed = speed;
        else segments_.push_back({time, position, speed});
    }
    if (constant) segments_.clear();
    else if (segments_.empty()) segments_.push_back({0.0, 0.0, initialSpeed_});
}

double ScrollMap::at(double timeMs) const {
    if (segments_.empty()) return timeMs;
    const auto it = std::upper_bound(segments_.begin(), segments_.end(), timeMs,
                                     [](double t, const Segment& s) { return t < s.time; });
    if (it == segments_.begin())
        return it->position - (it->time - timeMs) * initialSpeed_;
    const Segment& s = *(it - 1);
    return s.position + (timeMs - s.time) * s.speed;
}

NotePositions::NotePositions(const std::vector<ManiaNote>& notes, const ScrollMap& scroll) {
    head.reserve(notes.size());
    tail.reserve(notes.size());
    for (const ManiaNote& n : notes) {
        head.push_back(scroll.at(n.startTime));
        tail.push_back(scroll.at(std::max(n.startTime, n.endTime)));
    }
}
