#ifndef APP_ENTRY_H
#define APP_ENTRY_H

#include <string>
#include <vector>

#include "library.h"
#include "map_import.h"
#include "metric_cache.h"
#include "scores.h"
#include "ui_common.h"

struct Entry {
    fs::path path;
    std::string label;
    MapMetrics metrics;  // 延遲載入排序指標（摘要／難度），背景執行緒補齊
    int keyCount = 0;    // 掃描時探測得知（鍵數篩選用）
    std::string hash;    // 譜面內容雜湊（成績的 key）
};

std::vector<Entry> scanMaps(const fs::path& dir, MenuCache& cache, ScoreBook& scores);

// 撈背景匯入器新解出的譜面插進清單（保留目前選取項），供選單迴圈每幀呼叫。
void ingestNewMaps(MapImporter& importer, const fs::path& dir, std::vector<Entry>& entries,
                   int& selected, MenuCache& cache, ScoreBook& scores);

#endif
