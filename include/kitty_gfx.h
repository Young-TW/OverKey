#ifndef KITTY_GFX_H
#define KITTY_GFX_H

#include <string>
#include <vector>

#include "tui.h"

// kitty graphics protocol 的圖片放置（純字串產生，不碰終端機）。
namespace tui {

inline constexpr const char* kKittyDeleteAll = "\x1b_Ga=d,d=A,q=2\x1b\\";  // 刪除所有圖片
inline constexpr const char* kKittyClearPlacements =
    "\x1b_Ga=d,d=a,q=2\x1b\\";  // 只刪放置、保留圖片資料

// 圖片放置的 diff：以（圖片, 放置編號）識別。沒變的不送；移動的用同編號重放，終端機會
// 直接取代、不閃爍；只有消失的才刪除。
class PlacementDiff {
public:
    // 登記本幀要顯示的放置；seq 為完整的放置序列，空字串表示不在畫面內
    void add(int imageId, int placementId, std::string seq);
    // 結束本幀，回傳要送出的序列（沒有變化則為空）
    const std::string& finish();
    // 圖片重傳／終端縮放後呼叫：畫面上的放置已不可信，下次全部重放
    void invalidate() { stale_ = true; }

private:
    struct Item {
        int image, placement;
        std::string seq;
    };
    std::vector<Item> shown_, next_;
    std::string out_;
    bool stale_ = false;
};

// 直徑 d 像素的實心圓（RGBA）。邊緣以透明度平滑；透明處也填同色，避免取樣時混出黑邊。
std::vector<unsigned char> circlePixels(int d, Rgb color);

// 把直徑 d 的圓放在第 col 格（0-based）起、圓心位於 centerY（裝置像素）處，精確到像素。
// 超出螢幕上下緣的部分以來源裁切處理；完全在畫面外回傳空字串。z < 0 時顯示在文字之下。
std::string placeCircle(int imageId, int placementId, int col, int centerY, int d, int cellH,
                        int rows, int z = 0);

}  // namespace tui

#endif
