#ifndef MODS_H
#define MODS_H

#include <string>

#include "scores.h"

// 本次遊玩的修改項目（不存檔，每次啟動恢復預設）
struct Mods {
    static constexpr double kRateMin = 0.5;
    static constexpr double kRateMax = 2.0;

    int ratePercent = 100;  // 以整數百分比儲存，避免浮點累積誤差
    bool autoPlay = false;

    double rate() const { return ratePercent / 100.0; }
    bool rateChanged() const { return ratePercent != 100; }
    void stepRate(int dir);  // ±0.05x

    ScoreGroup scoreGroup() const;
    std::string label() const;  // 例如 "1.50x"；沒有任何修改時為空
};

#endif
