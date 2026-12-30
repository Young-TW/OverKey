#include "kitty_gfx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

namespace tui {

void PlacementDiff::add(int imageId, int placementId, std::string seq) {
    if (!seq.empty()) next_.push_back({imageId, placementId, std::move(seq)});
}

const std::string& PlacementDiff::finish() {
    out_.clear();
    auto key = [](const Item& i) { return std::tie(i.image, i.placement); };
    std::sort(next_.begin(), next_.end(),
              [&](const Item& a, const Item& b) { return key(a) < key(b); });
    if (stale_) {
        out_ += kKittyClearPlacements;
        shown_.clear();
        stale_ = false;
    }
    auto old = shown_.begin();
    auto remove = [&](const Item& i) {
        char b[64];
        std::snprintf(b, sizeof(b), "\x1b_Ga=d,d=i,i=%d,p=%d,q=2\x1b\\", i.image, i.placement);
        out_ += b;
    };
    for (const Item& n : next_) {
        for (; old != shown_.end() && key(*old) < key(n); ++old) remove(*old);
        const bool same = old != shown_.end() && key(*old) == key(n);
        if (!same || old->seq != n.seq) out_ += n.seq;
        if (same) ++old;
    }
    for (; old != shown_.end(); ++old) remove(*old);
    shown_.swap(next_);
    next_.clear();
    return out_;
}

std::vector<unsigned char> circlePixels(int d, Rgb color) {
    std::vector<unsigned char> px(static_cast<std::size_t>(d) * d * 4);
    const double r = d / 2.0;
    std::size_t i = 0;
    for (int y = 0; y < d; ++y)
        for (int x = 0; x < d; ++x) {
            const double dist = std::hypot(x + 0.5 - r, y + 0.5 - r);
            px[i++] = color.r;
            px[i++] = color.g;
            px[i++] = color.b;
            px[i++] = static_cast<unsigned char>(
                std::lround(std::clamp(r - dist + 0.5, 0.0, 1.0) * 255.0));
        }
    return px;
}

std::string placeCircle(int imageId, int placementId, int col, int centerY, int d, int cellH,
                        int rows, int z) {
    const int top = centerY - d / 2;
    const int visTop = std::max(0, top);
    const int visH = std::min(top + d, rows * cellH) - visTop;
    if (visH <= 0) return {};
    char b[160];
    std::snprintf(b, sizeof(b),
                  "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,x=0,y=%d,w=%d,h=%d,Y=%d,z=%d,C=1,q=2\x1b\\",
                  visTop / cellH + 1, col + 1, imageId, placementId, visTop - top, d, visH,
                  visTop % cellH, z);
    return b;
}

}  // namespace tui
