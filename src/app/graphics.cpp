#include "graphics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "rl_compat.h"

using tui::kKittyDeleteAll;

namespace {

constexpr double kBgDim = 0.45;  // 背景調暗比例，避免干擾 HUD 與讀譜

}  // namespace

std::string RoundSprites::transmit(int id, Rgb color) const {
    std::vector<unsigned char> px = tui::circlePixels(d_, color);
    const Image im{px.data(), d_, d_, 1, 0};
    int sz = 0;
    unsigned char* png = ExportImageToMemory(im, ".png", &sz);
    if (!png) return {};
    const std::string b64 = tui::base64Encode(png, static_cast<size_t>(sz));
    MemFree(png);
    std::string s;
    constexpr size_t CH = 4000;
    for (size_t i = 0; i < b64.size(); i += CH) {
        s += "\x1b_G";
        if (i == 0) s += "a=t,f=100,t=d,i=" + std::to_string(id) + ",q=2,";
        s += (i + CH >= b64.size()) ? "m=0;" : "m=1;";
        s += b64.substr(i, CH);
        s += "\x1b\\";
    }
    return s;
}

std::string buildKittyCover(const fs::path& path, int col, int row, int boxCols, int boxRowsMax,
                            int& outCols, int& outRows, int& outLeft) {
    Image img = LoadImage(path.string().c_str());
    if (img.data == nullptr) return "";
    if (img.width > 480) ImageResize(&img, 480, img.height * 480 / img.width);
    const double aspect = static_cast<double>(img.width) / std::max(1, img.height);
    // 格約 1:2（寬:高）→ 等比 fit：高超過就以高反推寬，再於面板內水平置中
    outCols = boxCols;
    outRows = (int)std::lround(outCols * 0.5 / aspect);
    if (outRows > boxRowsMax) {
        outRows = boxRowsMax;
        outCols = (int)std::lround(outRows * 2.0 * aspect);
    }
    outCols = std::clamp(outCols, 1, boxCols);
    outRows = std::clamp(outRows, 1, boxRowsMax);
    const int left = (boxCols - outCols) / 2;
    outLeft = col - 1 + left;

    int sz = 0;
    unsigned char* png = ExportImageToMemory(img, ".png", &sz);
    std::string b64 = (png && sz > 0) ? tui::base64Encode(png, static_cast<size_t>(sz)) : "";
    if (png) MemFree(png);
    UnloadImage(img);
    if (b64.empty()) return "";

    std::string s = kKittyDeleteAll;
    char cur[32];
    std::snprintf(cur, sizeof(cur), "\x1b[%d;%dH", row, col + left);
    s += cur;

    constexpr size_t CH = 4000;
    for (size_t i = 0; i < b64.size(); i += CH) {
        const bool firstChunk = (i == 0);
        const bool lastChunk = (i + CH >= b64.size());
        s += "\x1b_G";
        if (firstChunk) {
            char hdr[64];
            std::snprintf(hdr, sizeof(hdr), "a=T,f=100,t=d,C=1,q=2,c=%d,r=%d,", outCols,
                          outRows);
            s += hdr;
        }
        s += lastChunk ? "m=0" : "m=1";
        s += ";";
        s += b64.substr(i, CH);
        s += "\x1b\\";
    }
    return s;
}

std::string transmitBackground(const fs::path& path, int& outW, int& outH) {
    Image img = LoadImage(path.string().c_str());
    if (img.data == nullptr) return "";
    if (img.width > 800) ImageResize(&img, 800, img.height * 800 / img.width);
    outW = img.width;
    outH = img.height;
    unsigned char* px = static_cast<unsigned char*>(img.data);
    const size_t n = static_cast<size_t>(img.width) * img.height * 4;
    for (size_t i = 0; i < n; i += 4) {  // RGBA：只調暗 RGB
        px[i] = static_cast<unsigned char>(px[i] * kBgDim);
        px[i + 1] = static_cast<unsigned char>(px[i + 1] * kBgDim);
        px[i + 2] = static_cast<unsigned char>(px[i + 2] * kBgDim);
    }
    int sz = 0;
    unsigned char* png = ExportImageToMemory(img, ".png", &sz);
    std::string b64 = (png && sz > 0) ? tui::base64Encode(png, static_cast<size_t>(sz)) : "";
    if (png) MemFree(png);
    UnloadImage(img);
    if (b64.empty()) return "";

    std::string s;
    constexpr size_t CH = 4000;
    for (size_t i = 0; i < b64.size(); i += CH) {
        const bool first = (i == 0), last = (i + CH >= b64.size());
        s += "\x1b_G";
        if (first) {
            char h[48];
            std::snprintf(h, sizeof(h), "a=t,f=100,t=d,i=%d,q=2,", kBgImageId);
            s += h;
        }
        s += last ? "m=0" : "m=1";
        s += ";";
        s += b64.substr(i, CH);
        s += "\x1b\\";
    }
    // 1×1 RGBA 純黑（alpha=255），結算時等比放大成整塊面板。獨立圖層才能連文字格
    // 也完整遮住背景；cell background 對 z=-2 的背景圖並不是有效遮罩。
    constexpr unsigned char kOpaqueBlack[] = {0, 0, 0, 255};
    s += "\x1b_Ga=t,f=32,s=1,v=1,t=d,i=" + std::to_string(kResultPanelImageId) +
         ",q=2;" + tui::base64Encode(kOpaqueBlack, sizeof(kOpaqueBlack)) + "\x1b\\";
    return s;
}

void placeBackground(PlacementDiff& out, int cols, int rows, int originCol, int playCells,
                     int imgW, int imgH, bool coverPlayfield) {
    if (imgW <= 0 || imgH <= 0) return;
    // 格寬:高約 1:2 → 等比 fit 出全螢幕顯示框（同 buildKittyCover 的估算）
    const double aspect = static_cast<double>(imgW) / imgH;
    int boxW = cols, boxH = (int)std::lround(boxW * 0.5 / aspect);
    if (boxH > rows) {
        boxH = rows;
        boxW = (int)std::lround(boxH * 2.0 * aspect);
    }
    boxW = std::max(1, boxW);
    boxH = std::max(1, boxH);
    const int boxCol = (cols - boxW) / 2;
    const int boxRow = (rows - boxH) / 2;
    auto placeCrop = [&](int cBegin, int cEnd, int pid) {
        const int b = std::max(cBegin, boxCol);
        const int e = std::min(cEnd, boxCol + boxW);
        if (e - b <= 0) return;
        const int x = (int)std::lround((double)(b - boxCol) / boxW * imgW);
        const int w = std::max(1, (int)std::lround((double)(e - b) / boxW * imgW));
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,x=%d,w=%d,c=%d,r=%d,z=-2,C=1,q=2"
                      "\x1b\\",
                      boxRow + 1, b + 1, kBgImageId, pid, x, w, e - b, boxH);
        out.add(kBgImageId, pid, buf);
    };
    if (coverPlayfield) {
        placeCrop(0, cols, 1);
        const ResultPanelArea area = resultPanelArea(cols, rows);
        char panel[128];
        std::snprintf(panel, sizeof(panel),
                      "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=1,c=%d,r=%d,z=-1,C=1,q=2\x1b\\",
                      area.y + 1, area.x + 1, kResultPanelImageId, area.w, area.h);
        out.add(kResultPanelImageId, 1, panel);
        return;
    }
    placeCrop(0, originCol, 1);
    placeCrop(originCol + playCells, cols, 2);
}
