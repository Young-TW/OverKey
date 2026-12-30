#include "practice.h"

#include <algorithm>

void PracticeRange::moveFrom(double deltaMs) {
    fromMs = std::clamp(fromMs + deltaMs, 0.0, std::max(0.0, toMs - kMinLengthMs));
}

void PracticeRange::moveTo(double deltaMs, double endMs) {
    const double lowest = fromMs + kMinLengthMs;
    toMs = std::clamp(toMs + deltaMs, lowest, std::max(lowest, endMs));
}

double mapEndMs(const Beatmap& map) {
    int end = 0;
    for (const ManiaNote& n : map.notes) end = std::max({end, n.startTime, n.endTime});
    return end;
}

PracticeRange densestRange(const Beatmap& map, double lengthMs) {
    std::vector<int> times;
    for (const ManiaNote& n : map.notes) times.push_back(n.startTime);
    std::sort(times.begin(), times.end());
    std::size_t best = 0, bestCount = 0, end = 0;
    for (std::size_t i = 0; i < times.size(); ++i) {
        while (end < times.size() && times[end] < times[i] + lengthMs) ++end;
        if (end - i > bestCount) {
            bestCount = end - i;
            best = i;
        }
    }
    PracticeRange r;
    if (!times.empty()) r.fromMs = std::max(0, times[best]);
    r.toMs = r.fromMs + lengthMs;
    r.moveTo(0.0, mapEndMs(map));
    return r;
}

Beatmap clipToRange(const Beatmap& map, const PracticeRange& range) {
    Beatmap out = map;
    out.notes.erase(std::remove_if(out.notes.begin(), out.notes.end(),
                                   [&](const ManiaNote& n) {
                                       return n.startTime < range.fromMs ||
                                              n.startTime > range.toMs;
                                   }),
                    out.notes.end());
    return out;
}
