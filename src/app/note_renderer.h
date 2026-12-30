#ifndef APP_NOTE_RENDERER_H
#define APP_NOTE_RENDERER_H

#include "graphics.h"
#include "ui_common.h"

// Hidden mod：音符越過此高度後不畫
constexpr int hiddenClipPx(int judgePxY) { return judgePxY * 55 / 100; }

// 音符繪製（遊玩與選單預覽共用）。座標為畫布像素（每格 8 像素），y 往下遞增。
struct NoteRenderer {
    PixelCanvas& canvas;
    const RoundSprites& sprites;
    PlacementDiff& placements;
    int originCol;
    int laneCells;
    int keyCount;
    int judgePxY;
    int noteShape;    // 0=Bar 1=Round 2=Round(kitty 圖片)
    float noteScale;
    int clipPxY;      // 低於此高度（更接近判定線）的部分不畫；Hidden mod 用

    // headY / tailY 為音符頭尾位置；非長押時 tailY 忽略。id 須逐音符唯一
    void draw(int column, bool isLong, double headY, double tailY, int id) const;

private:
    void circleCap(int cx0, int centerPx, int half, Rgb color) const;
    void fill(int x0, int y0, int x1, int y1, Rgb color) const;
};

#endif
