#include "note_renderer.h"

#include <algorithm>
#include <cmath>

void NoteRenderer::fill(int x0, int y0, int x1, int y1, Rgb color) const {
    y1 = std::min(y1, clipPxY);
    if (y0 <= y1) canvas.fillRect(x0, y0, x1, y1, color);
}

// 逐欄依圓方程式算高度，部分格由八分塊平滑。half：0=整圓 1=下半 2=上半
// （長押不畫伸進長條那半）
void NoteRenderer::circleCap(int cx0, int centerPx, int half, Rgb color) const {
    const double R = laneCells / 2.0;
    for (int dx = 0; dx < laneCells; ++dx) {
        const double ex = (dx + 0.5) - R;
        if (std::abs(ex) > R) continue;
        const int halfPx = (int)std::lround(std::sqrt(R * R - ex * ex) * 4.0);
        fill(cx0 + dx, half == 1 ? centerPx : centerPx - halfPx, cx0 + dx,
             half == 2 ? centerPx : centerPx + halfPx, color);
    }
}

void NoteRenderer::draw(int column, bool isLong, double headY, double tailY, int id) const {
    const int cx0 = originCol + column * laneCells;
    const int cx1 = cx0 + laneCells - 1;
    const int head = (int)std::lround(std::clamp(headY, -1.0e6, 1.0e6));
    const int tail = (int)std::lround(std::clamp(tailY, -1.0e6, 1.0e6));
    const Rgb color = laneColor(column, keyCount);
    // 圖片無法裁切，整顆進入遮蔽區前就不畫
    auto sprite = [&](double y, int pid) {
        if (y > -sprites.radiusPx() && y + sprites.radiusPx() <= clipPxY) sprites.place(placements, column, cx0, y, pid);
    };

    if (isLong) {
        fill(cx0, std::max(0, std::min(head, tail)), cx1, std::max(head, tail), color);
        if (noteShape == 1 && tail > -64 && tail < canvas.pxH() + 64)
            circleCap(cx0, tail, 2, color);
        else if (noteShape == 2)
            sprite(tailY, id + 1000000);
    }
    if (head > judgePxY + 4) return;
    if (noteShape == 2) {
        sprite(headY, id);
    } else if (head >= 0) {
        if (noteShape == 1) {
            circleCap(cx0, head, isLong ? 1 : 0, color);
        } else {
            const int thickness = std::clamp((int)std::lround(10 * noteScale), 3, 64);
            fill(cx0, head - (thickness - 2), cx1, head + 1, color);
        }
    }
}
