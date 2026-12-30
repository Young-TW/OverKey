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

// 一次練習的設定；遊玩中可調整，結束後帶回設定畫面
struct Practice {
    static constexpr double kTargets[] = {0.0, 85.0, 90.0, 92.0, 94.0, 95.0, 96.0, 97.0, 98.0, 99.0};

    PracticeRange range;
    int ratePercent = 100;
    double targetAccuracy = 0.0;  // 一輪達到此準度就加速一級；0 = 不自動加速

    void stepTarget(int dir);
};

double mapEndMs(const Beatmap& map);  // 最後一個音符（含長押尾）的時間

// 音符最密集的一段，作為預設練習範圍
PracticeRange densestRange(const Beatmap& map, double lengthMs = 15000.0);

// 只保留起點落在範圍內的音符；變速資料不變
Beatmap clipToRange(const Beatmap& map, const PracticeRange& range);

#endif
