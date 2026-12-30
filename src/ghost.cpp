#include "ghost.h"

#include <algorithm>

Ghost::Ghost(const Beatmap& original, const Replay& replay) {
    PlaySession session{replay.mods.apply(original, replay.seed).notes, replay.mods.playRules()};
    // 按住到尾的長押在尾端得分，沒有對應的按鍵事件，須另外推進到那一刻
    std::vector<double> ends;
    for (const ManiaNote& n : session.notes())
        if (n.endTime > 0) ends.push_back(n.endTime);
    std::sort(ends.begin(), ends.end());

    auto record = [&](double timeMs) {
        if (steps_.empty() ? session.score() > 0 : session.score() != steps_.back().score)
            steps_.push_back({timeMs, session.score()});
    };
    auto advanceEnds = [&, next = std::size_t{0}](double until) mutable {
        for (; next < ends.size() && ends[next] <= until; ++next) {
            session.advance(ends[next]);
            record(ends[next]);
        }
    };
    for (const ReplayEvent& e : replay.events) {
        advanceEnds(e.timeMs);
        session.advance(e.timeMs);
        if (e.press) session.press(e.lane, e.timeMs);
        else session.release(e.lane, e.timeMs);
        record(e.timeMs);
    }
    advanceEnds(session.songEndMs());
}

int Ghost::scoreAt(double timeMs) const {
    const auto it = std::upper_bound(steps_.begin(), steps_.end(), timeMs,
                                     [](double t, const Step& s) { return t < s.timeMs; });
    return it == steps_.begin() ? 0 : (it - 1)->score;
}
