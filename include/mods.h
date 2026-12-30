#ifndef MODS_H
#define MODS_H

#include <string>

#include "map.h"
#include "play.h"
#include "scores.h"

enum class JudgeLevel { Easy, Normal, Hard };

// 本次遊玩的修改項目。judge 與 judgeReleases 會存進設定檔，其餘每次啟動恢復預設
struct Mods {
    static constexpr double kRateMin = 0.5;
    static constexpr double kRateMax = 2.0;

    int ratePercent = 100;  // 以整數百分比儲存，避免浮點累積誤差
    bool autoPlay = false;
    bool mirror = false;
    bool random = false;    // 隨機重排軌道
    bool noLongNotes = false;
    bool hidden = false;    // 音符接近判定線前消失
    bool failing = false;   // 血量歸零即結束
    bool judgeReleases = false;  // 長押尾端依放開時機判定
    JudgeLevel judge = JudgeLevel::Normal;  // OverKey 自身的判定窗；不影響 pp / rating

    double rate() const { return ratePercent / 100.0; }
    bool rateChanged() const { return ratePercent != 100; }
    void stepRate(int dir);  // ±0.05x

    Beatmap apply(const Beatmap& map, unsigned seed) const;  // seed 決定隨機軌道排列

    PlayRules playRules() const;
    ScoreGroup scoreGroup() const;
    std::string displayTags() const;  // 不影響計分的項目，例如 "MR HD"
    std::string label() const;        // 全部標籤，例如 "1.50x NLN MR"；無修改時為空
};

// 套用會改變難度的規則（No LN），得到計算難度用的譜面
Beatmap applyRules(const Beatmap& map, const ScoreGroup& group);

// 成績範圍的標籤，例如 "1.50x NLN"；預設範圍為空字串
std::string groupLabel(const ScoreGroup& group);

#endif
