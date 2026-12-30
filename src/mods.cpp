#include "mods.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <sstream>
#include <vector>

namespace {

constexpr const char* kNoLnTag = "NLN";

void append(std::string& s, const std::string& tag) {
    if (tag.empty()) return;
    if (!s.empty()) s += ' ';
    s += tag;
}

bool hasTag(const std::string& tags, const std::string& tag) {
    std::istringstream ss(tags);
    for (std::string t; ss >> t;)
        if (t == tag) return true;
    return false;
}

void removeLongNotes(Beatmap& map) {
    for (ManiaNote& n : map.notes) n.endTime = -1;
}

}  // namespace

void Mods::stepRate(int dir) {
    ratePercent = std::clamp(ratePercent + dir * 5, static_cast<int>(kRateMin * 100),
                             static_cast<int>(kRateMax * 100));
}

Beatmap Mods::apply(const Beatmap& map, unsigned seed) const {
    Beatmap out = map;
    if (noLongNotes) removeLongNotes(out);
    std::vector<int> lanes(static_cast<std::size_t>(map.keyCount));
    std::iota(lanes.begin(), lanes.end(), 0);
    // 刮盤軌留在原位（同 Quaver）
    const auto last = lanes.end() - (map.hasScratch ? 1 : 0);
    const std::size_t movable = static_cast<std::size_t>(last - lanes.begin());
    if (random) {  // 自行洗牌：std::shuffle 的結果隨標準庫而異，重播需要可重現
        for (std::size_t i = movable - 1; i > 0; --i) {
            seed = seed * 1103515245u + 12345u;
            std::swap(lanes[i], lanes[(seed >> 16) % (i + 1)]);
        }
    }
    if (mirror) std::reverse(lanes.begin(), last);
    for (ManiaNote& n : out.notes) n.column = lanes[static_cast<std::size_t>(n.column)];
    return out;
}

PlayRules Mods::playRules() const {
    PlayRules r;
    r.rate = rate();
    r.judgeReleases = judgeReleases;
    r.windowScale = judge == JudgeLevel::Easy ? 1.4 : (judge == JudgeLevel::Hard ? 0.7 : 1.0);
    return r;
}

ScoreGroup Mods::scoreGroup() const {
    ScoreGroup g{rate(), ""};
    if (noLongNotes) append(g.rules, kNoLnTag);
    if (judgeReleases) append(g.rules, "LNR");
    if (judge == JudgeLevel::Easy) append(g.rules, "EASY");
    if (judge == JudgeLevel::Hard) append(g.rules, "HARD");
    return g;
}

std::string Mods::displayTags() const {
    std::string s;
    if (mirror) append(s, "MR");
    if (random) append(s, "RD");
    if (hidden) append(s, "HD");
    return s;
}

std::string Mods::label() const {
    std::string s = groupLabel(scoreGroup());
    append(s, displayTags());
    return s;
}

Beatmap applyRules(const Beatmap& map, const ScoreGroup& group) {
    Beatmap out = map;
    if (hasTag(group.rules, kNoLnTag)) removeLongNotes(out);
    return out;
}

std::string groupLabel(const ScoreGroup& group) {
    std::string s;
    if (std::abs(group.rate - 1.0) > 1e-3) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.2fx", group.rate);
        s = buf;
    }
    append(s, group.rules);
    return s;
}
