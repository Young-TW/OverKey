#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "rl_compat.h"  // raylib 音訊/影像子集（miniaudio + stb），免 OpenGL/X11

#include "frame_pacer.h"
#include "library.h"
#include "map.h"
#include "map_import.h"
#include "metric_cache.h"
#include "play.h"
#include "raii.h"
#include "scores.h"
#include "settings.h"
#include "strutil.h"
#include "tui.h"
#include "pp.h"

namespace fs = std::filesystem;
using tui::KeyEvent;
using tui::kKeyDown;
using tui::kKeyF1;
using tui::kKeyF3;
using tui::kKeyF4;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;
using tui::PixelCanvas;
using tui::Rgb;
using tui::Terminal;
using Clock = std::chrono::steady_clock;

namespace {

constexpr const char* kConfigFile = "overkey.cfg";
constexpr const char* kScoresFile = "overkey-scores.txt";
constexpr const char* kCacheFile = "overkey-cache.txt";
constexpr double kSkipLeadMs = 2000.0;  // 跳過前奏後落在第一個音符前多少 ms
constexpr double kMinIntroMs = 3000.0;  // 前奏長於此才可跳過
constexpr double kLeadInMs = 2000.0;
constexpr double kBaseApproachMs = 550.0;

const Rgb kWhite{235, 235, 235};
const Rgb kGray{130, 130, 130};
const Rgb kGold{255, 203, 0};
const Rgb kSky{102, 191, 255};
const Rgb kPurple{200, 122, 255};  // 同 raylib PURPLE，HUD Quaver rating 用
const Rgb kComboDim{70, 70, 80};   // 軌道中央大字 combo 的暗灰藍
const Rgb kSelBg{70, 55, 80};      // 選單選取列背景（同 GUI 高亮色系）
const Rgb kRule{52, 44, 64};       // 群組標頭延伸細線
const Rgb kScrollTrack{48, 48, 58};
const Rgb kScrollThumb{150, 150, 170};

// Quaver 難度值的配色階（藍→綠→黃→橘→紅→紫，對應約 0–25+ 的 rating 帶）
Rgb diffRgb(double diff) {
    if (diff < 5.0) return {102, 191, 255};
    if (diff < 10.0) return {0, 228, 48};
    if (diff < 15.0) return {255, 203, 0};
    if (diff < 20.0) return {255, 161, 0};
    if (diff < 25.0) return {230, 41, 55};
    return kPurple;
}

// 依鍵數產生音軌配色：奇數鍵正中央為金色，其餘藍/白交替
Rgb laneColor(int col, int keyCount) {
    if (keyCount % 2 == 1 && col == keyCount / 2) return kGold;
    return (col % 2 == 0) ? kSky : kWhite;
}

Rgb judgeRgb(Judgment j) {
    switch (j) {
        case Judgment::Perfect: return {102, 191, 255};
        case Judgment::Great:   return {0, 228, 48};
        case Judgment::Good:    return {255, 203, 0};
        case Judgment::Bad:     return {255, 161, 0};
        case Judgment::Miss:    return {230, 41, 55};
        default:                return kGray;
    }
}

// 把顏色往背景色 18/24/30 縮淡（a=1 原色，a=0 背景）；命中閃光與誤差刻度共用公式
Rgb fadeToBg(Rgb c, float a) {
    return {static_cast<uint8_t>(18 + (c.r - 18) * a),
            static_cast<uint8_t>(24 + (c.g - 24) * a),
            static_cast<uint8_t>(30 + (c.b - 30) * a)};
}

// osu 風垂直命中誤差條（譜面右側，上 = 早 / 下 = 晚）：中線 0ms，
// 判定視窗分段著色，每次命中留下漸淡刻度，左側白短槓為近期平均誤差。
constexpr double kErrWindowMs = 125.0;    // 對齊 core 的 kHitWindowMs
constexpr double kErrMarkFade = 2.0;      // 刻度停留漸淡秒數
constexpr std::size_t kMaxErrMarks = 24;  // 同時保留的命中刻度上限

struct ErrMark {
    double errMs;  // >0 = 偏晚按
    Judgment j;
    Clock::time_point t;
};

void drawErrorMeter(PixelCanvas& canvas, const std::deque<ErrMark>& marks,
                    Clock::time_point frameNow, int originCol, int playCells) {
    const int cols = canvas.cols();
    const int pxH = canvas.pxH();
    const int margin = cols - (originCol + playCells);  // 右側留白格數
    if (margin < 1) return;
    const int barCx = originCol + playCells + margin / 2;
    const bool wide = margin >= 4;  // 夠寬才有伸出刻度、平均槓與早/晚標籤
    const int cy = pxH / 2;
    const int halfH = pxH / 2 - 8;
    if (halfH <= 8) return;  // 終端機太矮就不畫
    const double pxPerMs = halfH / kErrWindowMs;

    // 判定視窗分段：由中心向外 Perfect→Bad，上下鏡像
    struct Band {
        double edgeMs;
        Judgment j;
    };
    static constexpr Band kBands[] = {
        {35.0, Judgment::Perfect},
        {65.0, Judgment::Great},
        {95.0, Judgment::Good},
        {125.0, Judgment::Bad},
    };
    double prevEdge = 0.0;
    for (const Band& b : kBands) {
        const int yEdge = (int)std::lround(b.edgeMs * pxPerMs);
        const int yPrev = (int)std::lround(prevEdge * pxPerMs);
        const Rgb c = fadeToBg(judgeRgb(b.j), 0.45f);  // 分段帶：淡色
        canvas.fillRect(barCx, cy - yEdge, barCx, cy - yPrev - 1, c);   // 上（early）
        canvas.fillRect(barCx, cy + yPrev + 1, barCx, cy + yEdge, c);   // 下（late）
        // 分段邊界刻度
        canvas.fillRect(barCx - (wide ? 1 : 0), cy - yEdge, barCx + (wide ? 1 : 0),
                        cy - yEdge, kGray);
        canvas.fillRect(barCx - (wide ? 1 : 0), cy + yEdge, barCx + (wide ? 1 : 0),
                        cy + yEdge, kGray);
        prevEdge = b.edgeMs;
    }
    // 0ms 中線
    canvas.fillRect(barCx - (wide ? 1 : 0), cy, barCx + (wide ? 1 : 0), cy, kWhite);

    // 命中刻度：依有號誤差定位，依判定著色，隨時間漸淡
    double visSum = 0.0;
    int visN = 0;
    for (const ErrMark& m : marks) {
        const double dt = std::chrono::duration<double>(frameNow - m.t).count();
        if (dt < 0.0 || dt >= kErrMarkFade) continue;
        const float a = static_cast<float>(1.0 - dt / kErrMarkFade);
        const double e = std::clamp(m.errMs, -kErrWindowMs, kErrWindowMs);
        const int y = cy + (int)std::lround(e * pxPerMs);
        canvas.fillRect(barCx - (wide ? 1 : 0), y - 1, barCx + (wide ? 1 : 0), y,
                        fadeToBg(judgeRgb(m.j), a));
        visSum += m.errMs;
        ++visN;
    }
    // 近期平均誤差（左側白短槓；不伸進軌道）
    if (wide && visN > 0) {
        const double mean = std::clamp(visSum / visN, -kErrWindowMs, kErrWindowMs);
        const int y = cy + (int)std::lround(mean * pxPerMs);
        const int dashCol = std::max(barCx - 3, originCol + playCells);
        canvas.fillRect(dashCol, y, dashCol, y, kWhite);
    }
    // 早/晚標籤（5 格寬，barCx-2 起算）
    if (wide) {
        canvas.putText(barCx - 2, (cy - halfH) / 8 - 1, "early", kGray);
        canvas.putText(barCx - 2, (cy + halfH) / 8 + 1, "late", kGray);
    }
}

// 大數字點陣字型（3x5）：經 pixel layer 放大輸出即呈現色塊字元效果
constexpr uint8_t kDigitFont[10][5] = {
    {0b111, 0b101, 0b101, 0b101, 0b111},  // 0
    {0b010, 0b110, 0b010, 0b010, 0b111},  // 1
    {0b111, 0b001, 0b111, 0b100, 0b111},  // 2
    {0b111, 0b001, 0b111, 0b001, 0b111},  // 3
    {0b101, 0b101, 0b111, 0b001, 0b001},  // 4
    {0b111, 0b100, 0b111, 0b001, 0b111},  // 5
    {0b111, 0b100, 0b111, 0b101, 0b111},  // 6
    {0b111, 0b001, 0b010, 0b010, 0b010},  // 7
    {0b111, 0b101, 0b111, 0b101, 0b111},  // 8
    {0b111, 0b101, 0b111, 0b001, 0b111},  // 9
};

// 大字母點陣（3x5）：結算評級（SS/S/A/B/C/D）用
constexpr uint8_t kLetterFont[5][5] = {
    {0b111, 0b100, 0b111, 0b001, 0b111},  // S
    {0b010, 0b101, 0b111, 0b101, 0b101},  // A
    {0b110, 0b101, 0b110, 0b101, 0b110},  // B
    {0b011, 0b100, 0b100, 0b100, 0b011},  // C
    {0b110, 0b101, 0b101, 0b101, 0b110},  // D
};

const uint8_t* bigGlyphOf(char c) {
    if (c >= '0' && c <= '9') return kDigitFont[c - '0'];
    switch (c) {
        case 'S': return kLetterFont[0];
        case 'A': return kLetterFont[1];
        case 'B': return kLetterFont[2];
        case 'C': return kLetterFont[3];
        case 'D': return kLetterFont[4];
        default: return nullptr;
    }
}

// 以色塊字元畫出放大文字（數字 + 評級字母）：cx 為水平中心（格），cyPx 為垂直中心
// （像素）。每個字形點放大為 nx 格寬 × ny 像素高（ny=8＝一格高）。
void drawBigText(PixelCanvas& canvas, std::string s, int cx, int cyPx, Rgb color,
                 int nx = 2, int ny = 8) {
    if (s.size() > 6) s.resize(6);  // 避免超出版面
    const int glyphW = 3 * nx;
    const int gap = nx;
    const int totalW = (int)s.size() * (glyphW + gap) - gap;
    const int x0 = cx - totalW / 2;
    const int y0 = cyPx - (5 * ny) / 2;
    for (std::size_t d = 0; d < s.size(); ++d) {
        const uint8_t* glyph = bigGlyphOf(s[d]);
        if (!glyph) return;  // 非預期字元整個不畫（評級只會是 SABCD）
        const int dx = x0 + (int)d * (glyphW + gap);
        for (int row = 0; row < 5; ++row)
            for (int col = 0; col < 3; ++col)
                if (glyph[row] & (1 << (2 - col)))
                    canvas.fillRect(dx + col * nx, y0 + row * ny,
                                    dx + col * nx + nx - 1, y0 + row * ny + ny - 1,
                                    color);
    }
}

void drawBigDigits(PixelCanvas& canvas, int value, int cx, int cyPx, Rgb color,
                   int nx = 2, int ny = 8) {
    drawBigText(canvas, std::to_string(value), cx, cyPx, color, nx, ny);
}

// 評級配色（同 GUI）：SS/S 金、A 綠、D 紅、B/C 天藍
Rgb gradeRgb(const char* g) {
    if (g[0] == 'S') return kGold;
    if (g[0] == 'A') return {0, 228, 48};
    if (g[0] == 'D') return {230, 41, 55};
    return kSky;
}

static_assert(ScoreRecord::kHistBins == PlaySession::kHistBins,
              "ScoreRecord::hist 需與 PlaySession 直方圖同尺寸");

// 結算畫面共用資料：遊玩結束由 PlaySession 填入，選單歷史回放任由 ScoreRecord 填入
struct ResultScreenData {
    std::string title;
    std::string grade;
    double accuracy = 0.0;
    int score = 0;
    int maxCombo = 0;
    RatingEstimate rating{};           // 由呼叫端以 estimateRatings* 算好
    std::array<int, 5> counts{};       // Perfect/Great/Good/Bad/Miss
    std::array<int, PlaySession::kHistBins> hist{};
    int errSamples = 0;
    double meanErrMs = 0.0;
    int suggestedOffsetMs = 0;         // 由呼叫端算好（成績建立時的 offset - mean）
    std::string footer;                // NEW RECORD / BEST / RATE 等；空字串不顯示
    Rgb footerColor = kGray;
    bool footerHighlight = false;      // NEW RECORD 的暗金底條
};

// 遊玩後結算與選單歷史回放共用的繪製（純繪圖，按鍵由呼叫端處理）
void drawResultScreen(PixelCanvas& canvas, int cols, int rows, const ResultScreenData& d) {
    const int cx = cols / 2;
    canvas.putText(cx - 3, 1, "RESULT", kWhite);
    {  // 譜面標題（對齊 GUI；CJK 已有寬字元排版）
        const std::string t = strutil::ellipsizeDisplay(d.title, cols - 12);
        canvas.putText(cx - strutil::displayWidth(t) / 2, 2, t, kGray);
    }

    // 大評級（色塊字，佔 4..8 列）：終端太矮時退回一般文字
    const bool big = rows >= 20;
    const char* g = d.grade.c_str();
    if (big) {
        drawBigText(canvas, g, cx, 4 * 8 + 20, gradeRgb(g));  // 佔 4..8 列
    } else {
        canvas.putText(cx - (int)d.grade.size() / 2, 4, g, gradeRgb(g));
    }

    // 左欄：總體數據（同 GUI 的標籤與配色）
    char buf[64];
    const int statsTop = big ? 10 : 6;
    const int lx = std::max(1, cx - 22);
    int ly = statsTop;
    auto stat = [&](const char* label, const char* fmt, auto v, Rgb c) {
        // 最長標籤 13 字（QUAVER RATING）+ 2 格間隔，數值再長（QR 可到 60+）也不貼字
        std::snprintf(buf, sizeof(buf), "%-15s", label);
        canvas.putText(lx, ly, buf, kGray);
        std::snprintf(buf, sizeof(buf), fmt, v);
        canvas.putText(lx + 15, ly++, buf, c);
    };
    stat("ACCURACY", "%.2f%%", d.accuracy, kWhite);
    stat("SCORE", "%d", d.score, kWhite);
    stat("MAX COMBO", "%d", d.maxCombo, kGold);
    stat("QUAVER DIFF", "%.2f", d.rating.quaverDiff, kWhite);
    stat("QUAVER RATING", "%.2f", d.rating.quaverRating, kPurple);
    stat("OSU STAR", "%.2f\xE2\x98\x85", d.rating.osuStar, kWhite);
    stat("OSU PP", "%.2f", d.rating.osuPP, kGold);

    // 右欄：各判定等級次數（依判定著色）
    const Judgment tiers[] = {Judgment::Perfect, Judgment::Great, Judgment::Good,
                              Judgment::Bad, Judgment::Miss};
    const int rx = std::min(cols - 14, cx + 4);
    int ry = statsTop;
    for (int t = 0; t < 5; ++t) {
        std::snprintf(buf, sizeof(buf), "%-8s %d", judgeName(tiers[t]), d.counts[t]);
        canvas.putText(rx, ry++, buf, judgeRgb(tiers[t]));
    }

    // 誤差直方圖（對齊 GUI）：41 bin 以 0ms 為中心，中央藍、中距金、兩端紅；
    // 空間不足（圖 + 下方 4 列文字排不下）時略過，mean 行仍照常顯示。
    const int histTop = statsTop + 8;
    const bool fitHist = rows - histTop >= 8 && cols >= 50 && d.errSamples > 0;
    int afterHist = histTop;
    if (fitHist) {
        const auto& hist = d.hist;
        int peak = 1;
        for (int v : hist) peak = std::max(peak, v);
        const int histRows = std::min(5, rows - histTop - 5);
        const int gw = std::min(cols - 16, 61);  // 圖寬（格）
        const int gx = (cols - gw) / 2;
        const int gBottom = (histTop + histRows) * 8 - 1;  // 圖底像素（含）
        const int gh = histRows * 8;
        canvas.fillRect(gx + gw / 2, gBottom - gh + 1, gx + gw / 2, gBottom,
                        {70, 70, 80});  // 0ms 中線
        constexpr int bins = PlaySession::kHistBins;
        for (int i = 0; i < bins; ++i) {
            if (hist[i] == 0) continue;
            const int x0 = gx + i * gw / bins;
            const int x1 = gx + (i + 1) * gw / bins - 1;
            const int h =
                std::max(1, static_cast<int>(std::lround(static_cast<double>(hist[i]) / peak * gh)));
            const double off = std::abs(i - bins / 2) / (bins / 2.0);
            const Rgb c = off < 0.35 ? kSky : (off < 0.7 ? kGold : Rgb{230, 41, 55});
            canvas.fillRect(x0, gBottom - h + 1, x1, gBottom, c);
        }
        const int labelRow = histTop + histRows;
        canvas.putText(gx, labelRow, "early", kGray);
        canvas.putText(gx + gw - 4, labelRow, "late", kGray);
        canvas.putText(cx - 6, labelRow, "timing error", kGray);
        afterHist = labelRow + 1;
    }
    if (d.errSamples > 0) {
        std::snprintf(buf, sizeof(buf), "mean %+.1fms  suggested offset %+dms", d.meanErrMs,
                      d.suggestedOffsetMs);
        canvas.putText(cx - (int)std::strlen(buf) / 2, afterHist++, buf, kGold);
    }
    ++afterHist;
    if (!d.footer.empty()) {
        if (d.footerHighlight)  // 破紀錄：金字 + 暗金底條（選單高亮手法）
            canvas.fillRectBg(cx - 8, afterHist, cx + 7, afterHist, {60, 48, 16});
        canvas.putText(cx - (int)d.footer.size() / 2, afterHist, d.footer, d.footerColor);
    }
    canvas.putText(cx - 10, rows - 1, "enter / esc to return", kGray);
}

int normKey(int k) { return (k >= 'A' && k <= 'Z') ? k + 32 : k; }

int laneOf(int code, const int* keys, int keyCount) {
    for (int c = 0; c < keyCount; ++c)
        if (normKey(keys[c]) == normKey(code)) return c;
    return -1;
}

// 程式合成短促打擊聲（與 GUI 版相同手法）
Sound makeHitSound() {
    constexpr int sr = 44100;
    constexpr int n = static_cast<int>(sr * 0.05f);
    auto* data = static_cast<short*>(std::malloc(n * sizeof(short)));
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / sr;
        const float env = std::exp(-t * 55.0f);
        const float tone = std::sin(2.0f * PI * 880.0f * t);
        const float noise = (static_cast<float>(std::rand()) / RAND_MAX) * 2.0f - 1.0f;
        const float v = env * (0.6f * tone + 0.4f * noise * std::exp(-t * 180.0f));
        data[i] = static_cast<short>(std::clamp(v, -1.0f, 1.0f) * 28000.0f);
    }
    const Wave w{static_cast<unsigned>(n), static_cast<unsigned>(sr), 16, 1, data};
    const Sound s = LoadSoundFromWave(w);
    UnloadWave(w);
    return s;
}

struct Entry {
    fs::path path;
    std::string label;
    MapMetrics metrics;  // 延遲載入排序指標（摘要／難度），背景執行緒補齊
    int keyCount = 0;    // 掃描時探測得知（鍵數篩選用）
};

// 顯示列：一般項目（entry 為 entries 索引）或群組標頭（entry = -1）
struct MenuRow {
    int entry;
    std::string header;
};

// 探測單一譜面檔；支援（mania 4K–7K）則填入 out 回傳 true。指標優先套磁碟快取。
bool tryMakeEntry(const fs::path& dir, const fs::path& p, const MenuCache& cache,
                  Entry& out) {
    if (p.extension() != ".osu" && p.extension() != ".qua") return false;
    const BeatmapHeader h = probeBeatmap(p);
    if (!h.isSupported()) return false;
    std::string label = h.label();
    if (label.empty()) label = p.lexically_relative(dir).replace_extension("").string();
    out = Entry{p, std::move(label), {}, h.keyCount};
    cache.apply(p, out.metrics);  // 快取有的摘要／難度直接補上，背景就不必重算
    return true;
}

std::vector<Entry> scanMaps(const fs::path& dir, const MenuCache& cache) {
    std::vector<Entry> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(
             dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        Entry e;
        if (tryMakeEntry(dir, it->path(), cache, e)) out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(),
              [](const Entry& a, const Entry& b) { return a.label < b.label; });
    return out;
}

// 撈背景匯入器新解出的譜面插進清單（保留目前選取項），供選單迴圈每幀呼叫。
void ingestNewMaps(MapImporter& importer, const fs::path& dir, std::vector<Entry>& entries,
                   int& selected, const MenuCache& cache) {
    std::vector<fs::path> fresh = importer.drainNewMaps();
    if (fresh.empty()) return;
    const fs::path selPath = entries.empty() ? fs::path{} : entries[selected].path;
    for (const auto& p : fresh) {
        if (std::any_of(entries.begin(), entries.end(),
                        [&](const Entry& e) { return e.path == p; }))
            continue;
        Entry e;
        if (tryMakeEntry(dir, p, cache, e)) entries.push_back(std::move(e));
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.label < b.label; });
    if (!selPath.empty()) {
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [&](const Entry& e) { return e.path == selPath; });
        if (it != entries.end()) selected = static_cast<int>(it - entries.begin());
    }
}

constexpr auto kFramePeriod = std::chrono::microseconds(1000000 / 500);  // 目標 500fps（螢幕上限）
constexpr auto kMenuPeriod = std::chrono::milliseconds(8);  // 選單／預覽 125fps

// 常駐背景載入執行緒（建一次重複用；避免 std::async 每次新建 thread 造成切歌抽幀）
class Loader {
public:
    // lowPriority：可延後的 CPU 工作（難度計算），不與主迴圈搶效能核心
    explicit Loader(bool lowPriority = false)
        : worker_([this, lowPriority] {
              if (lowPriority) lowerThreadPriority();
              run();
          }) {}
    ~Loader() {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }
    template <class F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<F>> {
        using R = std::invoke_result_t<F>;
        auto task = std::make_shared<std::packaged_task<R()>>(std::forward<F>(f));
        std::future<R> fut = task->get_future();
        {
            std::lock_guard<std::mutex> lk(m_);
            q_.push([task] { (*task)(); });
        }
        cv_.notify_one();
        return fut;
    }
    void post(std::function<void()> f) {  // 射後不理（如卸載舊音樂）
        {
            std::lock_guard<std::mutex> lk(m_);
            q_.push(std::move(f));
        }
        cv_.notify_one();
    }

private:
    void run() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return stop_ || !q_.empty(); });
                if (stop_ && q_.empty()) return;
                job = std::move(q_.front());
                q_.pop();
            }
            job();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> q_;
    bool stop_ = false;
    std::thread worker_;  // 最後宣告：啟動時上面的成員須已建構完成
};

// 重繪率統計：avg / 1% low / 0.1% low（取最差幀時間換算）。
// 只計實際送往終端機的幀，因終端機跟不上而略過的不算。
struct FpsMeter {
    static constexpr std::size_t N = 2000;  // 取樣視窗（幀）
    static constexpr auto kStatInterval = std::chrono::milliseconds(500);
    double avg = 0, low1 = 0, low01 = 0;

    FpsMeter() {
        s_.reserve(N);
        worst_.reserve(N);
    }
    void frame(Clock::time_point now) {
        if (last_ != Clock::time_point{}) {
            const double ms = std::chrono::duration<double, std::milli>(now - last_).count();
            if (s_.size() < N) s_.push_back(ms);
            else { s_[idx_] = ms; idx_ = (idx_ + 1) % N; }
        }
        last_ = now;
        if (now - statAt_ >= kStatInterval) {
            statAt_ = now;
            updateStats();
        }
    }

private:
    void updateStats() {
        if (s_.empty()) return;
        double sum = 0;
        for (double v : s_) sum += v;
        avg = 1000.0 * s_.size() / sum;
        // 只需最差的 1%，部分排序即可；緩衝重用，統計本身不製造尖刺
        const std::size_t k1 = std::max<std::size_t>(1, s_.size() / 100);
        const std::size_t k01 = std::max<std::size_t>(1, s_.size() / 1000);
        worst_.assign(s_.begin(), s_.end());
        std::partial_sort(worst_.begin(), worst_.begin() + k1, worst_.end(),
                          std::greater<double>());
        auto low = [&](std::size_t k) {
            double a = 0;
            for (std::size_t i = 0; i < k; ++i) a += worst_[i];
            return 1000.0 * k / a;
        };
        low1 = low(k1);
        low01 = low(k01);
    }
    std::vector<double> s_;  // 幀時間(ms)
    std::vector<double> worst_;
    std::size_t idx_ = 0;
    Clock::time_point last_{}, statAt_{};
};

constexpr int kMenuQuit = -1;
constexpr int kMenuSettings = -2;
constexpr int kMenuMods = -3;
constexpr int kMenuResult = -4;  // 回放選取譜面的歷史最佳結算

constexpr float kRateMin = 0.5f;
constexpr float kRateMax = 2.0f;
constexpr float kRateStep = 0.05f;

// rate 是否偏離 1.0x（用容差，避免 0.05f 累積誤差誤判 1.00x 為 mod）
bool rateModded(float r) { return std::abs(r - 1.0f) > 1e-3f; }

constexpr const char* kKittyDeleteAll = "\x1b_Ga=d,d=A,q=2\x1b\\";  // 刪除所有 kitty 圖片
constexpr const char* kKittyClearPlacements =
    "\x1b_Ga=d,d=a,q=2\x1b\\";  // 只刪放置、保留圖片資料

// kitty 圖片放置的 diff：放置會留在畫面上，內容與上一幀相同就不重送。
class PlacementDiff {
public:
    // 回傳本幀要送出的序列（先清舊放置再放新的）；沒有變化則為空
    const std::string& update(const std::string& cur) {
        out_.clear();
        if (cur == shown_ && !stale_) return out_;
        if (!shown_.empty() || !cur.empty()) {
            out_ = kKittyClearPlacements;
            out_ += cur;
        }
        shown_ = cur;
        stale_ = false;
        return out_;
    }
    void invalidate() { stale_ = true; }  // 圖片重傳／終端縮放後，下次強制重放

private:
    std::string shown_, out_;
    bool stale_ = false;
};

// 為每個軌道傳輸一張圓形 PNG（透明底），image id = lane+1；只傳不顯示（a=t）。
std::string transmitLaneCircles(int keyCount) {
    std::string s;
    for (int c = 0; c < keyCount; ++c) {
        const Rgb lc = laneColor(c, keyCount);
        Image im = GenImageColor(64, 64, Color{0, 0, 0, 0});
        ImageDrawCircle(&im, 32, 32, 31, Color{lc.r, lc.g, lc.b, 255});
        int sz = 0;
        unsigned char* png = ExportImageToMemory(im, ".png", &sz);
        std::string b64 = (png && sz > 0) ? tui::base64Encode(png, (size_t)sz) : "";
        if (png) MemFree(png);
        UnloadImage(im);
        constexpr size_t CH = 4000;
        for (size_t i = 0; i < b64.size(); i += CH) {
            const bool first = (i == 0), last = (i + CH >= b64.size());
            s += "\x1b_G";
            if (first) {
                char h[48];
                std::snprintf(h, sizeof(h), "a=t,f=100,t=d,i=%d,q=2,", c + 1);
                s += h;
            }
            s += last ? "m=0" : "m=1";
            s += ";";
            s += b64.substr(i, CH);
            s += "\x1b\\";
        }
    }
    return s;
}

// 用 kitty graphics protocol 顯示封面：解碼 → PNG → base64 → APC 分塊傳輸並顯示。
// col/row 為 1-based 游標位置，boxCols/boxRowsMax 為可用面板（格）；圖只允許等比縮放，
// 在面板內等比 fit 並水平置中，回傳實際放置寬高 outCols/outRows 與左緣 outLeft（0-based）。
// 回傳要寫入終端機的跳脫序列；失敗回空字串。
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

// 譜面背景圖的 kitty image id（避開軌道圓形佔用的 1-7）
constexpr int kBgImageId = 200;
constexpr double kBgDim = 0.45;  // 背景調暗比例，避免干擾 HUD 與讀譜

// 傳輸譜面背景圖：解碼 → 縮小 → 調暗 → PNG → base64 → 只傳輸不顯示（a=t），
// image id = 200，供遊玩中每幀放置到軌道兩側空白。outW/outH 回傳縮放後像素尺寸。
// 失敗回傳空字串。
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
    return s;
}

// 背景載入的試聽（已在背景 Play+Seek 到副歌點，避免主執行緒 MP3 seek 卡頓）
struct PreviewLoad {
    Music music{};
    double start = 0.0;
};

// 背景建構封面圖片序列的結果
struct CoverResult {
    std::string seq;
    int rows = 0;
    int cols = 0;     // 實際放置寬（格，等比 fit 後）
    int leftCol = 0;  // 置中後的左緣（0-based）
    fs::path path;
};

// 預覽背景圖的背景建構結果（同遊玩：調暗、image id 200、只傳不顯示）
struct BgLoad {
    std::string seq;
    int w = 0, h = 0;
    int entry = -1;
};

// 選單詳情：摘要 + 預先算好的難度（背景執行緒產生）
struct MenuInfo {
    BeatmapInfo info;
    std::vector<ManiaNote> notes;  // 完整音符（F1 預覽用；摘要解析時順便載入）
    double quaverDiff = 0.0;
    double osuStar = 0.0;
};

// 選單預覽（F1）版面常數
constexpr double kPreviewFadeSec = 0.18;  // 自動命中閃光漸淡秒數（同遊玩閃光）

// Quaver 式選單預覽：全畫面自動播放迷你軌道（跟隨 hover 副歌試聽同步滾動；無音檔時自走
// 整圖循環），底部為全圖音符密度圖兼播放位置條。版面與音符樣式皆對齊實際遊玩
// （laneCells 公式、approach＝設定的 scroll speed、軌道中央暗色 combo 大字）。
// flash 就地更新：音符頭/尾在本幀越線即記。
void drawMapPreview(PixelCanvas& canvas, const std::string& label, const MenuInfo* info,
                    double timeMs, double prevTimeMs,
                    std::array<Clock::time_point, 7>& flash, const std::vector<int>& density,
                    double endMs, Clock::time_point now, double approachMs, int bgImgW,
                    int bgImgH, int noteShape, float noteScale, std::string& imgOut) {
    const int cols = canvas.cols();
    const int rows = canvas.rows();
    canvas.putText(2, 0, "MAP PREVIEW", kGold);
    canvas.putText(14, 0, strutil::ellipsizeDisplay(label, std::max(0, cols - 16)), kGray);
    canvas.putText(2, 1, "f1/p/esc close   up/down map   left/right seek 5s", kGray);

    if (info == nullptr || info->notes.empty()) {
        const char* msg = (info == nullptr) ? "analyzing map..." : "no notes";
        canvas.putText(cols / 2 - (int)std::strlen(msg) / 2, rows / 2, msg, kGray);
        return;
    }
    const int keyCount = std::clamp(info->info.keyCount, 4, 7);
    const int laneCells = std::clamp((cols - 4) / keyCount, 2, 12);  // 同遊玩公式
    const int playCells = laneCells * keyCount;
    const int originCol = (cols - playCells) / 2;
    const int judgePxY = (rows - 6) * 8;
    const double pxPerMs = judgePxY / approachMs;

    // 自動命中閃光（恆 Perfect）：判定線上方依判定著色、淡出的亮塊（每軌獨立）
    for (int c = 0; c < keyCount; ++c) {
        const double dt = std::chrono::duration<double>(now - flash[c]).count();
        if (dt < 0.0 || dt >= kPreviewFadeSec) continue;
        const float a = static_cast<float>(1.0 - dt / kPreviewFadeSec);
        const int cx0 = originCol + c * laneCells;
        canvas.fillRect(cx0, judgePxY - 10, cx0 + laneCells - 1, judgePxY - 2,
                        fadeToBg(judgeRgb(Judgment::Perfect), a));
    }
    // 判定線（3 像素粗）
    canvas.fillRect(originCol, judgePxY - 1, originCol + playCells - 1, judgePxY + 1, kWhite);

    // 背景圖放置（z=-2 壓在文字下）：單張圖等比鋪滿全螢幕，再以 source crop 只顯示軌道
    // 左右兩側（同遊玩；每幀重建以跟隨縮放）
    if (bgImgW > 0 && bgImgH > 0) {
        const double aspect = static_cast<double>(bgImgW) / bgImgH;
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
            const int x = (int)std::lround((double)(b - boxCol) / boxW * bgImgW);
            const int w = std::max(1, (int)std::lround((double)(e - b) / boxW * bgImgW));
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,x=%d,w=%d,c=%d,r=%d,z=-2,C=1,q=2"
                          "\x1b\\",
                          boxRow + 1, b + 1, kBgImageId, pid, x, w, e - b, boxH);
            imgOut += buf;
        };
        placeCrop(0, originCol, 1);
        placeCrop(originCol + playCells, cols, 2);
    }

    // Combo（自動全中）：頭＋長押尾各算一個判定單位（同 PlaySession 的計法），
    // 以遊玩同款的暗色大字畫在軌道中央、音符下層
    const auto& notes = info->notes;
    int combo = 0;
    for (const ManiaNote& n : notes) {
        if (n.startTime <= timeMs) ++combo;
        if (n.endTime > 0 && n.endTime <= timeMs) ++combo;
    }
    if (combo > 0)
        drawBigDigits(canvas, combo, originCol + playCells / 2, judgePxY / 2, kComboDim);

    // 音符（樣式跟隨設定的 noteShape/noteScale，與遊玩渲染相同）：已越線的視為命中不畫；
    // 長押按住時頭貼判定線。頭/尾在本幀越線 → 記閃光
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const ManiaNote& n = notes[i];
        const int last = (n.endTime > 0) ? n.endTime : n.startTime;
        if (last < timeMs) continue;
        if (n.startTime > timeMs + approachMs) continue;
        const int cx0 = originCol + n.column * laneCells;
        const int cx1 = cx0 + laneCells - 1;
        const bool holding = n.endTime > 0 && timeMs >= n.startTime;
        const int headY =
            holding ? judgePxY
                    : judgePxY - static_cast<int>(std::lround((n.startTime - timeMs) * pxPerMs));
        const Rgb nc = laneColor(n.column, keyCount);

        // Round 1（八分塊）：逐欄依圓方程式算高度；不畫伸進長條那半
        auto circleCap = [&](int centerPx, int half) {
            const double R = laneCells / 2.0;
            for (int dx = 0; dx < laneCells; ++dx) {
                const double ex = (dx + 0.5) - R;
                if (std::abs(ex) > R) continue;
                const int halfPx = (int)std::lround(std::sqrt(R * R - ex * ex) * 4.0);
                int top = centerPx - halfPx, bot = centerPx + halfPx;
                if (half == 1) top = centerPx;  // 下半
                if (half == 2) bot = centerPx;  // 上半
                canvas.fillRect(cx0 + dx, top, cx0 + dx, bot, nc);
            }
        };
        // Round 2（kitty 圖片，實驗性）：placement id 每顆唯一
        auto place = [&](int centerPx, int placementId) {
            const int r = std::max(1, laneCells / 2);
            const int rowTop = centerPx / 8 - r / 2;
            if (rowTop + r <= 0 || rowTop >= rows) return;
            char b[112];
            std::snprintf(b, sizeof(b),
                          "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,c=%d,r=%d,C=1,q=2\x1b\\",
                          rowTop + 1, cx0 + 1, n.column + 1, placementId, laneCells, r);
            imgOut += b;
        };
        const int pid = static_cast<int>(i) + 1;

        if (n.endTime > 0) {  // 長押身體 + 尾端圓
            const int tailY =
                judgePxY - static_cast<int>(std::lround((n.endTime - timeMs) * pxPerMs));
            canvas.fillRect(cx0, std::min(headY, tailY), cx1, std::max(headY, tailY), nc);
            if (noteShape == 1 && tailY > -64 && tailY < rows * 8 + 64)
                circleCap(tailY, 2);
            else if (noteShape == 2)
                place(tailY, pid + 1000000);
        }
        if (headY >= 0 && headY <= judgePxY + 4) {
            if (noteShape == 1) {
                circleCap(headY, n.endTime > 0 ? 1 : 0);
            } else if (noteShape == 2) {
                place(headY, pid);
            } else {
                const int th = std::clamp((int)std::lround(10 * noteScale), 3, 64);
                canvas.fillRect(cx0, headY - (th - 2), cx1, headY + 1, nc);
            }
        }
        if ((n.startTime > prevTimeMs && n.startTime <= timeMs) ||
            (n.endTime > 0 && n.endTime > prevTimeMs && n.endTime <= timeMs))
            flash[n.column] = now;
    }

    // 時間標籤 + 全圖音符密度（最底列）：密度長條 + 播放位置游標，兼作 seek 進度條
    char tbuf[40];
    const int curS = static_cast<int>(std::max(0.0, timeMs) / 1000.0);
    const int totS = static_cast<int>(endMs / 1000.0);
    std::snprintf(tbuf, sizeof(tbuf), "%d:%02d / %d:%02d", curS / 60, curS % 60, totS / 60,
                  totS % 60);
    canvas.putText(2, rows - 2, tbuf, kGray);
    canvas.putText(cols / 2 - 4, rows - 2, "autoplay", kGold);
    const int bins = static_cast<int>(density.size());
    if (bins > 0 && endMs > 0.0) {
        int peak = 1;
        for (int v : density) peak = std::max(peak, v);
        const int gx = 2;
        const int gw = cols - 4;
        const int gy = (rows - 1) * 8 + 1;  // 圖頂像素
        constexpr int gh = 5;               // 圖高（像素）
        for (int i = 0; i < bins; ++i) {
            if (density[i] == 0) continue;
            const int x0 = gx + i * gw / bins;
            const int x1 = gx + (i + 1) * gw / bins - 1;
            const double v = static_cast<double>(density[i]) / peak;
            const int h = std::max(1, static_cast<int>(std::lround(v * (gh - 1))));
            canvas.fillRect(x0, gy + gh - h, x1, gy + gh - 1,
                            fadeToBg(kSky, 0.35f + 0.65f * static_cast<float>(v)));
        }
        canvas.fillRect(gx, gy + gh, gx + gw - 1, gy + gh, kScrollTrack);  // 底線
        const int xc =
            gx + static_cast<int>(std::clamp(timeMs / endMs, 0.0, 1.0) * (gw - 2));
        canvas.fillRect(xc, gy, xc + 1, gy + gh, kWhite);  // 播放游標
    }
}

// 回傳 kMenuQuit=離開、kMenuSettings=設定，否則為選擇的 index；
// sortKey/sortAsc 由呼叫端持有，跨場次保留排序/分組狀態
int runMenu(Terminal& term, std::vector<Entry>& entries, int& selected,
            const Settings& settings, float rate, bool autoPlay, const ScoreBook& scores,
            MapImporter& importer, const fs::path& mapsDir, SortKey& sortKey, bool& sortAsc,
            int& keyFilter, MenuCache& cache) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    Loader loader;  // 常駐背景載入執行緒
    std::optional<MenuInfo> info;
    int infoFor = -1;
    std::future<MenuInfo> infoLoad;  // 背景解析中的摘要（含難度）
    int infoLoadFor = -1;

    std::optional<MusicRes> preview;      // hover 副歌試聽
    fs::path previewPath;                 // 正在播放的音訊檔（空＝無）
    std::future<PreviewLoad> pendingLoad; // 背景載入（含 Play+Seek）
    fs::path pendingPath;
    auto selChangedAt = Clock::now();
    double previewStart = 0.0;
    int lastSel = selected;
    auto prev = Clock::now();
    FpsMeter fps;

    fs::path coverPath;   // 已顯示的封面檔（空＝無）
    int coverRows = 0;    // 封面佔用列數
    std::future<CoverResult> coverLoad;  // 背景解碼中的封面
    fs::path coverPending;
    const int coverCol = term.cols() / 2 + 2;  // 面板起始欄（1-based）
    const int coverRow = 5;                     // 面板起始列（1-based；避開第 4 列的鍵數篩選指示）

    // 譜面預覽（F1，Quaver 式自動播放）狀態
    bool previewing = false;
    double pvTime = -1.0;      // 平滑播放頭（ms）；<0 ＝ 進場首幀再初始化
    double pvPrevTime = 0.0;   // 上一幀播放頭（自動命中偵測用）
    double pvLastAudio = -1.0;  // 上一幀音訊位置（試聽繞回偵測用）
    std::array<Clock::time_point, 7> pvFlash{};  // 各軌自動命中閃光時間
    std::vector<int> pvDensity;  // 全圖音符密度（底部 seek 條）
    double pvEndMs = 0.0;      // 最後音符時間（密度圖/時間軸右端）
    int pvBuiltFor = -1;       // 密度圖已為哪個 entry 建構
    int pvCirclesFor = -1;     // kitty 圓形音符（shape 2）已傳輸的鍵數；-1 ＝ 未傳
    int pvBgFor = -1;          // 背景圖已傳輸的 entry（-1＝無）
    int pvBgW = 0, pvBgH = 0;  // 已傳輸背景的像素尺寸（放置 source crop 用）
    int pvBgLoadingFor = -1;   // 背景建構中的 entry
    std::future<BgLoad> pvBgLoad;
    PlacementDiff pvPlacements;
    std::string imgOut;        // 本幀的 kitty 放置（背景 + 圓形音符）

    // 搜尋（/ 進入、Esc 清除）：query 為即時子字串篩選；filtered 存 entries 索引（顯示順序）
    std::string query;
    bool searching = false;
    std::vector<int> filtered;
    std::vector<MenuRow> rows;  // 項目 + 群組標頭混排的顯示列（捲動以列為單位）
    bool filterDirty = true;
    std::size_t lastCount = 0;
    // 每譜面最佳成績的快取：等第排序／分組與列首等第徽標共用。scores 在選單期間不會
    // 變動（打完譜回選單會整個重建 runMenu），只在譜面數量變動時整批重查。
    std::vector<ScoreRecord> bests;
    auto refilter = [&] {
        if (bests.size() != entries.size()) {
            bests.assign(entries.size(), ScoreRecord{});
            for (int i = 0; i < static_cast<int>(entries.size()); ++i)
                bests[i] = scores.best(entries[i].path.string());
        }
        auto rowOf = [&](int i) {
            return SortRow{&entries[i].label, &entries[i].metrics, &bests[i]};
        };
        filtered.clear();
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (!keyFilterAllows(keyFilter, entries[i].keyCount)) continue;
            if (query.empty() || strutil::icontains(entries[i].label, query))
                filtered.push_back(i);
        }
        std::sort(filtered.begin(), filtered.end(), [&](int a, int b) {
            return sortRowLess(sortKey, sortAsc, rowOf(a), rowOf(b));
        });
        // 重建顯示列（搜尋中不插群組標頭，維持平清單）
        rows.clear();
        std::string lastGroup;
        for (const int idx : filtered) {
            if (query.empty()) {
                std::string g = groupName(sortKey, rowOf(idx));
                if (g != lastGroup) {
                    rows.push_back(MenuRow{-1, g});
                    lastGroup = std::move(g);
                }
            }
            rows.push_back(MenuRow{idx, {}});
        }
        if (!filtered.empty() &&
            std::find(filtered.begin(), filtered.end(), selected) == filtered.end())
            selected = filtered[0];  // 舊選取被篩掉 → 跳到第一個符合項
        filterDirty = false;
        lastCount = entries.size();
    };
    auto stepSel = [&](int dir) {  // 在 filtered 視圖內移動（環狀）
        if (filtered.empty()) return;
        const auto it = std::find(filtered.begin(), filtered.end(), selected);
        const int pos = (it == filtered.end()) ? 0 : static_cast<int>(it - filtered.begin());
        const int n = static_cast<int>(filtered.size());
        selected = filtered[((pos + dir) % n + n) % n];
    };

    // 背景指標計算（長度／音符／難度排序用）：獨立執行緒避免擋住試聽與摘要載入。
    // 換排序鍵時翻動 stop 旗標讓佇列中的舊任務快速返回；已完成結果照樣可併入快取。
    Loader metricLoader{true};
    auto metricStop = std::make_shared<std::atomic<bool>>(false);
    struct MetricJob {
        fs::path path;
        std::future<MapMetrics> fut;
    };
    std::vector<MetricJob> metricJobs;
    int metricTotal = 0;
    bool metricScanning = false;

    // 離開選單：排序狀態與已算好的指標寫回磁碟快取（無變更時 save 為 no-op）
    auto leave = [&](int r) {
        *metricStop = true;
        cache.setSort(static_cast<int>(sortKey), sortAsc);
        cache.save();
        if (!coverPath.empty()) term.write(kKittyDeleteAll);
        return r;
    };

    const RealtimeScope realtime{kMenuPeriod};
    FramePacer pacer{kMenuPeriod};
    while (true) {
        const auto frameStart = Clock::now();
        const double frameDtMs =
            std::chrono::duration<double, std::milli>(frameStart - prev).count();
        prev = frameStart;

        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows()) {
            canvas.resize(term.cols(), term.rows());
            pvPlacements.invalidate();
        }

        ingestNewMaps(importer, mapsDir, entries, selected,
                      cache);  // 背景解壓的新譜面即時進清單
        if (filterDirty || entries.size() != lastCount) refilter();

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 3) return leave(kMenuQuit);  // Ctrl-C 任何狀態都離開
            if (searching) {  // 搜尋輸入模式：字元優先，命令鍵讓位
                if (e.code == 27) {  // Esc：清掉搜尋（再按一次才離開選單）
                    searching = false;
                    if (!query.empty()) {
                        query.clear();
                        filterDirty = true;
                    }
                    continue;
                }
                if (e.code == 13) {  // Enter 直接遊玩目前選取
                    if (!filtered.empty()) return leave(selected);
                    continue;
                }
                if (e.code == kKeyUp) { stepSel(-1); continue; }
                if (e.code == kKeyDown) { stepSel(1); continue; }
                if (e.code == 127 || e.code == 8) {  // Backspace 刪一個字
                    if (!query.empty()) {
                        strutil::popUtf8(query);
                        filterDirty = true;
                    }
                    continue;
                }
                // 可列印字元與 unicode codepoint（kitty CSI-u）；排除 PUA 功能鍵
                if (e.code >= 32 && !(e.code >= 0xD800 && e.code <= 0xF8FF) &&
                    e.code <= 0x10FFFF) {
                    strutil::appendUtf8(query, static_cast<uint32_t>(e.code));
                    filterDirty = true;
                }
                continue;
            }
            if (previewing) {  // 預覽模式：攔截輸入（只留換圖與 seek）
                if (e.code == kKeyF1 || e.code == 'p' || e.code == 27 || e.code == 'q') {
                    previewing = false;
                    pvTime = -1.0;
                    // 清掉背景圖／圓形音符的放置（圖片資料保留，封面之後正常重載）
                    term.write(kKittyClearPlacements);
                    pvCirclesFor = -1;
                    pvPlacements = {};
                    continue;
                }
                if (e.code == 'j' || e.code == kKeyDown) { stepSel(1); continue; }
                if (e.code == 'k' || e.code == kKeyUp) { stepSel(-1); continue; }
                if (e.code == kKeyLeft || e.code == kKeyRight) {  // ±5s seek
                    const double d = (e.code == kKeyRight) ? 5000.0 : -5000.0;
                    if (preview && preview->valid()) {
                        const double len = GetMusicTimeLength(preview->get()) * 1000.0;
                        pvTime = std::clamp(GetMusicTimePlayed(preview->get()) * 1000.0 + d,
                                            0.0, std::max(0.0, len - 50.0));
                        SeekMusicStream(preview->get(), static_cast<float>(pvTime / 1000.0));
                    } else if (pvEndMs > 0.0) {
                        pvTime = std::clamp(pvTime + d, 0.0, pvEndMs);
                    }
                    continue;
                }
                continue;
            }
            if (e.code == '/') { searching = true; continue; }
            if (e.code == 's' || e.code == 'S') {  // s 換排序鍵；S（Shift+s）反轉方向
                if (e.code == 's') sortKey = nextSortKey(sortKey);
                else sortAsc = !sortAsc;
                *metricStop = true;   // 停掉舊批次；未完成的工作會快速返回
                metricJobs.clear();
                metricScanning = false;
                filterDirty = true;
                continue;
            }
            if (e.code == 27 || e.code == 'q') return leave(kMenuQuit);
            if (e.code == 9) return leave(kMenuSettings);  // Tab
            if (e.code == 'm') return leave(kMenuMods);
            if (e.code >= '0' + kKeyFilterMin && e.code <= '0' + kKeyFilterMax) {
                // 數字鍵 4–7 切換鍵數篩選（至少保留一種）
                keyFilter = toggleKeyFilter(keyFilter, e.code - '0');
                filterDirty = true;
                continue;
            }
            if ((e.code == kKeyF1 || e.code == 'p') && !filtered.empty()) {
                // 譜面預覽（Quaver 式自動播放）；無 F 鍵的鍵盤可用 p
                previewing = true;
                pvTime = -1.0;       // 首幀再依音訊位置初始化
                pvLastAudio = -1.0;  // 避免上一首的位置誤判為繞回
                for (auto& f : pvFlash) f = Clock::time_point{};
                term.write(kKittyDeleteAll);  // 預覽佔全畫面：封面/背景/軌道圓全部重來
                pvPlacements = {};
                coverPath.clear();
                coverRows = 0;
                canvas.setReserved(0, 0, -1, -1);
                pvCirclesFor = -1;
                pvBgFor = -1;
                continue;
            }
            if (filtered.empty()) continue;
            if (e.code == 'j' || e.code == kKeyDown) stepSel(1);
            if (e.code == 'k' || e.code == kKeyUp) stepSel(-1);
            if (e.code == 'r' && scores.best(entries[selected].path.string()).valid)
                return leave(kMenuResult);  // 回放歷史最佳結算
            if (e.code == 13 || e.code == 32) return leave(selected);
        }
        if (filterDirty) refilter();

        // 背景指標計算：排序鍵需要時把缺指標的譜面丟給獨立執行緒補算
        if ((sortNeedsInfo(sortKey) || sortNeedsDiff(sortKey)) && !metricScanning) {
            const bool needDiff = sortNeedsDiff(sortKey);
            metricStop = std::make_shared<std::atomic<bool>>(false);  // 每輪新旗標
            const auto stop = metricStop;
            for (const Entry& en : entries) {
                const bool d = needDiff && !en.metrics.quaverDiff;
                if (!d && en.metrics.info) continue;  // 已齊（diff 工作會連摘要一起算）
                const fs::path p = en.path;
                metricJobs.push_back({p, metricLoader.submit([p, d, stop] {
                    if (*stop) return MapMetrics{};
                    MapMetrics m;
                    loadMetrics(p, m, d);
                    return m;
                })});
            }
            metricTotal = static_cast<int>(metricJobs.size());
            metricScanning = !metricJobs.empty();
        }
        {  // 收成已完成工作，併入 Entry 快取並標記重排
            bool merged = false;
            for (auto it = metricJobs.begin(); it != metricJobs.end();) {
                if (it->fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                    ++it;
                    continue;
                }
                const fs::path path = it->path;
                MapMetrics m = it->fut.get();
                it = metricJobs.erase(it);
                const auto jt = std::find_if(entries.begin(), entries.end(),
                                             [&](const Entry& en) { return en.path == path; });
                if (jt == entries.end()) continue;
                if (!jt->metrics.info && m.info) jt->metrics.info = m.info;
                if (!jt->metrics.quaverDiff && m.quaverDiff) {
                    jt->metrics.quaverDiff = m.quaverDiff;
                    jt->metrics.osuStar = m.osuStar;
                }
                cache.store(path, jt->metrics);  // 算好的指標留給下次啟動
                merged = true;
            }
            if (metricJobs.empty()) metricScanning = false;
            if (merged) filterDirty = true;
        }

        if (selected != lastSel) {  // 換選取：重啟防抖（先不停試聽）
            lastSel = selected;
            selChangedAt = Clock::now();
            cache.setSelected(entries[selected].path.string());  // 只標 dirty，leave() 才寫碟
        }

        // 譜面摘要於背景執行緒解析；停穩 80ms 才啟動，避免連續捲動時每步都生執行緒
        const double sinceChange =
            std::chrono::duration<double>(Clock::now() - selChangedAt).count();
        if (!filtered.empty() && selected != infoFor && selected != infoLoadFor &&
            !infoLoad.valid() && sinceChange > 0.08) {
            infoLoadFor = selected;
            infoLoad = loader.submit([p = entries[selected].path] {
                MenuInfo mi;
                mi.info = loadBeatmapInfo(p);
                const Beatmap bm = loadBeatmap(p);
                mi.notes = bm.notes;  // 留給 F1 預覽用
                mi.quaverDiff = quaverDifficulty(bm.notes, bm.keyCount, 1.0f);
                mi.osuStar = osuEstimateStarRating(mi.quaverDiff);
                return mi;
            });
        }
        if (infoLoad.valid() &&
            infoLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            info = infoLoad.get();
            infoFor = infoLoadFor;
        }
        const bool infoReady = !filtered.empty() && info.has_value() && infoFor == selected;

        // 副歌試聽：停穩後於背景執行緒載入音檔（避免讀檔阻塞主迴圈導致舊試聽破音）
        const bool settled =
            infoReady &&
            std::chrono::duration<double>(Clock::now() - selChangedAt).count() > 0.25;
        if (settled) {
            fs::path desired;
            if (!info->info.audioFilename.empty())
                desired = entries[selected].path.parent_path() / info->info.audioFilename;
            if (desired.empty()) {  // 無音檔 → 停播
                preview.reset();
                previewPath.clear();
            } else if (desired != previewPath && desired != pendingPath && !pendingLoad.valid()) {
                pendingPath = desired;
                pendingLoad = loader.submit(
                    [p = desired.string(), pv = info->info.previewTimeMs,
                     vol = settings.musicVolume] {
                        PreviewLoad pl;
                        pl.music = LoadMusicStream(p.c_str());
                        if (pl.music.stream.buffer) {  // 慢速的 seek 也在背景做，避免卡主迴圈
                            SetMusicVolume(pl.music, vol);
                            PlayMusicStream(pl.music);
                            pl.start = pv >= 0 ? pv / 1000.0 : GetMusicTimeLength(pl.music) * 0.4;
                            SeekMusicStream(pl.music, (float)pl.start);
                        }
                        return pl;
                    });
            }
        }
        // 背景載入完成（已 Play+Seek）→ 瞬間交接（舊的丟背景卸載）
        if (pendingLoad.valid() &&
            pendingLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            PreviewLoad pl = pendingLoad.get();
            fs::path curDesired;
            if (settled && info && !info->info.audioFilename.empty())
                curDesired = entries[selected].path.parent_path() / info->info.audioFilename;
            if (pl.music.stream.buffer && pendingPath == curDesired) {
                Music old = preview ? preview->release() : Music{};
                preview.emplace(pl.music);  // 已在背景播放並定位到副歌點
                previewPath = pendingPath;
                previewStart = pl.start;
                if (old.stream.buffer) loader.post([old] { UnloadMusicStream(old); });
            } else if (pl.music.stream.buffer) {
                loader.post([m = pl.music] { UnloadMusicStream(m); });  // 已過期
            }
            pendingPath.clear();
        }
        if (preview && preview->valid()) {
            UpdateMusicStream(preview->get());
            if (GetMusicTimePlayed(preview->get()) >=
                GetMusicTimeLength(preview->get()) - 0.1f)
                SeekMusicStream(preview->get(), (float)previewStart);
        }

        // 封面（kitty graphics）：停穩後於背景執行緒解碼（避免阻塞主迴圈）；預覽中暫停
        if (settled && !previewing) {
            fs::path desired;
            if (!info->info.backgroundFilename.empty()) {
                const fs::path bg = entries[selected].path.parent_path() / info->info.backgroundFilename;
                std::error_code ec;
                if (fs::exists(bg, ec)) desired = bg;
            }
            if (desired.empty() && !coverPath.empty()) {  // 無封面 → 清除
                term.write(kKittyDeleteAll);
                coverPath.clear();
                coverRows = 0;
                // 只重畫原本被保留（蓋住）的面板區域
                canvas.invalidate(coverCol - 1, coverRow - 1, term.cols() - 1, term.rows() - 1);
                canvas.setReserved(0, 0, -1, -1);
            } else if (!desired.empty() && desired != coverPath && desired != coverPending &&
                       !coverLoad.valid()) {
                coverPending = desired;
                const int boxCols = std::max(4, term.cols() - coverCol - 1);
                const int boxRowsMax = std::max(3, (term.rows() - coverRow) / 2);
                coverLoad = loader.submit([=] {
                    CoverResult r;
                    r.path = desired;
                    r.seq = buildKittyCover(desired, coverCol, coverRow, boxCols, boxRowsMax,
                                            r.cols, r.rows, r.leftCol);
                    return r;
                });
            }
        }
        // 封面解碼完成 → 顯示（預覽中捨棄結果，離開預覽後正常流程會重載）
        if (coverLoad.valid() &&
            coverLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const CoverResult r = coverLoad.get();
            coverPending.clear();
            if (previewing) {
            } else if (!r.seq.empty() && r.rows > 0) {
                term.write(r.seq);
                coverPath = r.path;
                coverRows = r.rows;
                canvas.setReserved(r.leftCol, coverRow - 1, r.leftCol + r.cols - 1,
                                   coverRow - 1 + coverRows - 1);
            } else {  // 解碼失敗：記住此路徑避免重試
                coverPath = r.path;
                coverRows = 0;
            }
        }

        // 預覽模式：全畫面自動播放取代選單（背景載入／試聽更新照常在上方推進）
        if (previewing) {
            double audioPos = -1.0;
            if (preview && preview->valid())
                audioPos = GetMusicTimePlayed(preview->get()) * 1000.0;
            if (infoReady && pvBuiltFor != selected) {  // 換圖（或摘要補齊）時重建密度圖
                pvBuiltFor = selected;
                pvEndMs = 0.0;
                for (const ManiaNote& n : info->notes)
                    pvEndMs = std::max(pvEndMs,
                                       static_cast<double>(std::max(n.startTime, n.endTime)));
                const int bins = std::clamp(term.cols() - 4, 20, 160);
                pvDensity.assign(bins, 0);
                if (pvEndMs > 0.0)
                    for (const ManiaNote& n : info->notes)
                        ++pvDensity[std::clamp(
                            static_cast<int>(n.startTime / pvEndMs * (bins - 1)), 0, bins - 1)];
            }
            // 平滑播放頭：跟隨副歌試聽（含繞回）；無音檔時自走整圖循環
            if (pvTime < 0.0) {
                pvTime = (audioPos >= 0.0) ? audioPos : 0.0;
            } else if (audioPos >= 0.0) {
                if (pvLastAudio >= 0.0 && audioPos < pvLastAudio - 500.0)
                    pvTime = audioPos;  // 試聽繞回副歌起點
                else {
                    pvTime += frameDtMs;  // 等速前進；明顯失準（seek/卡頓）才硬對齊
                    if (std::abs(audioPos - pvTime) > 120.0) pvTime = audioPos;
                }
            } else {
                pvTime += frameDtMs;
                if (pvEndMs > 0.0 && pvTime > pvEndMs + 1500.0) pvTime = 0.0;
            }
            pvLastAudio = audioPos;

            // 譜面背景圖：預覽中於背景執行緒建構傳輸序列（同遊玩的調暗/縮小，image id 200）
            if (infoReady && selected != pvBgFor && selected != pvBgLoadingFor &&
                !pvBgLoad.valid()) {
                fs::path bg;
                if (!info->info.backgroundFilename.empty()) {
                    const fs::path p =
                        entries[selected].path.parent_path() / info->info.backgroundFilename;
                    std::error_code ec;
                    if (fs::exists(p, ec)) bg = p;
                }
                pvBgLoadingFor = selected;
                const int sel = selected;
                pvBgLoad = loader.submit([bg, sel] {
                    BgLoad r;
                    r.entry = sel;
                    if (!bg.empty()) r.seq = transmitBackground(bg, r.w, r.h);
                    return r;
                });
            }
            if (pvBgLoad.valid() &&
                pvBgLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                const BgLoad r = pvBgLoad.get();
                pvBgLoadingFor = -1;
                if (previewing && r.entry == selected) {  // 只傳輸（a=t），放置每幀重建
                    if (!r.seq.empty()) {
                        term.write(r.seq);
                        pvPlacements.invalidate();
                        pvBgW = r.w;
                        pvBgH = r.h;
                    } else {
                        pvBgW = 0;  // 無背景或解碼失敗：記住避免重試
                    }
                    pvBgFor = r.entry;
                }
            }
            // kitty 圓形音符（shape 2）：依目前的鍵數傳輸軌道圓（換圖換鍵數時重傳）
            if (settings.noteShape == 2 && infoReady) {
                const int kc = std::clamp(info->info.keyCount, 4, 7);
                if (pvCirclesFor != kc) {
                    term.write(transmitLaneCircles(kc));
                    pvPlacements.invalidate();
                    pvCirclesFor = kc;
                }
            }
            if (!term.ready()) {  // 終端機還沒消化完上一幀：略過繪製
                pacer.wait();
                continue;
            }
            imgOut.clear();
            canvas.clear();
            // approach 同遊玩：kBaseApproachMs / scrollSpeed，預覽所見節奏＝實機
            drawMapPreview(canvas, entries[selected].label, infoReady ? &*info : nullptr,
                           pvTime, pvPrevTime, pvFlash, pvDensity, pvEndMs, frameStart,
                           kBaseApproachMs / settings.scrollSpeed,
                           (pvBgFor == selected) ? pvBgW : 0, pvBgH, settings.noteShape,
                           settings.noteScale, imgOut);
            pvPrevTime = pvTime;
            canvas.flush(out, pvPlacements.update(imgOut));
            term.write(out);
            pacer.wait();
            continue;
        }

        if (!term.ready()) {  // 終端機還沒消化完上一幀：略過繪製
            pacer.wait();
            continue;
        }
        fps.frame(frameStart);
        canvas.clear();
        canvas.putText(2, 1, "OVERKEY  (TUI)", kGold);
        canvas.putText(2, 2,
                       searching ? "type to filter   enter play   esc clear"
                                 : "up/down move   enter play   r best   f1/p preview   / search   "
                                   "s sort (S order)   4-7 keys   m mods   tab settings   q quit",
                       kGray);
        {  // 鍵數篩選指示（右側）：亮金＝顯示、灰＝隱藏
            int x = term.cols() - 2 - (kKeyFilterMax - kKeyFilterMin + 1) * 3;
            canvas.putText(x - 6, 3, "keys:", kGray);
            for (int k = kKeyFilterMin; k <= kKeyFilterMax; ++k) {
                char kb[4];
                std::snprintf(kb, sizeof(kb), "%dK ", k);
                canvas.putText(x, 3, kb, keyFilterAllows(keyFilter, k) ? kGold : kGray);
                x += 3;
            }
        }
        // 計數器（接在狀態列後）：有列可顯示時才畫；selPos 為選取項在項目列中的次序
        char cbuf[24] = "";
        if (!rows.empty()) {
            int selPos = 0;
            for (int i = 0, pos = 0; i < static_cast<int>(rows.size()); ++i) {
                if (rows[i].entry >= 0) ++pos;
                if (rows[i].entry == selected) {
                    selPos = pos;
                    break;
                }
            }
            std::snprintf(cbuf, sizeof(cbuf), "   %d/%d", selPos,
                          static_cast<int>(filtered.size()));
        }
        if (searching || !query.empty()) {  // 搜尋狀態列
            const std::string line =
                "search: " + query + (searching ? "_" : "") + cbuf;
            canvas.putText(2, 3, line, searching ? kGold : kGray);
        } else {  // 排序／分組狀態列（背景指標計算中附進度）
            char sbuf[64];
            std::snprintf(sbuf, sizeof(sbuf), "sort: %s %s", sortKeyName(sortKey),
                          sortAsc ? "asc" : "desc");
            std::string line = sbuf;
            line += cbuf;
            if (metricScanning && metricTotal > 0) {
                char abuf[32];
                const int done = metricTotal - static_cast<int>(metricJobs.size());
                std::snprintf(abuf, sizeof(abuf), "   analyzing %d/%d", done, metricTotal);
                line += abuf;
            }
            canvas.putText(2, 3, line, kGold);
        }
        if (rateModded(rate)) {  // 有開 mod 時提示
            char rbuf[24];
            std::snprintf(rbuf, sizeof(rbuf), "RATE %.2fx", rate);
            canvas.putText(term.cols() / 2 - 2, 1, rbuf, kGold);
        }
        if (autoPlay) canvas.putText(term.cols() / 2 - 2, 2, "AUTO", kGold);

        if (rows.empty()) {
            canvas.putText(2, 4,
                           query.empty() ? "no mania 4K-7K maps found" : "no match",
                           judgeRgb(Judgment::Miss));
        } else {
            const int top = 4;
            const int visible = term.rows() - top - 2;
            // 以列（項目 + 標頭混排）為單位捲動；找到選取項所在列
            int selRow = 0;
            for (int i = 0; i < static_cast<int>(rows.size()); ++i)
                if (rows[i].entry == selected) {
                    selRow = i;
                    break;
                }
            int scroll = std::max(0, selRow - visible / 2);
            scroll = std::min(scroll, std::max(0, (int)rows.size() - visible));
            const int listW = term.cols() / 2 - 2;  // 清單文字寬（格）；列佔 cx 1..listW+1
            for (int i = 0; i < visible && scroll + i < (int)rows.size(); ++i) {
                const MenuRow& r = rows[scroll + i];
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
                const bool sel = (r.entry == selected);
                if (sel)  // 選取列：整條高亮背景
                    canvas.fillRectBg(1, top + i, listW + 1, top + i, kSelBg);
                const Entry& en = entries[r.entry];
                if (sel) canvas.putText(2, top + i, ">", kGold);
                // 列首等第徽標（osu/Quaver 式）：有最佳紀錄才顯示，無紀錄留空對齊
                const ScoreRecord& best = bests[r.entry];
                if (best.valid)
                    canvas.putText(3, top + i, best.grade, gradeRgb(best.grade.c_str()));
                constexpr int kLabelX = 6;  // cx 3..4 等第（SS 最寬 2 格），cx 5 留白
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
                canvas.putText(kLabelX, top + i,
                               strutil::ellipsizeDisplay(en.label, labelMax),
                               sel ? kWhite : kGray);
                if (en.metrics.quaverDiff) {
                    char dbuf[12];
                    std::snprintf(dbuf, sizeof(dbuf), "%.1f", *en.metrics.quaverDiff);
                    canvas.putText(rightX, top + i, dbuf, diffRgb(*en.metrics.quaverDiff));
                    canvas.putText(rightX + (int)std::strlen(dbuf) + 2, top + i,
                                   right + std::strlen(dbuf) + 2,
                                   sel ? kWhite : kGray);
                } else {
                    canvas.putText(rightX, top + i, right, sel ? kWhite : kGray);
                }
            }
            if (static_cast<int>(rows.size()) > visible) {  // 捲軸（清單右緣）
                const int barX = listW + 2;
                canvas.fillRectBg(barX, top, barX, top + visible - 1, kScrollTrack);
                const int total = static_cast<int>(rows.size());
                const int thumbH =
                    std::max(1, static_cast<int>(std::lround((double)visible * visible / total)));
                const int trackH = visible - thumbH;
                const int thumbTop =
                    top + (total > 1 ? static_cast<int>(std::lround(
                                           (double)trackH * scroll / (total - visible)))
                                     : 0);
                canvas.fillRectBg(barX, thumbTop, barX, thumbTop + thumbH - 1, kScrollThumb);
            }
            if (infoReady) {
                const int px = term.cols() / 2 + 2;
                // 有封面時文字排在封面下方
                int y = coverRows > 0 ? (coverRow - 1 + coverRows + 1) : 4;
                const int pw = term.cols() - px - 1;  // 詳情面板文字寬（以顯示格數截斷）
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.title, pw), kWhite);
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.artist, pw), kGray);
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.version, pw), kGold);
                char difbuf[48];
                std::snprintf(difbuf, sizeof(difbuf), "Q Diff  %.2f", info->quaverDiff);
                canvas.putText(px, y++, difbuf, kSky);
                std::snprintf(difbuf, sizeof(difbuf), "osu!    %.2f*", info->osuStar);
                canvas.putText(px, y++, difbuf, kSky);
                ++y;
                const int sec = info->info.lengthMs / 1000;
                canvas.putText(px, y++, "notes  " + std::to_string(info->info.noteCount), kWhite);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "length %d:%02d", sec / 60, sec % 60);
                canvas.putText(px, y++, buf, kWhite);
                ++y;
                const ScoreRecord rec = scores.best(entries[selected].path.string());
                canvas.putText(px, y++, "BEST", kGray);
                if (rec.valid) {
                    std::snprintf(buf, sizeof(buf), "%s  %.2f%%", rec.grade.c_str(),
                                  rec.accuracy);
                    canvas.putText(px, y++, buf, kGold);
                    std::snprintf(buf, sizeof(buf), "%d  x%d", rec.score, rec.maxCombo);
                    canvas.putText(px, y++, buf, kWhite);
                } else {
                    canvas.putText(px, y++, "not played", kGray);
                }
            }
        }

        {  // FPS（右上角）
            char fbuf[48];
            std::snprintf(fbuf, sizeof(fbuf), "FPS %.0f  1%%%.0f  .1%%%.0f", fps.avg, fps.low1,
                          fps.low01);
            canvas.putText(term.cols() - (int)std::string(fbuf).size() - 1, 0, fbuf, kGray);
        }

        canvas.flush(out);
        term.write(out);
        pacer.wait();
    }
}

// 遊玩 + 結算；ESC/q 中途回選單
void playSong(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
              ScoreBook& scores, float rate, bool autoPlay) {
    Beatmap map = loadBeatmap(entry.path);
    if (map.notes.empty()) return;

    const std::string scoreKey = entry.path.string();
    const ScoreRecord prevBest = scores.best(scoreKey);
    bool recorded = false;  // 是否已提交本局成績

    PlaySession session(map.notes);
    // HUD 即時 pp / Quaver rating 計數器與結算共用的難度（rate 恆 1.0，與結算一致）；
    // QSS 較重，每局只算一次
    const double quaverDiff = quaverDifficulty(map.notes, map.keyCount, 1.0f);
    const int keyCount = std::clamp(map.keyCount, 4, 7);
    const int* laneKeys = settings.laneKeys(keyCount).data();
    const double offset = settings.audioOffsetMs;
    // 「提交→發聲」管線延遲（歌曲域 ms）：音樂提前此量開始／尋址、判定錨點扣除此量，
    // 讓「聽到的節拍」對齊判定線（內建 universal offset；殘差由結算 mean 校準）
    double audioLatencyMs = 0.0;
    double approach = kBaseApproachMs / settings.scrollSpeed;

    const fs::path audioPath = entry.path.parent_path() / map.audioFilename;
    MusicRes music{audioPath.string().c_str()};
    const bool haveMusic = music.valid();
    if (haveMusic) {
        SetMusicVolume(music.get(), settings.musicVolume);
        SetMusicPitch(music.get(), rate);  // rate mod：改播放速度（音高一起變）
    }

    // 譜包自帶打擊取樣優先，否則用傳入的合成音
    std::optional<SoundRes> packHit;
    const fs::path hitPath = findHitSound(entry.path.parent_path());
    if (!hitPath.empty()) {
        packHit.emplace(hitPath.string().c_str());
        if (!packHit->valid()) packHit.reset();
    }
    Sound& hitSound = packHit ? packHit->get() : hit;
    SetSoundVolume(hitSound, settings.effectVolume);

    SongClock clock{kLeadInMs};
    clock.setRate(rate);
    bool musicStarted = false;
    double songTimeMs = -kLeadInMs;

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    bool playing = true;
    bool paused = false;
    int pauseSel = 0;  // 0 Resume / 1 Retry / 2 Quit

    std::array<Clock::time_point, 7> flashAt{};  // 各軌道最近命中時間
    std::array<Judgment, 7> flashJ{};
    constexpr double kFlashDur = 0.18;
    std::deque<ErrMark> errMarks;  // 右側垂直命中誤差條的最近命中刻度

    FpsMeter fps;

    // HUD 即時 pp / Quaver rating 計數器：QSS 成本毫秒級，丟背景執行緒算（主迴圈只收結果），
    // 否則每 250ms 必掉一個大幀。快照 = 判定計數 + 時間點；音符表直接讀 map.notes
    // （playSong 全程存活；Loader 宣告在共用狀態之後，解構時先 join 才銷毀它們）。
    constexpr auto kLiveInterval = std::chrono::milliseconds(250);
    std::atomic<bool> liveBusy{false};  // 有工作在算就不再投，避免堆積
    std::mutex liveMtx;                 // 保護 liveEst：背景寫入、渲染讀取
    RatingEstimate liveEst;
    RatingEstimate liveShown;           // 主執行緒的副本，供繪製
    Loader liveLoader{true};
    auto liveCalcAt = Clock::time_point{};  // epoch → 第一幀立即重算

    // 圓形音符 kitty 版（shape==2）：每軌一張圓，開場先傳輸；離開時清除
    if (settings.noteShape == 2) term.write(transmitLaneCircles(keyCount));
    // 譜面背景圖（kitty graphics）：開場傳輸一次，每幀放置到軌道兩側
    std::string bgXmit;
    int bgImgW = 0, bgImgH = 0;
    {
        const BeatmapInfo info = loadBeatmapInfo(entry.path);
        if (!info.backgroundFilename.empty())
            bgXmit = transmitBackground(entry.path.parent_path() / info.backgroundFilename,
                                        bgImgW, bgImgH);
    }
    const bool haveBgImg = !bgXmit.empty();
    if (haveBgImg) term.write(bgXmit);
    const bool kittyGfx = (settings.noteShape == 2) || haveBgImg;
    auto cleanupImgs = [&] {
        if (kittyGfx) term.write(kKittyDeleteAll);
    };

    auto restartAttempt = [&] {
        if (musicStarted) {
            ResumeMusicStream(music.get());  // 若暫停中，先恢復才能正確倒回 0
            StopMusicStream(music.get());
        }
        session = PlaySession(map.notes);
        errMarks.clear();                  // 清空命中誤差條刻度
        {
            std::lock_guard lk(liveMtx);   // 清掉上一局的即時估值
            liveEst = RatingEstimate{};
            liveShown = RatingEstimate{};
        }
        liveCalcAt = Clock::time_point{};  // 讓 HUD 即時計數器下一幀立即重算
        clock = SongClock{kLeadInMs};
        clock.setRate(rate);
        musicStarted = false;
        songTimeMs = -kLeadInMs;
        playing = true;
        paused = false;
    };

    PlacementDiff placements;
    std::string bgPlace;  // 背景放置序列（只隨終端尺寸變）
    std::string imgOut;   // 本幀要顯示的全部 kitty 放置
    bool sizeChanged = true;

    const RealtimeScope realtime{kFramePeriod};
    FramePacer pacer{kFramePeriod};
    auto prev = Clock::now();  // 載入都完成後才起算，載入時間不得灌進歌曲時鐘
    while (true) {
        const auto frameStart = Clock::now();
        const double dt =
            std::chrono::duration<double, std::milli>(frameStart - prev).count();
        prev = frameStart;

        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows()) {
            canvas.resize(term.cols(), term.rows());
            placements.invalidate();
            sizeChanged = true;
        }

        // 版面（每幀依終端尺寸計算）。水平單位＝格，垂直單位＝像素(rows*8)
        const int laneCells = std::clamp((term.cols() - 4) / keyCount, 2, 12);
        const int playCells = laneCells * keyCount;
        const int originCol = (term.cols() - playCells) / 2;
        const int judgeRow = term.rows() - 3;
        const int judgePxY = judgeRow * 8;
        const double pxPerMs = judgePxY / approach;

        // 背景圖放置：單張圖等比鋪滿全螢幕，再用 source crop 只顯示軌道左右兩側，
        // 視覺上是一張被軌道遮住的連續圖片（z<0 壓在文字之下；尺寸變動時重建）
        if (sizeChanged) bgPlace.clear();
        if (sizeChanged && haveBgImg && bgImgW > 0 && bgImgH > 0) {
            // 格寬:高約 1:2 → 等比 fit 出全螢幕顯示框（同 buildKittyCover 的估算）
            const double aspect = static_cast<double>(bgImgW) / bgImgH;
            int boxW = term.cols(), boxH = (int)std::lround(boxW * 0.5 / aspect);
            if (boxH > term.rows()) {
                boxH = term.rows();
                boxW = (int)std::lround(boxH * 2.0 * aspect);
            }
            boxW = std::max(1, boxW);
            boxH = std::max(1, boxH);
            const int boxCol = (term.cols() - boxW) / 2;
            const int boxRow = (term.rows() - boxH) / 2;
            auto placeCrop = [&](int cBegin, int cEnd, int pid) {
                const int b = std::max(cBegin, boxCol);
                const int e = std::min(cEnd, boxCol + boxW);
                if (e - b <= 0) return;
                const int x = (int)std::lround((double)(b - boxCol) / boxW * bgImgW);
                const int w = std::max(1, (int)std::lround((double)(e - b) / boxW * bgImgW));
                char buf[128];
                std::snprintf(buf, sizeof(buf),
                              "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,x=%d,w=%d,c=%d,r=%d,z=-2,C=1,q=2"
                              "\x1b\\",
                              boxRow + 1, b + 1, kBgImageId, pid, x, w, e - b, boxH);
                bgPlace += buf;
            };
            placeCrop(0, originCol, 1);
            placeCrop(originCol + playCells, term.cols(), 2);
        }
        sizeChanged = false;

        // ---- 輸入 ----
        for (const KeyEvent& e : term.poll()) {
            const bool press = (e.type == KeyEvent::Press);
            if (press && e.code == 3) {  // Ctrl-C 強制回選單
                if (musicStarted) StopMusicStream(music.get());
                cleanupImgs();
                return;
            }
            if (press && (e.code == '`' || e.code == '~')) {  // 快速重試（任何狀態）
                restartAttempt();
                continue;
            }
            if (press && (e.code == '3' || e.code == '4' || e.code == kKeyF3 ||
                          e.code == kKeyF4)) {  // 速度 3 慢 / 4 快
                const bool faster = (e.code == '4' || e.code == kKeyF4);
                settings.scrollSpeed =
                    std::clamp(settings.scrollSpeed + (faster ? 0.1f : -0.1f), 0.5f, 4.0f);
                approach = kBaseApproachMs / settings.scrollSpeed;
                continue;
            }

            if (paused) {
                if (!press) continue;
                if (e.code == kKeyUp || e.code == 'k') pauseSel = (pauseSel + 2) % 3;
                if (e.code == kKeyDown || e.code == 'j') pauseSel = (pauseSel + 1) % 3;
                if (e.code == 27) {  // Esc 續玩
                    paused = false;
                    if (musicStarted) ResumeMusicStream(music.get());
                } else if (e.code == 13 || e.code == 32) {
                    if (pauseSel == 0) {  // Resume
                        paused = false;
                        if (musicStarted) ResumeMusicStream(music.get());
                    } else if (pauseSel == 1) {  // Retry
                        restartAttempt();
                    } else {  // Quit
                        if (musicStarted) StopMusicStream(music.get());
                        cleanupImgs();
                        return;
                    }
                }
            } else if (playing) {
                if (press && e.code == 27) {  // 開啟暫停選單
                    paused = true;
                    pauseSel = 0;
                    if (musicStarted) PauseMusicStream(music.get());
                    continue;
                }
                // 空白鍵跳過前奏
                const int fn = session.firstNoteMs();
                if (press && e.code == 32 && fn > kMinIntroMs &&
                    songTimeMs < fn - kSkipLeadMs) {
                const double target = fn - kSkipLeadMs;
                clock.seek(target);
                if (haveMusic) {
                    if (!musicStarted) {
                        PlayMusicStream(music.get());
                        musicStarted = true;
                    }
                    // 提前管線延遲的量，讓落地點的節拍準時發聲
                    SeekMusicStream(music.get(), (float)((target + audioLatencyMs) / 1000.0));
                }
                    songTimeMs = target + offset;
                    continue;
                }
                if (autoPlay) continue;  // auto-play：不讀軌道輸入
                const int lane = laneOf(e.code, laneKeys, keyCount);
                if (lane < 0) continue;
                if (press) session.press(lane, songTimeMs);
                else if (e.type == KeyEvent::Release) session.release(lane, songTimeMs);
            } else if (press && (e.code == 13 || e.code == 32 || e.code == 27)) {
                cleanupImgs();
                return;  // 結算畫面 → 回選單
            }
        }

        // ---- 更新 ----
        if (playing && !paused) {
            if (musicStarted) UpdateMusicStream(music.get());
            audioLatencyMs = GetAudioOutputLatencyMs() * rate;  // 每幀重估（server 動態調整）
            // 錨點用「聽到的位置」：cursor（混音點）扣除管線延遲
            const double audioPos =
                musicStarted ? GetMusicTimePlayed(music.get()) * 1000.0 - audioLatencyMs
                             : -1.0;
            clock.tick(dt, audioPos);
            // 提前一個管線延遲起跑音樂：clock 過 0 時歌聲正好從喇叭出來
            if (!musicStarted && haveMusic && clock.timeMs() >= -audioLatencyMs) {
                PlayMusicStream(music.get());
                musicStarted = true;
            }
            songTimeMs = clock.timeMs() + offset;
            if (autoPlay) {  // 自動按下到期音符
                const auto& notes = session.notes();
                for (std::size_t i = session.firstActive(); i < notes.size(); ++i) {
                    const ManiaNote& n = notes[i];
                    if (n.startTime > songTimeMs) break;
                    if (session.stateOf(i) == NoteState::Idle) session.press(n.column, n.startTime);
                }
            }
            session.advance(songTimeMs);
            if (autoPlay) {  // 自動放開到期長押
                const auto& notes = session.notes();
                for (std::size_t i = session.firstActive(); i < notes.size(); ++i) {
                    const ManiaNote& n = notes[i];
                    if (n.startTime > songTimeMs) break;
                    if (session.stateOf(i) != NoteState::Holding) continue;
                    if (songTimeMs >= n.endTime) session.release(n.column, n.endTime);
                }
            }
            bool anyHit = false;
            for (const auto& ev : session.drainEvents()) {
                flashAt[ev.lane] = frameStart;  // 命中閃光
                flashJ[ev.lane] = ev.judgment;
                errMarks.push_back({ev.errMs, ev.judgment, frameStart});
                if (errMarks.size() > kMaxErrMarks) errMarks.pop_front();
                anyHit = true;
            }
            if (anyHit) PlaySound(hitSound);
            // HUD 即時 pp / Quaver rating：節流投遞背景工作，其餘幀沿用上次結果
            if (frameStart - liveCalcAt >= kLiveInterval) {
                liveCalcAt = frameStart;
                if (!liveBusy.exchange(true)) {  // 還在算就跳過這輪
                    const std::array<int, 5> counts{
                        session.count(Judgment::Perfect), session.count(Judgment::Great),
                        session.count(Judgment::Good), session.count(Judgment::Bad),
                        session.count(Judgment::Miss)};
                    liveLoader.post([&, counts, now = songTimeMs] {
                        std::vector<ManiaNote> prefix;
                        prefix.reserve(map.notes.size());
                        for (const ManiaNote& n : map.notes)
                            if (n.startTime <= now) prefix.push_back(n);
                        const RatingEstimate r = estimateRatingsFromCounts(
                            quaverDifficulty(prefix, keyCount, 1.0f), counts);
                        {
                            std::lock_guard lk(liveMtx);
                            liveEst = r;
                        }
                        liveBusy = false;
                    });
                }
            }
            if (session.finished(songTimeMs)) {
                playing = false;
                if (!recorded && !rateModded(rate) && !autoPlay) {  // auto/rate mod 局不計入 best
                    ScoreRecord rec{session.score(), session.accuracy(), session.grade(),
                                    session.maxCombo(), true};
                    rec.counts = {session.count(Judgment::Perfect),
                                  session.count(Judgment::Great),
                                  session.count(Judgment::Good),
                                  session.count(Judgment::Bad),
                                  session.count(Judgment::Miss)};
                    rec.meanErrMs = session.meanErrorMs();
                    rec.errSamples = session.errSamples();
                    rec.audioOffsetMs = settings.audioOffsetMs;
                    rec.hist = session.histogram();
                    scores.submit(scoreKey, rec);
                    recorded = true;
                }
            }
        }

        // ---- 渲染 ----
        // 終端機還沒消化完上一幀就略過繪製（輸入、判定、音訊已照常更新），
        // 下次直接畫最新狀態，延遲不會累積
        if (!term.ready()) {
            pacer.wait();
            continue;
        }
        fps.frame(frameStart);
        canvas.clear();
        imgOut = bgPlace;
        if (playing) {
            // 命中閃光：判定線上方依判定著色、淡出的亮塊（每軌獨立）
            for (int c = 0; c < keyCount; ++c) {
                const double dt2 =
                    std::chrono::duration<double>(frameStart - flashAt[c]).count();
                if (dt2 < 0.0 || dt2 >= kFlashDur) continue;
                const float a = static_cast<float>(1.0 - dt2 / kFlashDur);
                const Rgb col = fadeToBg(judgeRgb(flashJ[c]), a);
                const int cx0 = originCol + c * laneCells;
                canvas.fillRect(cx0, judgePxY - 10, cx0 + laneCells - 1, judgePxY - 2, col);
            }
            // 判定線（3 像素粗）
            canvas.fillRect(originCol, judgePxY - 1, originCol + playCells - 1, judgePxY + 1,
                            kWhite);
            // Combo 大字：軌道中央、音符下層（暗灰避免干擾讀譜）
            if (session.combo() > 0)
                drawBigDigits(canvas, session.combo(), originCol + playCells / 2,
                              judgePxY / 2, kComboDim);
            // 音符
            const auto& notes = session.notes();
            const double lastVisibleMs = songTimeMs + (judgePxY + 64) / pxPerMs;
            for (std::size_t i = session.firstActive(); i < notes.size(); ++i) {
                const ManiaNote& n = notes[i];
                if (n.startTime > lastVisibleMs) break;  // 依時間排序，之後都還在畫面上方
                if (session.stateOf(i) == NoteState::Done) continue;
                const bool holding = session.stateOf(i) == NoteState::Holding;
                const int cx0 = originCol + n.column * laneCells;
                const int cx1 = cx0 + laneCells - 1;
                const int headY =
                    holding ? judgePxY
                            : judgePxY - (int)std::lround((n.startTime - songTimeMs) * pxPerMs);
                const Rgb nc = laneColor(n.column, keyCount);
                const int shape = settings.noteShape;

                // Round 1（八分塊）：逐欄依圓方程式算高度，部分格由八分塊平滑；不畫伸進長條那半
                auto circleCap = [&](int centerPx, int half) {
                    const double R = laneCells / 2.0;
                    for (int dx = 0; dx < laneCells; ++dx) {
                        const double ex = (dx + 0.5) - R;
                        if (std::abs(ex) > R) continue;
                        const int halfPx = (int)std::lround(std::sqrt(R * R - ex * ex) * 4.0);
                        int top = centerPx - halfPx, bot = centerPx + halfPx;
                        if (half == 1) top = centerPx;  // 下半
                        if (half == 2) bot = centerPx;  // 上半
                        canvas.fillRect(cx0 + dx, top, cx0 + dx, bot, nc);
                    }
                };
                // Round 2（kitty 圖片，實驗性）：placement id 每顆唯一
                auto place = [&](int centerPx, int placementId) {
                    const int r = std::max(1, laneCells / 2);
                    const int rowTop = centerPx / 8 - r / 2;
                    if (rowTop + r <= 0 || rowTop >= term.rows()) return;
                    char b[112];
                    std::snprintf(b, sizeof(b),
                                  "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,c=%d,r=%d,C=1,q=2\x1b\\",
                                  rowTop + 1, originCol + n.column * laneCells + 1, n.column + 1,
                                  placementId, laneCells, r);
                    imgOut += b;
                };
                const int pid = static_cast<int>(i) + 1;

                if (n.endTime > 0) {  // 長押身體（長條）+ 尾端圓
                    const int tailY =
                        judgePxY - (int)std::lround((n.endTime - songTimeMs) * pxPerMs);
                    canvas.fillRect(cx0, std::min(headY, tailY), cx1, std::max(headY, tailY),
                                    nc);
                    if (shape == 1 && tailY > -64 && tailY < term.rows() * 8 + 64)
                        circleCap(tailY, 2);
                    else if (shape == 2)
                        place(tailY, pid + 1000000);
                }
                if (headY >= 0 && headY <= judgePxY + 4) {
                    if (shape == 1) {
                        circleCap(headY, n.endTime > 0 ? 1 : 0);
                    } else if (shape == 2) {
                        place(headY, pid);
                    } else {
                        // TUI 基準較 GUI 薄，故基準厚度取較大值（每格 8 像素）
                        const int th =
                            std::clamp((int)std::lround(10 * settings.noteScale), 3, 64);
                        canvas.fillRect(cx0, headY - (th - 2), cx1, headY + 1, nc);
                    }
                }
            }

            // 倒數
            if (songTimeMs < 0.0) {
                const int sec = (int)std::ceil(-songTimeMs / 1000.0);
                canvas.putText(originCol + playCells / 2 - 1, term.rows() / 2,
                               std::to_string(sec), kWhite);
            }
            // 跳過前奏提示
            const int fn = session.firstNoteMs();
            if (fn > kMinIntroMs && songTimeMs < fn - kSkipLeadMs) {
                const char* h = "SPACE: skip intro";
                canvas.putText(originCol + playCells / 2 - 8, judgeRow - 3, h, kGray);
            }

            // HUD
            char buf[64];
            std::snprintf(buf, sizeof(buf), "SCORE %08d", session.score());
            canvas.putText(1, 0, buf, kWhite);
            std::snprintf(buf, sizeof(buf), "COMBO %d", session.combo());
            canvas.putText(1, 1, buf, session.combo() > 0 ? kGold : kGray);
            std::snprintf(buf, sizeof(buf), "ACC %.2f%%", session.accuracy());
            canvas.putText(1, 2, buf, kWhite);
            // 即時 Quaver rating / pp（背景執行緒節流重算，結果快取於 update 區塊）
            // try_lock：背景執行緒優先級低，不能讓主迴圈等它放鎖
            if (std::unique_lock lk(liveMtx, std::try_to_lock); lk) liveShown = liveEst;
            std::snprintf(buf, sizeof(buf), "QR %.2f", liveShown.quaverRating);
            canvas.putText(1, 3, buf, kPurple);
            std::snprintf(buf, sizeof(buf), "PP %.2f", liveShown.osuPP);
            canvas.putText(1, 4, buf, kGold);
            std::snprintf(buf, sizeof(buf), "SPEED %.1fx %.0fms", settings.scrollSpeed,
                          (term.rows() * 8) / pxPerMs);
            canvas.putText(1, 5, buf, kGray);
            if (rateModded(rate)) {
                std::snprintf(buf, sizeof(buf), "RATE %.2fx", rate);
                canvas.putText(1, 7, buf, kGold);
            }
            if (autoPlay) canvas.putText(1, 8, "AUTO", kGold);
            std::snprintf(buf, sizeof(buf), "FPS %.0f  1%%%.0f  .1%%%.0f", fps.avg, fps.low1,
                          fps.low01);
            canvas.putText(1, 6, buf, kGray);
            if (session.lastJudgment() != Judgment::None) {
                const char* jt = judgeName(session.lastJudgment());
                canvas.putText(originCol + playCells / 2 - (int)std::string(jt).size() / 2,
                               judgeRow - 2, jt, judgeRgb(session.lastJudgment()));
            }
            // 鍵位提示
            for (int c = 0; c < keyCount; ++c) {
                std::string k = (laneKeys[c] == 32)
                                    ? "SP"
                                    : std::string(1, (char)normKey(laneKeys[c]));
                canvas.putText(originCol + c * laneCells + laneCells / 2, judgeRow + 1, k,
                               kGray);
            }
            // 右側垂直命中誤差條
            drawErrorMeter(canvas, errMarks, frameStart, originCol, playCells);
            // 暫停選單（疊在凍結畫面上）
            if (paused) {
                const int cx = term.cols() / 2;
                const int my = term.rows() / 2 - 2;
                canvas.putText(cx - 3, my - 2, "PAUSED", kWhite);
                const char* items[] = {"Resume", "Retry", "Quit"};
                for (int i = 0; i < 3; ++i) {
                    const bool sel = (i == pauseSel);
                    const std::string line =
                        (sel ? "> " : "  ") + std::string(items[i]);
                    canvas.putText(cx - 4, my + i, line, sel ? kGold : kGray);
                }
            }
        } else {
            // 結算（與選單歷史回放共用 drawResultScreen）
            ResultScreenData rd;
            rd.title = map.title.empty() ? entry.label : map.title;
            rd.grade = session.grade();
            rd.accuracy = session.accuracy();
            rd.score = session.score();
            rd.maxCombo = session.maxCombo();
            // Quaver 難度在開局時已算好（與 HUD 即時計數器同源）；此處只重估最終成績
            rd.rating = estimateRatings(quaverDiff, session);
            rd.counts = {session.count(Judgment::Perfect), session.count(Judgment::Great),
                         session.count(Judgment::Good), session.count(Judgment::Bad),
                         session.count(Judgment::Miss)};
            rd.hist = session.histogram();
            rd.errSamples = session.errSamples();
            rd.meanErrMs = session.meanErrorMs();
            rd.suggestedOffsetMs = settings.audioOffsetMs - (int)std::lround(rd.meanErrMs);
            char fbuf[48];
            if (rateModded(rate)) {
                std::snprintf(fbuf, sizeof(fbuf), "RATE %.2fx  -  not recorded", rate);
                rd.footer = fbuf;
                rd.footerColor = kGold;
            } else if (prevBest.valid && session.score() > prevBest.score) {
                rd.footer = "NEW RECORD!";  // 破紀錄：金字 + 暗金底條
                rd.footerColor = kGold;
                rd.footerHighlight = true;
            } else if (prevBest.valid) {
                std::snprintf(fbuf, sizeof(fbuf), "BEST  %d  %.2f%%  %s", prevBest.score,
                              prevBest.accuracy, prevBest.grade.c_str());
                rd.footer = fbuf;
                rd.footerColor = kGray;
            }
            drawResultScreen(canvas, term.cols(), term.rows(), rd);
        }

        canvas.flush(out, placements.update(imgOut));
        term.write(out);
        pacer.wait();
    }
}

// 選單歷史回放：以存檔的最佳成績重建結算畫面；難度由譜面即時重算（與遊玩後結算同源），
// QR/pp 從存檔的判定計數推估。enter/esc/q 返回選單。
void viewBestResult(Terminal& term, const Entry& entry, const ScoreRecord& rec) {
    const Beatmap map = loadBeatmap(entry.path);
    const double quaverDiff =
        map.notes.empty() ? 0.0 : quaverDifficulty(map.notes, map.keyCount, 1.0f);

    ResultScreenData rd;
    rd.title = map.title.empty() ? entry.label : map.title;
    rd.grade = rec.grade;
    rd.accuracy = rec.accuracy;
    rd.score = rec.score;
    rd.maxCombo = rec.maxCombo;
    rd.rating = estimateRatingsFromCounts(quaverDiff, rec.counts);
    rd.counts = rec.counts;
    rd.hist = rec.hist;
    rd.errSamples = rec.errSamples;
    rd.meanErrMs = rec.meanErrMs;
    rd.suggestedOffsetMs = rec.audioOffsetMs - (int)std::lround(rec.meanErrMs);
    int total = 0;
    for (int c : rec.counts) total += c;
    if (total == 0) {  // v1 舊存檔無判定明細：提示重打以取得完整統計
        rd.footer = "old record - replay for full stats";
        rd.footerColor = kGray;
    }

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        for (const KeyEvent& e : term.poll())
            if (e.type == KeyEvent::Press &&
                (e.code == 13 || e.code == 32 || e.code == 27 || e.code == 'q' || e.code == 3))
                return;
        canvas.clear();
        drawResultScreen(canvas, term.cols(), term.rows(), rd);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}

std::string keyLabel(int code) {
    if (code == 32) return "SPACE";
    if (code >= 33 && code <= 126) return std::string(1, (char)code);
    return "#" + std::to_string(code);
}

// 字母鍵改存大寫，與 GUI（raylib keycode）一致
int toStoredKey(int kittyCode) {
    return (kittyCode >= 'a' && kittyCode <= 'z') ? kittyCode - 32 : kittyCode;
}

// 設定畫面：方向鍵/jk 選欄位、左右/hl 調整、enter 重綁鍵、esc 存檔返回
void runSettings(Terminal& term, Settings& settings) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    // 前 6 項為數值欄位，之後每種鍵數一段（7K、6K、5K、4K）
    constexpr int kNumNumeric = 6;
    constexpr int kKeyCounts[] = {7, 6, 5, 4};
    constexpr int kNumKeyCols = 4;
    constexpr int kFieldBase[kNumKeyCols] = {kNumNumeric, 6 + 7, 6 + 7 + 6, 6 + 7 + 6 + 5};
    constexpr int kFields = kNumNumeric + 7 + 6 + 5 + 4;  // 28
    int selected = 0;
    int rebinding = -1;
    // 欄位索引 → 對應 keybind 槽（nullptr 表非鍵位欄位）
    auto keySlot = [&](int field) -> int* {
        for (int c = 0; c < kNumKeyCols; ++c) {
            if (field >= kFieldBase[c] && field < kFieldBase[c] + kKeyCounts[c]) {
                const int lane = field - kFieldBase[c];
                switch (kKeyCounts[c]) {
                    case 7: return &settings.keys[lane];
                    case 6: return &settings.keys6[lane];
                    case 5: return &settings.keys5[lane];
                    default: return &settings.keys4[lane];
                }
            }
        }
        return nullptr;
    };
    auto next = Clock::now();

    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (rebinding >= 0) {
                if (e.code == 27) {
                    rebinding = -1;  // 取消
                } else if (e.code >= 32 && e.code <= 126) {  // 僅接受可列印鍵
                    if (int* slot = keySlot(rebinding)) *slot = toStoredKey(e.code);
                    rebinding = -1;
                }
                continue;
            }
            if (e.code == 27 || e.code == 'q' || e.code == 9) return;  // 存檔由呼叫端負責
            if (e.code == 'j' || e.code == kKeyDown) selected = (selected + 1) % kFields;
            if (e.code == 'k' || e.code == kKeyUp)
                selected = (selected + kFields - 1) % kFields;
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            if (selected == 0 && dir)
                settings.audioOffsetMs = std::clamp(settings.audioOffsetMs + dir * 5, -300, 300);
            else if (selected == 1 && dir)
                settings.scrollSpeed = std::clamp(settings.scrollSpeed + dir * 0.1f, 0.5f, 4.0f);
            else if (selected == 2 && dir)
                settings.musicVolume = std::clamp(settings.musicVolume + dir * 0.05f, 0.0f, 1.0f);
            else if (selected == 3 && dir)
                settings.effectVolume = std::clamp(settings.effectVolume + dir * 0.05f, 0.0f, 1.0f);
            else if (selected == 4 && dir)
                settings.noteScale = std::clamp(settings.noteScale + dir * 0.1f, 0.5f, 3.0f);
            else if (selected == 5 && dir)
                settings.noteShape = (settings.noteShape + (dir > 0 ? 1 : 2)) % 3;
            else if (selected >= kNumNumeric && (e.code == 13 || e.code == 32))
                rebinding = selected;
        }

        canvas.clear();
        canvas.putText(2, 1, "SETTINGS", kGold);
        char buf[64];
        auto row = [&](int idx, const char* label, const std::string& val, int y) {
            const bool sel = (idx == selected);
            const Rgb lc = sel ? kWhite : kGray;
            canvas.putText(4, y, (sel ? "> " : "  ") + std::string(label), lc);
            canvas.putText(28, y, val, sel ? kGold : kWhite);
        };
        int y = 3;
        std::snprintf(buf, sizeof(buf), "%+d ms", settings.audioOffsetMs);
        row(0, "Audio offset", buf, y++);
        std::snprintf(buf, sizeof(buf), "%.1fx", settings.scrollSpeed);
        row(1, "Scroll speed", buf, y++);
        std::snprintf(buf, sizeof(buf), "%d%%", (int)(settings.musicVolume * 100));
        row(2, "Music volume", buf, y++);
        std::snprintf(buf, sizeof(buf), "%d%%", (int)(settings.effectVolume * 100));
        row(3, "Effect volume", buf, y++);
        std::snprintf(buf, sizeof(buf), "%.1fx", settings.noteScale);
        row(4, "Note height", buf, y++);
        const char* shapeName[] = {"Bar", "Round", "Round (kitty*)"};
        row(5, "Note shape", shapeName[std::clamp(settings.noteShape, 0, 2)], y++);
        ++y;
        // 鍵位區：4 個直欄（7K／6K／5K／4K），欄內由上往下為 Lane 1..N
        auto colRow = [&](int idx, const char* label, const std::string& val, int x, int ry) {
            const bool sel = (idx == selected);
            canvas.putText(x, ry, (sel ? "> " : "  ") + std::string(label),
                           sel ? kWhite : kGray);
            canvas.putText(x + 10, ry, val, rebinding == idx ? kGold : (sel ? kGold : kWhite));
        };
        for (int c = 0; c < kNumKeyCols; ++c) {
            const int kc = kKeyCounts[c];
            const int x = 4 + c * 18;
            std::snprintf(buf, sizeof(buf), "%dK KEYBINDS", kc);
            canvas.putText(x, y, buf, kGray);
            const int* laneKeys = settings.laneKeys(kc).data();
            for (int i = 0; i < kc; ++i) {
                const int field = kFieldBase[c] + i;
                std::snprintf(buf, sizeof(buf), "%d", i + 1);
                const std::string val =
                    (rebinding == field) ? "press..." : keyLabel(laneKeys[i]);
                colRow(field, buf, val, x, y + 1 + i);
            }
        }
        canvas.putText(4, term.rows() - 2,
                       "up/down field   left/right adjust   enter rebind   esc save", kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}

// Mod 選單：rate（0.5x~2.0x，0.05 一階）+ auto-play 切換。皆為暫時性（不存檔）。
void runModMenu(Terminal& term, float& rate, bool& autoPlay) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    auto next = Clock::now();

    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 9 || e.code == 'm') return;
            if (e.code == 'a') autoPlay = !autoPlay;
            const int dir = (e.code == kKeyRight || e.code == 'l') ? 1
                            : (e.code == kKeyLeft || e.code == 'h') ? -1
                                                                    : 0;
            if (dir) {
                rate = std::clamp(rate + dir * kRateStep, kRateMin, kRateMax);
                rate = std::round(rate / kRateStep) * kRateStep;  // 貼齊階距、去除累積誤差
            }
            if (e.code == 'r') rate = 1.0f;  // 重設
        }

        canvas.clear();
        canvas.putText(2, 1, "MODS", kGold);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2fx", rate);
        const bool rateOn = rateModded(rate);
        canvas.putText(4, 3, "> Rate", rateOn ? kGold : kWhite);
        canvas.putText(20, 3, buf, rateOn ? kGold : kWhite);
        canvas.putText(4, 5, "> Auto-play", autoPlay ? kGold : kWhite);
        canvas.putText(20, 5, autoPlay ? "ON" : "OFF", autoPlay ? kGold : kWhite);
        canvas.putText(4, 7, "left/right rate   a auto   r reset   esc back", kGray);
        canvas.putText(4, 8, "0.5x-2.0x: changes song speed & pitch (difficulty scales)", kGray);

        canvas.flush(out);
        term.write(out);
        next += std::chrono::milliseconds(16);
        std::this_thread::sleep_until(next);
        if (next < Clock::now()) next = Clock::now();
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    if (!Terminal::isTTY()) {
        std::fprintf(stderr, "overkey-tui 需要在真正的終端機中執行。\n");
        return 1;
    }

    const fs::path mapsDir = (argc > 1) ? argv[1] : "maps";
    Settings settings = loadSettings(kConfigFile);
    ScoreBook scores{kScoresFile};
    MenuCache cache{kCacheFile};  // 排序狀態 + 已算好的摘要/難度（mtime/size 驗證）
    std::vector<Entry> entries = scanMaps(mapsDir, cache);
    MapImporter importer{mapsDir};  // 背景解壓 .osz/.qp，選單執行期間增量餵進 entries
    importer.start();

    SetTraceLogLevel(LOG_NONE);  // 避免 raylib 訊息汙染終端機畫面
    InitAudioDevice();
    Sound hit = makeHitSound();
    SetSoundVolume(hit, settings.effectVolume);

    {
        Terminal term;  // RAII：raw mode / alt screen / kitty
        int selected = 0;  // 還原上次退出時選中的歌（path 找不到＝已被刪 → 第一首）
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (entries[i].path.string() == cache.selectedPath()) {
                selected = i;
                break;
            }
        }
        float rate = 1.0f;  // rate mod（暫時性，不存檔，每次啟動為 1.0x）
        bool autoPlay = false;
        // 排序／分組狀態：跨場次保留，並經由 overkey-cache.txt 跨啟動保留
        SortKey sortKey = static_cast<SortKey>(cache.sortKey());
        bool sortAsc = cache.sortAsc();
        int keyFilter = kKeyFilterAll;     // 鍵數篩選狀態（跨場次保留，不存檔）
        while (true) {
            const int choice = runMenu(term, entries, selected, settings, rate, autoPlay,
                                       scores, importer, mapsDir, sortKey, sortAsc,
                                       keyFilter, cache);
            if (choice == kMenuQuit) break;
            if (choice == kMenuSettings) {
                runSettings(term, settings);
                saveSettings(settings, kConfigFile);
                SetSoundVolume(hit, settings.effectVolume);  // 套用新音效音量
                continue;
            }
            if (choice == kMenuMods) {
                runModMenu(term, rate, autoPlay);
                continue;
            }
            if (choice == kMenuResult) {  // 歷史最佳結算回放（選單 r 鍵）
                const ScoreRecord rec = scores.best(entries[selected].path.string());
                if (rec.valid) viewBestResult(term, entries[selected], rec);
                continue;
            }
            const float prevSpeed = settings.scrollSpeed;
            playSong(term, entries[choice], settings, hit, scores, rate, autoPlay);
            if (settings.scrollSpeed != prevSpeed)  // F3/F4 調過則存回
                saveSettings(settings, kConfigFile);
        }
    }  // 還原終端機

    UnloadSound(hit);
    CloseAudioDevice();
    return 0;
}
