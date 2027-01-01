#include "intro_screen.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "kitty_gfx.h"
#include "raii.h"
#ifdef OVERKEY_HAS_VULKAN
#include "vulkan_intro.h"
#endif

namespace {

constexpr double kIntroSeconds = 2.90;
constexpr double kImpactSeconds = 1.05;
constexpr int kIntroImageId = 300;  // 避開封面 0、音符 1–10、譜面背景 200
constexpr int kIntroWidth = 3840;   // 固定 UHD 4K，不是低解析度放大
constexpr int kIntroHeight = 2160;
constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kTwoPi = 2.0f * kPi;

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float smooth01(float v) {
    v = clamp01(v);
    return v * v * (3.0f - 2.0f * v);
}
float easeOut(float v) { return 1.0f - std::pow(1.0f - clamp01(v), 3.0f); }

struct FColor {
    float r, g, b;
};

FColor mix(FColor a, FColor b, float t) {
    t = clamp01(t);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

constexpr FColor kCyan{76, 216, 255};
constexpr FColor kBlue{92, 126, 255};
constexpr FColor kPink{244, 105, 210};
constexpr FColor kInk{235, 241, 255};

// 小型軟體 rasterizer。開場只需要線段、圓環與圓點，直接以 coverage 混合，
// 不必為幾秒動畫引入整套向量繪圖函式庫。所有亮度採 additive blending。
class Raster {
public:
    int w = 0, h = 0;
    std::vector<unsigned char> px;

    void add(float x, float y, FColor c, float a) {
        const int ix = static_cast<int>(x), iy = static_cast<int>(y);
        if (ix < 0 || iy < 0 || ix >= w || iy >= h || a <= 0.0f) return;
        const std::size_t i = (static_cast<std::size_t>(iy) * w + ix) * 4;
        px[i] = static_cast<unsigned char>(std::min(255.0f, px[i] + c.r * a));
        px[i + 1] = static_cast<unsigned char>(std::min(255.0f, px[i + 1] + c.g * a));
        px[i + 2] = static_cast<unsigned char>(std::min(255.0f, px[i + 2] + c.b * a));
    }

    void rect(float x0, float y0, float x1, float y1, FColor c, float a) {
        const int l = std::max(0, static_cast<int>(std::floor(std::min(x0, x1))));
        const int r = std::min(w - 1, static_cast<int>(std::ceil(std::max(x0, x1))));
        const int t = std::max(0, static_cast<int>(std::floor(std::min(y0, y1))));
        const int b = std::min(h - 1, static_cast<int>(std::ceil(std::max(y0, y1))));
        for (int y = t; y <= b; ++y)
            for (int x = l; x <= r; ++x) add(x, y, c, a);
    }

    void line(float x0, float y0, float x1, float y1, float width, FColor c, float a,
              float glow = 0.0f) {
        // 透視軌道只要 1px 細線。舊版掃描整個斜線外接矩形，八條線每幀
        // 會對近千萬個無關像素做距離計算；沿主軸走訪則只需數千個樣本。
        if (glow <= 0.0f && width <= 1.0f) {
            const float dx = x1 - x0, dy = y1 - y0;
            const int steps = std::max(1, static_cast<int>(std::ceil(
                                               std::max(std::abs(dx), std::abs(dy)))));
            for (int i = 0; i <= steps; ++i) {
                const float p = static_cast<float>(i) / steps;
                add(std::lround(x0 + dx * p), std::lround(y0 + dy * p), c, a);
            }
            return;
        }
        const float pad = width * 0.5f + glow * 3.0f + 1.0f;
        const int l = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - pad)));
        const int r = std::min(w - 1, static_cast<int>(std::ceil(std::max(x0, x1) + pad)));
        const int t = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - pad)));
        const int b = std::min(h - 1, static_cast<int>(std::ceil(std::max(y0, y1) + pad)));
        const float dx = x1 - x0, dy = y1 - y0;
        const float len2 = std::max(0.0001f, dx * dx + dy * dy);
        for (int y = t; y <= b; ++y) {
            for (int x = l; x <= r; ++x) {
                const float qx = x + 0.5f - x0, qy = y + 0.5f - y0;
                const float u = clamp01((qx * dx + qy * dy) / len2);
                const float d = std::hypot(qx - u * dx, qy - u * dy) - width * 0.5f;
                const float coverage = clamp01(0.5f - d);
                float light = coverage * a;
                if (glow > 0.0f && d > 0.0f)
                    light += std::exp(-d * d / (2.0f * glow * glow)) * a * 0.20f;
                if (light > 0.0001f) add(x, y, c, light);
            }
        }
    }

    void disc(float cx, float cy, float radius, FColor c, float a, float glow = 0.0f) {
        const float pad = glow * 3.0f + 1.0f;
        const int l = std::max(0, static_cast<int>(std::floor(cx - radius - pad)));
        const int r = std::min(w - 1, static_cast<int>(std::ceil(cx + radius + pad)));
        const int t = std::max(0, static_cast<int>(std::floor(cy - radius - pad)));
        const int b = std::min(h - 1, static_cast<int>(std::ceil(cy + radius + pad)));
        for (int y = t; y <= b; ++y) {
            for (int x = l; x <= r; ++x) {
                const float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy) - radius;
                float light = clamp01(0.5f - d) * a;
                if (glow > 0.0f && d > 0.0f)
                    light += std::exp(-d * d / (2.0f * glow * glow)) * a * 0.28f;
                if (light > 0.0001f) add(x, y, c, light);
            }
        }
    }

    void ring(float cx, float cy, float radius, float width, FColor c0, FColor c1, float a,
              float start = 0.0f, float length = kTwoPi, float glow = 0.0f) {
        const float pad = width * 0.5f + glow * 3.0f + 1.0f;
        const int l = std::max(0, static_cast<int>(std::floor(cx - radius - pad)));
        const int r = std::min(w - 1, static_cast<int>(std::ceil(cx + radius + pad)));
        const int t = std::max(0, static_cast<int>(std::floor(cy - radius - pad)));
        const int b = std::min(h - 1, static_cast<int>(std::ceil(cy + radius + pad)));
        for (int y = t; y <= b; ++y) {
            for (int x = l; x <= r; ++x) {
                const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                const float d = std::abs(std::sqrt(dx * dx + dy * dy) - radius) - width * 0.5f;
                // 外側與圓環內部都必須剔除。舊版只檢查 d > threshold，導致圓內
                // 每個最後仍然全黑的像素都白跑 atan2/fmod。
                if (std::abs(d) > 0.5f + glow * 3.0f) continue;
                float angle = std::atan2(dy, dx) - start;
                angle = std::fmod(angle + 4.0f * kPi, kTwoPi);
                if (angle > length) continue;
                float light = clamp01(0.5f - d) * a;
                if (glow > 0.0f && d > 0.0f)
                    light += std::exp(-d * d / (2.0f * glow * glow)) * a * 0.24f;
                if (light > 0.0001f)
                    add(x, y, mix(c0, c1, length > 0.0f ? angle / length : 0.0f), light);
            }
        }
    }

    void finish(float brightness, float flash) {
        // 整數像素乘 1、加不足 1 後 truncate，結果不會改變。多數影格可直接省下
        // 一次完整的 33MB RGB pass；開頭／結尾淡變與衝擊閃光仍精確執行。
        if (brightness >= 1.0f && 55.0f * flash < 1.0f) return;
        for (std::size_t i = 0; i < px.size(); i += 4) {
            px[i] = static_cast<unsigned char>(std::min(255.0f, px[i] * brightness + 28.0f * flash));
            px[i + 1] = static_cast<unsigned char>(
                std::min(255.0f, px[i + 1] * brightness + 38.0f * flash));
            px[i + 2] = static_cast<unsigned char>(
                std::min(255.0f, px[i + 2] * brightness + 55.0f * flash));
        }
    }
};

// 5x7 點陣只用於小標語與略過提示。
constexpr uint8_t kTinyFont[26][7] = {
    {14, 17, 17, 31, 17, 17, 17}, {30, 17, 17, 30, 17, 17, 30},
    {14, 17, 16, 16, 16, 17, 14}, {30, 17, 17, 17, 17, 17, 30},
    {31, 16, 16, 30, 16, 16, 31}, {31, 16, 16, 30, 16, 16, 16},
    {14, 17, 16, 23, 17, 17, 15}, {17, 17, 17, 31, 17, 17, 17},
    {14, 4, 4, 4, 4, 4, 14},       {7, 2, 2, 2, 18, 18, 12},
    {17, 18, 20, 24, 20, 18, 17}, {16, 16, 16, 16, 16, 16, 31},
    {17, 27, 21, 21, 17, 17, 17}, {17, 25, 21, 19, 17, 17, 17},
    {14, 17, 17, 17, 17, 17, 14}, {30, 17, 17, 30, 16, 16, 16},
    {14, 17, 17, 17, 21, 18, 13}, {30, 17, 17, 30, 20, 18, 17},
    {15, 16, 16, 14, 1, 1, 30},   {31, 4, 4, 4, 4, 4, 4},
    {17, 17, 17, 17, 17, 17, 14}, {17, 17, 17, 17, 17, 10, 4},
    {17, 17, 17, 21, 21, 21, 10}, {17, 17, 10, 4, 10, 17, 17},
    {17, 17, 10, 4, 4, 4, 4},     {31, 1, 2, 4, 8, 16, 31},
};

int tinyWidth(const std::string& text, int scale, int tracking) {
    return std::max(0, static_cast<int>(text.size()) * (5 * scale + tracking) - tracking);
}

void tinyText(Raster& im, const std::string& text, int cx, int y, int scale, int tracking,
              FColor color, float alpha) {
    int x = cx - tinyWidth(text, scale, tracking) / 2;
    for (const char ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            const uint8_t* glyph = kTinyFont[ch - 'A'];
            for (int gy = 0; gy < 7; ++gy)
                for (int gx = 0; gx < 5; ++gx)
                    if (glyph[gy] & (1 << (4 - gx)))
                        im.rect(x + gx * scale, y + gy * scale, x + (gx + 1) * scale - 1,
                                y + (gy + 1) * scale - 1, color, alpha);
        }
        x += 5 * scale + tracking;
    }
}

// 與遊戲內大字計數器相同的方塊點陣語彙。O、K 為全高，其餘小寫從第三列起，
// 保留明顯的 x-height 與共同基線；每個字為 5x7，五 bit 由左到右。
constexpr uint8_t kWordGlyphs[][7] = {
    {14, 17, 17, 17, 17, 17, 14},  // O
    {17, 18, 20, 24, 20, 18, 17},  // K
    {0, 0, 17, 17, 17, 10, 4},     // v
    {0, 0, 14, 17, 31, 16, 15},    // e
    {0, 0, 22, 25, 16, 16, 16},    // r
    {0, 0, 17, 17, 15, 1, 14},     // y
};

const uint8_t* wordGlyph(char ch) {
    switch (ch) {
        case 'O': return kWordGlyphs[0];
        case 'K': return kWordGlyphs[1];
        case 'v': return kWordGlyphs[2];
        case 'e': return kWordGlyphs[3];
        case 'r': return kWordGlyphs[4];
        case 'y': return kWordGlyphs[5];
        default: return nullptr;
    }
}

void blockGlyph(Raster& im, char ch, float x, float y, float cell, FColor color, float alpha) {
    const uint8_t* glyph = wordGlyph(ch);
    if (!glyph) return;
    for (int gy = 0; gy < 7; ++gy) {
        for (int gx = 0; gx < 5; ++gx) {
            if (!(glyph[gy] & (1 << (4 - gx)))) continue;
            // 右／下邊界採下一格的 floor - 1，相鄰方塊絕不重疊加色，避免細亮縫線。
            const int x0 = static_cast<int>(std::floor(x + gx * cell));
            const int y0 = static_cast<int>(std::floor(y + gy * cell));
            const int x1 = static_cast<int>(std::floor(x + (gx + 1) * cell)) - 1;
            const int y1 = static_cast<int>(std::floor(y + (gy + 1) * cell)) - 1;
            im.rect(x0, y0, x1, y1, color, alpha);
        }
    }
}

// PNG 與 Base64 都在 producer／worker 內完成，主執行緒只負責輸入、時間與投递。
std::string encodeFrame(const unsigned char* pixels, int width, int height) {
    const Image image{const_cast<unsigned char*>(pixels), width, height, 1, 0};
    int pngSize = 0;
    unsigned char* png = ExportImageToMemory(image, ".png", &pngSize, 1);
    if (!png || pngSize <= 0) return {};
    const std::string encoded = tui::base64Encode(png, static_cast<std::size_t>(pngSize));
    MemFree(png);
    return encoded;
}

class IntroRenderer {
public:
    void resize(int cols, int rows, int cellW, int cellH) {
        // 來源永遠是原生 4K UHD；依終端格子的實際像素比率等比 fit，超寬／直式畫面
        // 以黑邊留空，絕不把 16:9 拉伸變形。c/r 只是 Kitty 的顯示尺寸，不降低來源解析度。
        const double pixelW = std::max(1, cols * cellW);
        const double pixelH = std::max(1, rows * cellH);
        constexpr double aspect = static_cast<double>(kIntroWidth) / kIntroHeight;
        double boxW = pixelW, boxH = boxW / aspect;
        if (boxH > pixelH) {
            boxH = pixelH;
            boxW = boxH * aspect;
        }
        cols_ = std::clamp(static_cast<int>(std::lround(boxW / cellW)), 1, cols);
        rows_ = std::clamp(static_cast<int>(std::lround(boxH / cellH)), 1, rows);
        left_ = (cols - cols_) / 2;
        top_ = (rows - rows_) / 2;
    }

    void prepare() {
        // 純 GPU 路徑與縮放都不需要這份 33MB 軟體畫布。只有 CPU 首幀或
        // Vulkan device loss 真正要 fallback 時才建立，而且終身只建立一次。
        if (!background_.px.empty()) return;
        background_.w = kIntroWidth;
        background_.h = kIntroHeight;
        background_.px.assign(static_cast<std::size_t>(background_.w) * background_.h * 4, 255);

        // 靜態背景只做一次：深藍 vignette，左右分別染青與紫，保持中央標誌清晰。
        for (int y = 0; y < background_.h; ++y) {
            for (int x = 0; x < background_.w; ++x) {
                const float nx = (x + 0.5f) / background_.w * 2.0f - 1.0f;
                const float ny = (y + 0.5f) / background_.h * 2.0f - 1.0f;
                const float vignette = std::clamp(1.0f - 0.32f * (nx * nx + ny * ny), 0.52f, 1.0f);
                const float left = std::exp(-((nx + 0.65f) * (nx + 0.65f) * 3.0f + ny * ny * 2.0f));
                const float right = std::exp(-((nx - 0.65f) * (nx - 0.65f) * 3.0f + ny * ny * 2.0f));
                const std::size_t i = (static_cast<std::size_t>(y) * background_.w + x) * 4;
                background_.px[i] = static_cast<unsigned char>((5.0f + 5.0f * left + 3.0f * right) * vignette);
                background_.px[i + 1] = static_cast<unsigned char>((7.0f + 10.0f * left + 3.0f * right) * vignette);
                background_.px[i + 2] = static_cast<unsigned char>((17.0f + 14.0f * left + 15.0f * right) * vignette);
                background_.px[i + 3] = 255;
            }
        }
    }

    std::string frame(double seconds) {
        prepare();
        Raster im = background_;
        const float t = static_cast<float>(seconds);
        const float base = std::min(im.w, im.h) * 0.105f;
        const float cx = im.w * 0.5f, cy = im.h * 0.355f;

        // 淡淡的 7K 透視軌道，從標誌向畫面下緣展開。
        for (int lane = 0; lane < 8; ++lane) {
            const float endX = im.w * (0.12f + lane * 0.76f / 7.0f);
            im.line(cx, cy, endX, im.h * 1.04f, 1.0f,
                    (lane & 1) ? kBlue : kCyan, 0.035f);
        }

        // 底部頻譜呼吸；各柱的相位固定，不使用逐幀隨機數，避免視覺抖動。
        const int bars = std::max(16, im.w / 24);
        for (int i = 0; i < bars; ++i) {
            const float phase = static_cast<float>(i) * 1.731f;
            const float beat = 0.35f + 0.65f * std::abs(std::sin(t * 5.8f + phase));
            const float bh = im.h * (0.012f + 0.035f * beat);
            const float x = (i + 0.5f) * im.w / bars;
            im.rect(x - 0.5f, im.h - bh, x + 0.5f, im.h - 2,
                    mix(kBlue, kPink, static_cast<float>(i) / bars), 0.10f);
        }

        // 三個預備節拍先擴散，再把粒子收束成主標誌。
        constexpr float beats[] = {0.18f, 0.43f, 0.68f};
        for (int i = 0; i < 3; ++i) {
            const float age = t - beats[i];
            if (age < 0.0f || age > 0.65f) continue;
            const float p = age / 0.65f;
            im.ring(cx, cy, base * (0.45f + 2.25f * easeOut(p)), 1.2f,
                    (i & 1) ? kPink : kCyan, kBlue, (1.0f - p) * 0.32f, 0, kTwoPi, 3.0f);
        }

        for (int i = 0; i < 18; ++i) {
            const float seed = static_cast<float>(i);
            const float start = 0.04f + std::fmod(seed * 0.037f, 0.22f);
            const float p = smooth01((t - start) / (static_cast<float>(kImpactSeconds) - start));
            const float angle = seed * 2.39996f + (1.0f - p) * 2.1f + t * 0.18f;
            const float far = std::min(im.w, im.h) * (0.36f + std::fmod(seed * 0.071f, 0.13f));
            float radius = far + (base * 1.32f - far) * p;
            float alpha = std::sin(p * kPi) * 0.8f;
            if (t > kImpactSeconds) {
                const float burst = (t - static_cast<float>(kImpactSeconds)) / 0.62f;
                radius += burst * far * 0.70f;
                alpha *= 1.0f - smooth01(burst);
            }
            if (alpha <= 0.0f) continue;
            const float x = cx + std::cos(angle) * radius;
            const float y = cy + std::sin(angle) * radius;
            im.disc(x, y, 1.1f + std::fmod(seed, 2.2f),
                    (i % 3 == 0) ? kPink : ((i & 1) ? kBlue : kCyan), alpha, 2.5f);
        }

        // 主衝擊：白色衝擊環、短促畫面提亮，以及 logo 的微小回彈。
        const float impactAge = t - static_cast<float>(kImpactSeconds);
        if (impactAge >= 0.0f && impactAge < 0.72f) {
            const float p = impactAge / 0.72f;
            im.ring(cx, cy, base * (1.0f + 3.8f * easeOut(p)), 2.4f * (1.0f - p) + 0.6f,
                    kInk, kCyan, (1.0f - p) * 0.85f, 0, kTwoPi, 8.0f);
        }
        const float flash = impactAge >= 0.0f ? std::exp(-impactAge * 13.0f) : 0.0f;

        float logoScale = 0.0f;
        const float enter = clamp01((t - 0.28f) / 0.77f);
        if (enter > 0.0f) {
            constexpr float c1 = 1.70158f, c3 = c1 + 1.0f;
            logoScale = 1.0f + c3 * std::pow(enter - 1.0f, 3) + c1 * std::pow(enter - 1.0f, 2);
            if (impactAge > 0.0f) logoScale += 0.055f * std::exp(-impactAge * 7.0f) * std::sin(impactAge * 22.0f);
        }
        if (logoScale > 0.0f) {
            const float r = base * logoScale;
            im.disc(cx, cy, r * 0.91f, FColor{9, 17, 38}, 0.82f, r * 0.08f);
            im.ring(cx, cy, r, std::max(2.0f, r * 0.075f), kCyan, kPink, 0.98f,
                    -1.1f + t * 0.25f, kTwoPi, r * 0.075f);
            im.ring(cx, cy, r * 0.79f, 1.0f, kBlue, kCyan, 0.35f,
                    t * 0.8f, kPi * 1.25f, 1.5f);
            // 四條圓角鍵柱是 OverKey 自己的標記，不複製 osu! 的圖像素材。
            constexpr float heights[] = {0.40f, 0.65f, 0.52f, 0.72f};
            for (int k = 0; k < 4; ++k) {
                const float x = cx + (k - 1.5f) * r * 0.27f;
                const float hh = r * heights[k] * (0.93f + 0.07f * std::sin(t * 7.0f + k));
                im.line(x, cy - hh * 0.5f, x, cy + hh * 0.5f, r * 0.12f,
                        (k & 1) ? kInk : kCyan, 0.94f, r * 0.025f);
            }
        }

        // OverKey 逐字落位：O / K 大寫、其餘小寫，像素格放大後仍保持銳利方角。
        if (t >= kImpactSeconds) {
            constexpr const char* word = "OverKey";
            constexpr int count = 7;
            const float cell = std::min(im.w * 0.75f / 41.0f, im.h * 0.175f / 7.0f);
            const float total = 41.0f * cell;
            const float wordY = im.h * 0.625f;
            for (int i = 0; i < count; ++i) {
                const float local = clamp01((t - static_cast<float>(kImpactSeconds) - i * 0.055f) / 0.34f);
                if (local <= 0.0f) continue;
                const float alpha = smooth01(local);
                const float x = cx - total * 0.5f + i * 6.0f * cell;
                const float y = wordY + (1.0f - easeOut(local)) * im.h * 0.055f;
                const FColor color = i < 4 ? kInk : mix(kCyan, kPink, (i - 4) / 2.0f);
                blockGlyph(im, word[i], x, y, cell, color, alpha);
            }
            const float lineP = easeOut((t - static_cast<float>(kImpactSeconds) - 0.28f) / 0.55f);
            im.line(cx - total * 0.48f * lineP, wordY + 7.8f * cell,
                    cx + total * 0.48f * lineP, wordY + 7.8f * cell,
                    std::max(2.0f, cell * 0.055f), kCyan, 0.42f, cell * 0.06f);

            const int tagScale = std::max(2, static_cast<int>(cell / 16.0f));
            const float tagAlpha = smooth01((t - 1.65f) / 0.42f) * 0.60f;
            tinyText(im, "FEEL EVERY KEY", im.w / 2,
                     static_cast<int>(wordY + 8.65f * cell), tagScale, tagScale * 2,
                     FColor{155, 177, 211}, tagAlpha);
        }

        if (t > 0.65f) {
            const int hintScale = std::max(1, im.h / 720);
            tinyText(im, "PRESS ANY KEY TO SKIP", im.w / 2, im.h - 17 * hintScale,
                     hintScale, hintScale, FColor{112, 128, 158}, 0.44f);
        }

        const float fadeIn = smooth01(t / 0.16f);
        const float fadeOut = 1.0f - smooth01((t - 2.55f) / 0.35f);
        im.finish(fadeIn * fadeOut, flash * fadeOut);
        return transmit(encodeFrame(im.px.data(), im.w, im.h));
    }

    std::string transmit(const std::string& encoded) const {
        if (encoded.empty()) return {};
        std::string out = "\x1b[?2026h\x1b[0m";
        char cursor[48];
        std::snprintf(cursor, sizeof(cursor), "\x1b[%d;%dH", top_ + 1, left_ + 1);
        out += cursor;
        out += tui::kKittyDeleteAll;
        constexpr std::size_t kChunk = 4000;
        for (std::size_t i = 0; i < encoded.size(); i += kChunk) {
            out += "\x1b_G";
            if (i == 0) {
                char header[160];
                std::snprintf(header, sizeof(header),
                              "a=T,f=100,t=d,i=%d,p=1,c=%d,r=%d,C=1,q=2,", kIntroImageId,
                              cols_, rows_);
                out += header;
            }
            out += (i + kChunk >= encoded.size()) ? "m=0;" : "m=1;";
            out.append(encoded, i, std::min(kChunk, encoded.size() - i));
            out += "\x1b\\";
        }
        out += "\x1b[?2026l";
        return out;
    }

private:
    Raster background_;
    int cols_ = 80, rows_ = 24, left_ = 0, top_ = 0;
};

#ifdef OVERKEY_HAS_VULKAN
// GPU、4K readback copy、PNG/Base64 與 terminal writer 各自獨立。固定數量的
// RGBA slot 形成背壓；完成順序不一定是產生順序，所以由 sequence 淘汰舊幀。
class IntroFramePipeline {
public:
    static std::unique_ptr<IntroFramePipeline> create(std::unique_ptr<VulkanIntro> gpu) {
        const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
        const unsigned workers = std::min(4u, hardware > 1 ? hardware - 1 : 1);
        std::unique_ptr<IntroFramePipeline> pipeline(new IntroFramePipeline(std::move(gpu)));
        // 一張額外 slot 讓 GPU 可以在所有 encoder 忙碌時準備下一幀；pending queue
        // 因而不需要無界成長。4 workers 的 RGBA 暫存上限為 5 × 31.6MiB。
        pipeline->free_.resize(workers + 1);
        for (RawFrame& frame : pipeline->free_)
            frame.pixels.resize(pipeline->gpu_->byteSize());
        pipeline->workers_.reserve(workers);
        IntroFramePipeline* self = pipeline.get();
        for (unsigned i = 0; i < workers; ++i)
            pipeline->workers_.emplace_back([self] { self->workerLoop(); });
        return pipeline;
    }

    void start(Clock::time_point started) {
        started_ = started;
        producer_ = std::thread([this] { producerLoop(); });
    }

    ~IntroFramePipeline() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        workCv_.notify_all();
        freeCv_.notify_all();
        if (producer_.joinable()) producer_.join();
        for (std::thread& worker : workers_)
            if (worker.joinable()) worker.join();
    }

    std::optional<std::string> take() {
        std::lock_guard lock(mutex_);
        if (!latest_ || latest_->sequence <= delivered_) return std::nullopt;
        delivered_ = latest_->sequence;
        std::string result = std::move(latest_->encoded);
        latest_.reset();
        return result;
    }

    bool healthy() {
        std::lock_guard lock(mutex_);
        return !failed_;
    }

private:
    struct RawFrame {
        uint64_t sequence = 0;
        std::vector<unsigned char> pixels;
    };
    struct EncodedFrame {
        uint64_t sequence = 0;
        std::string encoded;
    };

    explicit IntroFramePipeline(std::unique_ptr<VulkanIntro> gpu) : gpu_(std::move(gpu)) {}

    void fail() {
        {
            std::lock_guard lock(mutex_);
            failed_ = true;
            stopping_ = true;
        }
        workCv_.notify_all();
        freeCv_.notify_all();
    }

    void producerLoop() {
        for (;;) {
            RawFrame frame;
            {
                std::unique_lock lock(mutex_);
                freeCv_.wait(lock, [&] { return stopping_ || !free_.empty(); });
                if (stopping_) return;
                frame = std::move(free_.back());
                free_.pop_back();
            }
            const double seconds = std::chrono::duration<double>(Clock::now() - started_).count();
            if (seconds >= kIntroSeconds) return;
            if (!gpu_->render(static_cast<float>(seconds))) {
                fail();
                return;
            }
            std::memcpy(frame.pixels.data(), gpu_->pixels(), gpu_->byteSize());
            frame.sequence = ++sequence_;
            {
                std::lock_guard lock(mutex_);
                if (stopping_) return;
                pending_.push_back(std::move(frame));
            }
            workCv_.notify_one();
        }
    }

    void workerLoop() {
        for (;;) {
            RawFrame frame;
            {
                std::unique_lock lock(mutex_);
                workCv_.wait(lock, [&] { return stopping_ || !pending_.empty(); });
                if (stopping_) return;
                frame = std::move(pending_.front());
                pending_.pop_front();
            }
            std::string encoded = encodeFrame(frame.pixels.data(), kIntroWidth, kIntroHeight);
            if (encoded.empty()) {
                fail();
                return;
            }
            {
                std::lock_guard lock(mutex_);
                if (stopping_) return;
                // 若較新的影格已經完成或送出，這張耗時較久的舊結果直接丟棄。
                if (frame.sequence > delivered_ &&
                    (!latest_ || frame.sequence > latest_->sequence)) {
                    latest_ = EncodedFrame{frame.sequence, std::move(encoded)};
                }
                free_.push_back(std::move(frame));
            }
            freeCv_.notify_one();
        }
    }

    std::unique_ptr<VulkanIntro> gpu_;
    Clock::time_point started_;
    std::thread producer_;
    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable workCv_, freeCv_;
    std::deque<RawFrame> pending_;
    std::vector<RawFrame> free_;
    std::optional<EncodedFrame> latest_;
    uint64_t sequence_ = 0;
    uint64_t delivered_ = 0;  // mutex_ 保護；worker 也用它排除晚到的舊幀
    bool stopping_ = false;
    bool failed_ = false;
};
#endif

Sound makeIntroSound() {
    constexpr int sampleRate = 44100;
    constexpr int channels = 2;
    const int frames = static_cast<int>(kIntroSeconds * sampleRate);
    std::vector<float> left(frames, 0.0f), right(frames, 0.0f);
    auto stereo = [&](int i, float value, float pan) {
        if (i < 0 || i >= frames) return;
        const float angle = (clamp01((pan + 1.0f) * 0.5f)) * kPi * 0.5f;
        left[static_cast<std::size_t>(i)] += value * std::cos(angle);
        right[static_cast<std::size_t>(i)] += value * std::sin(angle);
    };
    auto tone = [&](double start, double duration, double frequency, float amplitude, float pan,
                    float decay) {
        const int begin = static_cast<int>(start * sampleRate);
        const int count = static_cast<int>(duration * sampleRate);
        for (int j = 0; j < count; ++j) {
            const float t = static_cast<float>(j) / sampleRate;
            const float phase = kTwoPi * static_cast<float>(frequency) * t;
            const float env = (1.0f - std::exp(-t * 150.0f)) * std::exp(-t * decay) *
                              smooth01((static_cast<float>(duration) - t) / 0.08f);
            const float v = (std::sin(phase) + 0.20f * std::sin(phase * 2.0f) +
                             0.06f * std::sin(phase * 3.0f)) * env * amplitude;
            stereo(begin + j, v, pan);
        }
    };

    // 開場上升 whoosh：高通噪聲與掃頻正弦，固定亂數種子讓每次播放一致。
    uint32_t randomState = 0x4F564552u;
    float lowNoise = 0.0f, phase = 0.0f;
    const int whooshFrames = static_cast<int>(1.05 * sampleRate);
    for (int j = 0; j < whooshFrames; ++j) {
        randomState = randomState * 1664525u + 1013904223u;
        const float noise = static_cast<float>((randomState >> 8) & 0xFFFF) / 32768.0f - 1.0f;
        lowNoise += 0.055f * (noise - lowNoise);
        const float t = static_cast<float>(j) / sampleRate;
        const float p = t / 1.05f;
        const float env = smooth01(p / 0.25f) * (1.0f - smooth01((p - 0.75f) / 0.25f));
        phase += kTwoPi * (95.0f + 590.0f * p * p) / sampleRate;
        const float airy = (noise - lowNoise) * 0.12f + std::sin(phase) * 0.055f;
        stereo(j, airy * env * (0.25f + p), -0.8f + p * 1.6f);
    }

    tone(0.18, 0.42, 440.00, 0.16f, -0.45f, 9.0f);
    tone(0.43, 0.42, 554.37, 0.15f, 0.40f, 9.0f);
    tone(0.68, 0.45, 659.25, 0.15f, -0.10f, 8.0f);

    // Logo 落點：向下掃頻的低频衝擊，加上寬闊的 E 大調和弦。
    const int impactStart = static_cast<int>(kImpactSeconds * sampleRate);
    const int impactFrames = static_cast<int>(0.85 * sampleRate);
    float kickPhase = 0.0f, noiseMemory = 0.0f;
    for (int j = 0; j < impactFrames; ++j) {
        const float t = static_cast<float>(j) / sampleRate;
        const float frequency = 46.0f + 92.0f * std::exp(-t * 17.0f);
        kickPhase += kTwoPi * frequency / sampleRate;
        randomState = randomState * 1664525u + 1013904223u;
        const float noise = static_cast<float>((randomState >> 8) & 0xFFFF) / 32768.0f - 1.0f;
        noiseMemory += 0.16f * (noise - noiseMemory);
        const float attack = 1.0f - std::exp(-t * 420.0f);
        const float kick = std::sin(kickPhase) * std::exp(-t * 5.7f) * 0.49f;
        const float snap = (noise - noiseMemory) * std::exp(-t * 16.0f) * 0.28f;
        stereo(impactStart + j, (kick + snap) * attack, 0.0f);
    }
    tone(1.06, 1.70, 329.63, 0.12f, -0.50f, 2.3f);  // E5
    tone(1.09, 1.67, 415.30, 0.10f, 0.40f, 2.4f);   // G#5
    tone(1.12, 1.64, 493.88, 0.10f, -0.20f, 2.5f);  // B5
    tone(1.15, 1.61, 659.25, 0.09f, 0.55f, 2.5f);   // E6
    tone(1.28, 1.25, 830.61, 0.10f, -0.45f, 3.8f);
    tone(1.46, 1.10, 987.77, 0.10f, 0.40f, 3.8f);
    tone(1.66, 0.94, 1318.51, 0.075f, 0.0f, 4.0f);

    short* data = static_cast<short*>(std::malloc(static_cast<std::size_t>(frames) * channels *
                                                  sizeof(short)));
    if (!data) return {};
    for (int i = 0; i < frames; ++i) {
        const float t = static_cast<float>(i) / sampleRate;
        const float fade = smooth01(t / 0.012f) *
                           (1.0f - smooth01((t - 2.55f) / 0.35f));
        const float l = std::tanh(left[static_cast<std::size_t>(i)] * 1.18f) * fade * 0.86f;
        const float r = std::tanh(right[static_cast<std::size_t>(i)] * 1.18f) * fade * 0.86f;
        data[static_cast<std::size_t>(i) * 2] = static_cast<short>(std::lround(l * 32767.0f));
        data[static_cast<std::size_t>(i) * 2 + 1] = static_cast<short>(std::lround(r * 32767.0f));
    }
    const Wave wave{static_cast<unsigned>(frames), sampleRate, 16, channels, data};
    const Sound sound = LoadSoundFromWave(wave);
    UnloadWave(wave);
    return sound;
}

}  // namespace

void runStartupIntro(Terminal& term, float effectVolume) {
    term.refreshSize();
    IntroRenderer renderer;
    renderer.resize(term.cols(), term.rows(), term.cellW(), term.cellH());
#ifdef OVERKEY_HAS_VULKAN
    auto gpu = std::getenv("OVERKEY_DISABLE_VULKAN")
                   ? nullptr
                   : VulkanIntro::create(kIntroWidth, kIntroHeight);
    auto pipeline = gpu ? IntroFramePipeline::create(std::move(gpu)) : nullptr;
    if (!pipeline) renderer.prepare();
#else
    renderer.prepare();
#endif

    std::optional<SoundRes> sound;
    if (effectVolume > 0.0f) {
        sound.emplace(makeIntroSound());
        SetSoundVolume(sound->get(), std::clamp(effectVolume, 0.0f, 1.0f));
    }

    term.write(tui::kKittyDeleteAll);
    const auto started = Clock::now();
#ifdef OVERKEY_HAS_VULKAN
    if (pipeline) pipeline->start(started);
#endif
    if (sound) PlaySound(sound->get());
    int viewCols = term.cols(), viewRows = term.rows();
    int viewCellW = term.cellW(), viewCellH = term.cellH();
#ifdef OVERKEY_HAS_VULKAN
    uint64_t gpuSubmitted = 0;
#endif

    while (true) {
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - started).count();
        if (seconds >= kIntroSeconds) break;

        bool skip = false;
        for (const KeyEvent& event : term.poll())
            if (event.type == KeyEvent::Press) skip = true;
        if (skip) break;

        term.refreshSize();
        if (term.cols() != viewCols || term.rows() != viewRows || term.cellW() != viewCellW ||
            term.cellH() != viewCellH) {
            viewCols = term.cols();
            viewRows = term.rows();
            viewCellW = term.cellW();
            viewCellH = term.cellH();
            renderer.resize(viewCols, viewRows, viewCellW, viewCellH);
        }

        // 不設 FPS 上限。GPU/encoder 在有界 slot 內持續準備最新幀；Terminal::ready()
        // 則避免 terminal writer 堆積來不及顯示的 Kitty payload。
        if (term.ready()) {
            std::string frame;
#ifdef OVERKEY_HAS_VULKAN
            bool gpuFrame = false;
            if (pipeline) {
                if (std::optional<std::string> encoded = pipeline->take()) {
                    frame = renderer.transmit(*encoded);
                    gpuFrame = !frame.empty();
                }
                if (!pipeline->healthy()) pipeline.reset();
            } else {
                frame = renderer.frame(seconds);
            }
#else
            frame = renderer.frame(seconds);
#endif
            if (!frame.empty()) {
                // PNG 期間可能剛好收到縮放；過時的 c/r 絕不送出。
                term.refreshSize();
                if (term.cols() == viewCols && term.rows() == viewRows &&
                    term.cellW() == viewCellW && term.cellH() == viewCellH) {
                    term.write(frame);
#ifdef OVERKEY_HAS_VULKAN
                    if (gpuFrame) ++gpuSubmitted;
#endif
                }
            } else {
                std::this_thread::yield();
            }
        } else {
            std::this_thread::yield();
        }
    }

#ifdef OVERKEY_HAS_VULKAN
    const double elapsed = std::chrono::duration<double>(Clock::now() - started).count();
#endif
    if (sound) StopSound(sound->get());
#ifdef OVERKEY_HAS_VULKAN
    pipeline.reset();  // 丟棄未開始的舊工作；已開始的 PNG 最多再等一個 worker turn
    if (gpuSubmitted && std::getenv("OVERKEY_VULKAN_DEBUG"))
        std::fprintf(stderr, "Vulkan startup: %llu frames submitted in %.3fs (%.1f FPS)\n",
                     static_cast<unsigned long long>(gpuSubmitted), elapsed, gpuSubmitted / elapsed);
#endif
    term.write(std::string(tui::kKittyDeleteAll) + "\x1b[0m\x1b[2J\x1b[H");
}
