#ifndef CALIBRATION_H
#define CALIBRATION_H

#include <optional>
#include <vector>

#include "scores.h"

// 依最近幾場的打擊誤差推算 audio offset。每場各自推得「當時的 offset − 平均誤差」，
// 取依樣本數加權的中位數，偶爾打壞的一場不會帶偏結果；只看最近幾場，換耳機後很快跟上。
// 有效場次不足時無值。
std::optional<int> suggestAudioOffset(const std::vector<ScoreRecord>& plays);

#endif
