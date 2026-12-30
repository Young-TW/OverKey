#include "song_list.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "search.h"
#include "strutil.h"

namespace {

constexpr Rgb kFavorite{255, 110, 150};

}  // namespace

void SongList::refresh() {
    if (!dirty_ && entries_.size() == lastCount_) return;
    if (bests_.size() != entries_.size()) {
        bests_.assign(entries_.size(), ScoreRecord{});
        lastPlayed_.assign(entries_.size(), 0);
        for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
            bests_[i] = scores_.best(entries_[i].hash, group_);
            lastPlayed_[i] = scores_.lastPlayed(entries_[i].hash);
        }
    }
    auto rowOf = [&](int i) {
        return SortRow{&entries_[i].label, &entries_[i].metrics, &bests_[i], lastPlayed_[i]};
    };
    const std::int64_t now = std::time(nullptr);
    const SearchQuery search{query};
    const Collections::Group* only =
        view_.collection.empty() ? nullptr : collections_.find(view_.collection);
    filtered_.clear();
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        if (!keyFilterAllows(view_.keyFilter, entries_[i].keyCount)) continue;
        if (only != nullptr && only->maps.count(entries_[i].hash) == 0) continue;
        if (view_.favoritesOnly && !favorites_.contains(entries_[i].hash)) continue;
        if (search.matches(rowOf(i), entries_[i].keyCount, now)) filtered_.push_back(i);
    }
    std::sort(filtered_.begin(), filtered_.end(), [&](int a, int b) {
        return sortRowLess(view_.sortKey, view_.sortAsc, rowOf(a), rowOf(b));
    });
    // 重建顯示列（搜尋中不插群組標頭，維持平清單）
    rows_.clear();
    std::string lastGroup;
    for (const int idx : filtered_) {
        if (query.empty()) {
            std::string g = groupName(view_.sortKey, rowOf(idx), now);
            if (g != lastGroup) {
                rows_.push_back(Row{-1, g});
                lastGroup = std::move(g);
            }
        }
        rows_.push_back(Row{idx, {}});
    }
    if (!filtered_.empty() &&
        std::find(filtered_.begin(), filtered_.end(), selected_) == filtered_.end())
        selected_ = filtered_[0];  // 舊選取被篩掉 → 跳到第一個符合項
    dirty_ = false;
    lastCount_ = entries_.size();
}

void SongList::step(int dir) {
    if (filtered_.empty()) return;
    const int n = size();
    selected_ = filtered_[((position() - 1 + dir) % n + n) % n];
}

int SongList::position() const {
    const auto it = std::find(filtered_.begin(), filtered_.end(), selected_);
    return it == filtered_.end() ? 1 : static_cast<int>(it - filtered_.begin()) + 1;
}

void SongList::draw(PixelCanvas& canvas) const {
    const int top = 4;
    const int visible = canvas.rows() - top - 2;
    // 以列（項目 + 標頭混排）為單位捲動；找到選取項所在列
    int selRow = 0;
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i)
        if (rows_[i].entry == selected_) {
            selRow = i;
            break;
        }
    int scroll = std::max(0, selRow - visible / 2);
    scroll = std::min(scroll, std::max(0, (int)rows_.size() - visible));
    const int listW = canvas.cols() / 2 - 2;  // 清單文字寬（格）；列佔 cx 1..listW+1
    for (int i = 0; i < visible && scroll + i < (int)rows_.size(); ++i) {
        const Row& r = rows_[scroll + i];
        if (r.entry < 0) {  // 群組標頭：金字 + 延伸細線
            canvas.putText(2, top + i, r.header, kGold);
            const int hx = 2 + strutil::displayWidth(r.header) + 1;
            if (hx <= listW) {
                std::string rule;
                for (int k = hx; k <= listW + 1; ++k) rule += "\xE2\x94\x80";  // ─
                canvas.putText(hx, top + i, rule, kRule);
            }
            continue;
        }
        drawEntry(canvas, r.entry, top + i, listW);
    }
    if (static_cast<int>(rows_.size()) > visible) {  // 捲軸（清單右緣）
        const int barX = listW + 2;
        canvas.fillRectBg(barX, top, barX, top + visible - 1, kScrollTrack);
        const int total = static_cast<int>(rows_.size());
        const int thumbH =
            std::max(1, static_cast<int>(std::lround((double)visible * visible / total)));
        const int trackH = visible - thumbH;
        const int thumbTop =
            top + (total > 1 ? static_cast<int>(std::lround(
                                   (double)trackH * scroll / (total - visible)))
                             : 0);
        canvas.fillRectBg(barX, thumbTop, barX, thumbTop + thumbH - 1, kScrollThumb);
    }
}

void SongList::drawEntry(PixelCanvas& canvas, int index, int y, int listW) const {
    const bool sel = (index == selected_);
    if (sel)  // 選取列：整條高亮背景
        canvas.fillRectBg(1, y, listW + 1, y, kSelBg);
    const Entry& en = entries_[index];
    if (sel) canvas.putText(2, y, ">", kGold);
    // 列首等第徽標（osu/Quaver 式）：有最佳紀錄才顯示，無紀錄留空對齊
    const ScoreRecord& best = bests_[index];
    if (best.valid)
        canvas.putText(3, y, best.grade, gradeRgb(best.grade.c_str()));
    if (favorites_.contains(en.hash)) canvas.putText(5, y, "\xE2\x99\xA5", kFavorite);
    constexpr int kLabelX = 7;  // cx 3..4 等第（SS 最寬 2 格）、cx 5 收藏、cx 6 留白
    // 右側資訊：已快取的難度值（色階著色） + 鍵數標籤
    char right[24];
    if (en.metrics.quaverDiff)
        std::snprintf(right, sizeof(right), "%.1f  %dK", *en.metrics.quaverDiff,
                      en.keyCount);
    else
        std::snprintf(right, sizeof(right), "%dK", en.keyCount);
    const int rightW = strutil::displayWidth(right);
    const int rightX = listW + 1 - rightW;
    const int labelMax = rightX - 1 - kLabelX;  // kLabelX 起算，與右側留 1 格
    canvas.putText(kLabelX, y,
                   strutil::ellipsizeDisplay(en.label, labelMax),
                   sel ? kWhite : kGray);
    if (en.metrics.quaverDiff) {
        char dbuf[12];
        std::snprintf(dbuf, sizeof(dbuf), "%.1f", *en.metrics.quaverDiff);
        canvas.putText(rightX, y, dbuf, diffRgb(*en.metrics.quaverDiff));
        canvas.putText(rightX + (int)std::strlen(dbuf) + 2, y,
                       right + std::strlen(dbuf) + 2,
                       sel ? kWhite : kGray);
    } else {
        canvas.putText(rightX, y, right, sel ? kWhite : kGray);
    }
}
