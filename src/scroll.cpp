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

namespace {

// 全域變速點併入群組；同時刻以全域的為準
std::vector<ScrollPoint> merged(std::vector<ScrollPoint> points,
                                const std::vector<ScrollPoint>& global) {
    points.insert(points.end(), global.begin(), global.end());
    std::stable_sort(points.begin(), points.end(),
                     [](const ScrollPoint& a, const ScrollPoint& b) { return a.time < b.time; });
    return points;
}

double factorAt(const std::vector<ScrollPoint>& factors, double timeMs) {
    if (factors.empty()) return 1.0;
    const auto next = std::upper_bound(factors.begin(), factors.end(), timeMs,
                                       [](double t, const ScrollPoint& p) { return t < p.time; });
    if (next == factors.begin()) return 1.0;  // 同官方：第一個時間點之前不縮放
    const ScrollPoint& from = *(next - 1);
    if (next == factors.end()) return from.multiplier;
    return from.multiplier + (next->multiplier - from.multiplier) * (timeMs - from.time) /
                                 (next->time - from.time);
}

}  // namespace

ScrollMap::ScrollMap(const Beatmap& map) {
    std::vector<ScrollPoint> changes;
    double initial = map.initialScroll;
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
        initial = changes.front().multiplier;
    } else {
        changes = sv;
    }
    *this = ScrollMap{initial, merged(std::move(changes), map.globalScroll.velocities)};
}

ScrollMap::ScrollMap(double initialSpeed, const std::vector<ScrollPoint>& changes)
    : initialSpeed_(initialSpeed) {
    double time = 0.0, position = 0.0, speed = initialSpeed_;
    bool constant = std::abs(initialSpeed_ - 1.0) < 1e-6;
    if (initialSpeed_ < 0.0) monotonic_ = false;
    for (const ScrollPoint& c : changes) {
        position += (c.time - time) * speed;
        time = c.time;
        speed = c.multiplier;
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

ScrollField::ScrollField(const Beatmap& map) {
    groups_.push_back({ScrollMap{map}, merged(map.scrollFactors, map.globalScroll.factors)});
    for (const ScrollGroup& g : map.scrollGroups)
        groups_.push_back({ScrollMap{g.initialSpeed, merged(g.velocities, map.globalScroll.velocities)},
                           merged(g.factors, map.globalScroll.factors)});
}

void ScrollField::viewAt(double timeMs, std::vector<View>& out) const {
    out.clear();
    for (const Group& g : groups_) out.push_back({g.map.at(timeMs), factorAt(g.factors, timeMs)});
}

bool ScrollField::ordered() const {
    return groups_.size() == 1 && groups_[0].map.monotonic() && groups_[0].factors.empty();
}

NotePositions::NotePositions(const std::vector<ManiaNote>& notes, const ScrollField& field) {
    head.reserve(notes.size());
    tail.reserve(notes.size());
    for (const ManiaNote& n : notes) {
        const ScrollMap& scroll = field.group(n.scrollGroup);
        head.push_back(scroll.at(n.startTime));
        tail.push_back(scroll.at(std::max(n.startTime, n.endTime)));
    }
}
