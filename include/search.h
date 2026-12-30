#ifndef SEARCH_H
#define SEARCH_H

#include <cstdint>
#include <string>
#include <vector>

#include "library.h"

// 選單搜尋。以空白分隔，全部條件都要符合：
//   一般文字          標籤包含該字（不分大小寫）
//   欄位 運算子 數值   例如 star>4 keys=7 length<3:00 notes>=1000 acc<95 grade>=A qd<20 played<7
// 運算子為 > < >= <= =（或 :）。played 為距上次遊玩的天數。
class SearchQuery {
public:
    SearchQuery() = default;
    explicit SearchQuery(const std::string& text);

    // row.metrics 尚未算出所需資料時視為不符合
    bool matches(const SortRow& row, int keyCount, std::int64_t now) const;
    bool usesMetrics() const;  // 結果會隨背景分析進度改變

private:
    enum class Field { Text, Star, QuaverDiff, Keys, Length, Notes, Accuracy, Grade, Played };
    enum class Op { Less, LessEqual, Equal, GreaterEqual, Greater };
    struct Term {
        Field field = Field::Text;
        Op op = Op::Equal;
        double value = 0.0;
        double step = 0.0;  // Equal 的容許範圍 [value, value + step)
        std::string text;
    };
    static bool parseTerm(const std::string& token, Term& out);

    std::vector<Term> terms_;
};

#endif
