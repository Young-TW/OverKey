#ifndef PRACTICE_H
#define PRACTICE_H

#include "map.h"

// 練習模式的循環段落（歌曲時間 ms）
struct PracticeRange {
    static constexpr double kMinLengthMs = 1000.0;
    double fromMs = 0.0;
    double toMs = 0.0;

    void moveFrom(double deltaMs);            // 移動起點，保持最短長度
    void moveTo(double deltaMs, double endMs);  // 移動終點，不超過 endMs
};

double mapEndMs(const Beatmap& map);  // 最後一個音符（含長押尾）的時間

// 音符最密集的一段，作為預設練習範圍
PracticeRange densestRange(const Beatmap& map, double lengthMs = 15000.0);

// 只保留起點落在範圍內的音符；變速資料不變
Beatmap clipToRange(const Beatmap& map, const PracticeRange& range);

#endif
