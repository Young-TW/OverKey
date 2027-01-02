#ifndef APP_GRAPHICS_H
#define APP_GRAPHICS_H

#include <cmath>
#include <string>

#include "kitty_gfx.h"
#include "ui_common.h"

using tui::PlacementDiff;

// Round 2（kitty 圖片）的圓形音符：每軌一張與軌道同寬的圓，image id = 軌道+1。
// 以螢幕實際像素產生並 1:1 顯示，不經終端機縮放。
class RoundSprites {
public:
    // 軌道配置或字體大小變動時重傳圖片；有重傳回傳 true（既有放置隨之失效）
    bool prepare(Terminal& term, int keyCount, int laneCells) {
        const int d = laneCells * term.cellW();
        cellH_ = term.cellH();
        rows_ = term.rows();
        if (d == d_ && keyCount == keyCount_) return false;
        d_ = d;
        keyCount_ = keyCount;
        std::string s;
        for (int c = 0; c < keyCount; ++c) s += transmit(c + 1, laneColor(c, keyCount));
        term.write(s);
        return true;
    }
    void reset() { d_ = 0; }  // 圖片已被刪除，下次 prepare 重傳

    // 圖片預設蓋住文字；要在音符上面顯示文字時改放到文字之下
    void setBelowText(bool below) { z_ = below ? -1 : 0; }

    // centerPx 為畫布座標（每格 8 像素），可帶小數
    void place(PlacementDiff& out, int lane, int col, double centerPx, int placementId) const {
        const int y = static_cast<int>(std::lround(centerPx * cellH_ / 8.0));
        out.add(lane + 1, placementId,
                tui::placeCircle(lane + 1, placementId, col, y, d_, cellH_, rows_, z_));
    }
    double radiusPx() const { return d_ * 4.0 / cellH_; }  // 半徑（畫布座標）

private:
    std::string transmit(int id, Rgb color) const;

    int d_ = 0, keyCount_ = 0;
    int cellH_ = 16, rows_ = 24;
    int z_ = 0;
};

// 用 kitty graphics protocol 顯示封面：解碼 → PNG → base64 → APC 分塊傳輸並顯示。
// col/row 為 1-based 游標位置，boxCols/boxRowsMax 為可用面板（格）；圖只允許等比縮放，
// 在面板內等比 fit 並水平置中，回傳實際放置寬高 outCols/outRows 與左緣 outLeft（0-based）。
// 回傳要寫入終端機的跳脫序列；失敗回空字串。
std::string buildKittyCover(const fs::path& path, int col, int row, int boxCols, int boxRowsMax,
                            int& outCols, int& outRows, int& outLeft);

// 譜面背景與結算黑面板的 kitty image id（避開軌道圓形佔用的 1-10）
inline constexpr int kBgImageId = 200;
inline constexpr int kResultPanelImageId = 201;

// 傳輸譜面背景圖：解碼 → 縮小 → 調暗 → PNG → base64 → 只傳輸不顯示（a=t），
// 同時傳輸結算用的 1×1 不透明純黑圖。outW/outH 回傳背景縮放後像素尺寸。
// 背景供遊玩中每幀放置到軌道兩側空白；失敗回傳空字串。
std::string transmitBackground(const fs::path& path, int& outW, int& outH);

// 背景圖放置：單張圖等比鋪滿全螢幕；遊玩時用 source crop 只顯示軌道左右兩側，
// 視覺上是一張被軌道遮住的連續圖片（z<0 壓在文字之下）。coverPlayfield 用於結算，
// 改為顯示完整圖片，再以較高層級的不透明純黑矩形完整遮住成績面板區域。
void placeBackground(PlacementDiff& out, int cols, int rows, int originCol, int playCells,
                     int imgW, int imgH, bool coverPlayfield = false);

#endif
