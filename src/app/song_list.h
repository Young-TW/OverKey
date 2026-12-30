#ifndef APP_SONG_LIST_H
#define APP_SONG_LIST_H

#include <cstdint>
#include <string>
#include <vector>

#include "collections.h"
#include "entry.h"
#include "favorites.h"
#include "mods.h"
#include "scores.h"
#include "ui_common.h"

// 選單清單的檢視狀態；由主程式持有，跨場次保留
struct SongListView {
    SortKey sortKey;
    bool sortAsc;
    int keyFilter;
    bool favoritesOnly;
    std::string collection;  // 只顯示這個收藏分組；空 = 全部
};

// 選單左側的歌曲清單：搜尋、篩選、排序分組與繪製
class SongList {
public:
    SongList(const std::vector<Entry>& entries, int& selected, SongListView& view,
             const ScoreBook& scores, const Favorites& favorites, const Collections& collections,
             const ScoreGroup& group)
        : entries_(entries), selected_(selected), view_(view), scores_(scores),
          favorites_(favorites), collections_(collections), group_(group) {}

    std::string query;  // 搜尋文字，變更後須 markDirty()

    void markDirty() { dirty_ = true; }
    void refresh();      // 清單內容、篩選或排序有變動時重建；沒有則不做事
    void step(int dir);  // 在篩選結果內移動選取（環狀）
    bool empty() const { return filtered_.empty(); }
    int size() const { return static_cast<int>(filtered_.size()); }
    int position() const;  // 選取項的次序，由 1 起算
    void draw(PixelCanvas& canvas) const;  // 畫在左半部，第 4 列起

private:
    // 顯示列：一般項目（entry 為 entries 索引）或群組標頭（entry = -1）
    struct Row {
        int entry;
        std::string header;
    };
    void drawEntry(PixelCanvas& canvas, int index, int y, int listW) const;

    const std::vector<Entry>& entries_;
    int& selected_;
    SongListView& view_;
    const ScoreBook& scores_;
    const Favorites& favorites_;
    const Collections& collections_;
    ScoreGroup group_;
    std::vector<int> filtered_;  // entries 索引（顯示順序）
    std::vector<Row> rows_;      // 項目 + 群組標頭混排的顯示列（捲動以列為單位）
    bool dirty_ = true;
    std::size_t lastCount_ = 0;
    // 每譜面最佳成績的快取：等第排序／分組與列首等第徽標共用。scores 在選單期間不會
    // 變動（打完譜回選單會整個重建 runMenu），只在譜面數量變動時整批重查。
    std::vector<ScoreRecord> bests_;
    std::vector<std::int64_t> lastPlayed_;
};

#endif
