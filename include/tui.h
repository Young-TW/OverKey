#ifndef TUI_H
#define TUI_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <termios.h>

namespace tui {

struct Rgb {
    uint8_t r, g, b;
};

// 方向鍵 / 功能鍵以負值表示，避免與 unicode keycode 衝突
inline constexpr int kKeyUp = -1;
inline constexpr int kKeyDown = -2;
inline constexpr int kKeyRight = -3;
inline constexpr int kKeyLeft = -4;
inline constexpr int kKeyF1 = -11;
inline constexpr int kKeyF2 = -12;
inline constexpr int kKeyF3 = -13;
inline constexpr int kKeyF4 = -14;

// 一次鍵盤事件（透過 Kitty keyboard protocol 取得）
struct KeyEvent {
    int code;  // Kitty keycode（字母為小寫 unicode；Esc=27、Enter=13、Space=32；方向鍵見上）
    enum Type { Press = 1, Repeat = 2, Release = 3 } type;
    std::chrono::steady_clock::time_point at{};  // 位元組抵達的時刻（判定用，與幀無關）
    int shifted = 0;  // 按住 Shift 時實際打出的字元（如 S、>）；0 = 與 code 相同
    int text() const { return shifted != 0 ? shifted : code; }
};

// 終端機 RAII：raw mode、替代螢幕、隱藏游標、啟用 Kitty keyboard protocol。
// 離開時完整還原。需要在真正的 tty 上執行（isTTY() 為 false 時不應使用）。
class Terminal {
public:
    Terminal();
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    static bool isTTY();

    std::vector<KeyEvent> poll();  // 取出並解析至今收到的輸入
    void write(const std::string& s);  // 排入背景 writer，立即返回（不阻塞主迴圈）
    // 先前的輸出是否都已交給終端機。畫新幀前先檢查，否則終端機跟不上時
    // 舊幀會無限堆積，畫面越來越落後輸入與音樂。
    bool ready();

    int rows() const { return rows_; }
    int cols() const { return cols_; }
    int cellW() const { return cellW_; }  // 一格的裝置像素尺寸（圖片定位用）
    int cellH() const { return cellH_; }
    void refreshSize();

private:
    void writerLoop();  // 背景輸出執行緒：把佇列寫到終端機
    void readerLoop();  // 背景輸入執行緒：按鍵一到就記下時刻，不必等下一幀
    void parseInput(std::vector<KeyEvent>& events);  // 解析 buf_ 中已完整的序列

    termios orig_{};
    bool ok_ = false;
    std::string buf_;  // 跨幀保留未解析完的位元組
    int rows_ = 24, cols_ = 80;
    int cellW_ = 8, cellH_ = 16;  // 終端機未回報像素尺寸時的假設值

    struct InputChunk {
        std::string bytes;
        std::chrono::steady_clock::time_point at;
    };
    std::thread reader_;
    std::mutex inMtx_;
    std::vector<InputChunk> inq_;
    std::vector<InputChunk> inTaken_;  // poll() 重用的緩衝
    int wakePipe_[2] = {-1, -1};       // 結束時喚醒 reader

    std::thread writer_;
    std::mutex mtx_;
    std::condition_variable cv_;
    std::string outq_;  // 待寫入的輸出佇列
    bool writing_ = false;  // writer 正在寫出一批資料
    bool stop_ = false;
};

// 以八分塊字元（▁▂…▇█）提供垂直 8 倍次格解析度的實心畫布。
// 水平單位為「格」，垂直單位為「像素」(= rows*8)，每像素可獨立上色。
// flush() 只輸出與上一幀不同的格子（diff 渲染）。
class PixelCanvas {
public:
    PixelCanvas(int cols, int rows) { resize(cols, rows); }

    void resize(int cols, int rows);
    void clear();  // 清空本幀內容（保留 prev 以供 diff）

    int cols() const { return cols_; }
    int rows() const { return rows_; }
    int pxW() const { return cols_; }       // 水平：每格 1 像素
    int pxH() const { return rows_ * 8; }   // 垂直：每格 8 像素

    void setPixel(int cx, int py, Rgb color);
    void fillRect(int cx0, int py0, int cx1, int py1, Rgb color);  // 含端點（像素座標）
    // 格粒度背景填充（含端點，cy 為格列）：文字格與空格都套用背景色，供選取高亮條用
    void fillRectBg(int cx0, int cy0, int cx1, int cy1, Rgb color);
    // UTF-8 感知：解碼逐字元放置，寬字元（CJK）佔 2 格；cy 為格列
    void putText(int cx, int cy, const std::string& s, Rgb color);

    // 保留區（格座標，含端點）：flush 不輸出此範圍，供 kitty 圖片顯示不被覆蓋。
    // 傳入 cx1<cx0 代表清除保留區。
    void setReserved(int cx0, int cy0, int cx1, int cy1);
    void forceRedraw();  // 下一次 flush 全部重畫
    void invalidate(int cx0, int cy0, int cx1, int cy1);  // 只讓某區下次 flush 重畫

    // 產生 diff 輸出並更新 prev；extra（kitty 圖片操作）併入同一個同步區塊。
    // 畫面沒有變化且無 extra 時 out 為空。
    void flush(std::string& out, const std::string& extra = {});

private:
    struct Cell {
        uint32_t cp = ' ';                 // 顯示的 codepoint
        uint8_t fr = 0, fg = 0, fb = 0;    // 前景色
        uint8_t br = 0, bg = 0, bb = 0;    // 背景色
        bool operator==(const Cell&) const = default;
    };

    int cols_ = 0, rows_ = 0;
    std::vector<uint8_t> on_;       // 每像素是否填色
    std::vector<Rgb> px_;           // 每像素顏色
    std::vector<uint32_t> textCp_;  // 每格文字 codepoint（0 = 無）
    std::vector<Rgb> textColor_;
    std::vector<uint8_t> bgOn_;     // 每格是否填背景（格粒度，fillRectBg）
    std::vector<Rgb> bgColor_;
    std::vector<Cell> prev_;        // 上一幀，用於 diff
    int rcx0_ = 0, rcy0_ = 0, rcx1_ = -1, rcy1_ = -1;  // 保留區（cx1<cx0＝無）
};

// PNG 等二進位轉 base64（kitty graphics 傳輸用）
std::string base64Encode(const unsigned char* data, std::size_t n);

}  // namespace tui

#endif
