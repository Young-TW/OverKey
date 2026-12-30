#include "mods.h"

#include <algorithm>
#include <cstdio>

void Mods::stepRate(int dir) {
    ratePercent = std::clamp(ratePercent + dir * 5, static_cast<int>(kRateMin * 100),
                             static_cast<int>(kRateMax * 100));
}

ScoreGroup Mods::scoreGroup() const { return {rate(), ""}; }

std::string Mods::label() const {
    std::string s;
    if (rateChanged()) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.2fx", rate());
        s = buf;
    }
    return s;
}
