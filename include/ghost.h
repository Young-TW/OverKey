#ifndef GHOST_H
#define GHOST_H

#include <vector>

#include "map.h"
#include "replay.h"

// 重播在各時刻的分數，供遊玩中即時比分
class Ghost {
public:
    Ghost() = default;
    Ghost(const Beatmap& original, const Replay& replay);

    bool empty() const { return steps_.empty(); }
    int scoreAt(double timeMs) const;

private:
    struct Step {
        double timeMs;
        int score;
    };
    std::vector<Step> steps_;
};

#endif
