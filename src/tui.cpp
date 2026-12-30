#include "tui.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>

#include "frame_pacer.h"
#include "strutil.h"

namespace tui {

namespace {

// 下方 n/8 實心塊：n=1→▁ … n=8→█（0x2580+n）
constexpr uint32_t lowerEighth(int n) { return 0x2580u + static_cast<uint32_t>(n); }

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

void appendInt(std::string& out, int v) {
    char buf[12];
    out.append(buf, std::to_chars(buf, buf + sizeof(buf), v).ptr);
}

void appendRgb(std::string& out, const char* prefix, int r, int g, int b) {
    out += prefix;
    appendInt(out, r);
    out += ';';
    appendInt(out, g);
    out += ';';
    appendInt(out, b);
}

}  // namespace

// ---------------- Terminal ----------------

bool Terminal::isTTY() { return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO); }

Terminal::Terminal() {
    if (!isTTY()) return;
    if (tcgetattr(STDIN_FILENO, &orig_) != 0) return;

    termios raw = orig_;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_oflag &= ~(OPOST);
    raw.c_cc[VMIN] = 0;   // 非阻塞輪詢
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    ok_ = true;

    writer_ = std::thread(&Terminal::writerLoop, this);  // 背景輸出
    if (pipe(wakePipe_) == 0) reader_ = std::thread(&Terminal::readerLoop, this);

    refreshSize();
    // 替代螢幕、隱藏游標、推入 Kitty keyboard 旗標（1 區分 + 2 事件類型 + 8 全鍵escape）
    write("\x1b[?1049h\x1b[?25l\x1b[>15u");
}

Terminal::~Terminal() {
    if (!ok_) return;
    write("\x1b[<u\x1b[?25h\x1b[?1049l");  // pop kitty、顯示游標、回主螢幕
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stop_ = true;
    }
    cv_.notify_one();
    if (reader_.joinable()) {
        (void)!::write(wakePipe_[1], "x", 1);
        reader_.join();
    }
    for (int fd : wakePipe_)
        if (fd >= 0) close(fd);
    if (writer_.joinable()) writer_.join();  // 確保還原序列已寫出
    tcsetattr(STDIN_FILENO, TCSANOW, &orig_);
}

// 主執行緒只把輸出排入佇列，實際寫入在背景，避免大量寫入（如 kitty 圖片）阻塞畫面
void Terminal::write(const std::string& s) {
    if (!ok_ || s.empty()) return;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        outq_ += s;
    }
    cv_.notify_one();
}

bool Terminal::ready() {
    std::lock_guard<std::mutex> lk(mtx_);
    return outq_.empty() && !writing_;
}

void Terminal::writerLoop() {
    // 與主迴圈同級：CPU 忙碌時畫好的幀才不會卡在這裡
    const RealtimeScope realtime{std::chrono::milliseconds(2)};
    std::string chunk;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait(lk, [&] { return stop_ || !outq_.empty(); });
            if (stop_ && outq_.empty()) return;
            chunk.swap(outq_);
            writing_ = true;
        }
        size_t off = 0;
        while (off < chunk.size()) {
            const ssize_t w = ::write(STDOUT_FILENO, chunk.data() + off, chunk.size() - off);
            if (w > 0) off += static_cast<size_t>(w);
            else if (w < 0 && errno == EINTR) continue;
            else break;
        }
        chunk.clear();
        std::lock_guard<std::mutex> lk(mtx_);
        writing_ = false;
    }
}

void Terminal::refreshSize() {
    winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
        rows_ = ws.ws_row;
        cols_ = ws.ws_col;
        if (ws.ws_col > 0 && ws.ws_xpixel >= ws.ws_col && ws.ws_ypixel >= ws.ws_row) {
            cellW_ = ws.ws_xpixel / ws.ws_col;
            cellH_ = ws.ws_ypixel / ws.ws_row;
        }
    }
}

std::vector<KeyEvent> Terminal::poll() {
    std::vector<KeyEvent> events;
    if (!ok_) return events;

    {
        std::lock_guard<std::mutex> lk(inMtx_);
        inTaken_.swap(inq_);
    }
    for (const InputChunk& c : inTaken_) {
        const size_t first = events.size();
        buf_ += c.bytes;
        parseInput(events);
        for (size_t i = first; i < events.size(); ++i) events[i].at = c.at;
    }
    inTaken_.clear();
    return events;
}

void Terminal::readerLoop() {
    const RealtimeScope realtime{std::chrono::milliseconds(2)};
    char tmp[512];
    for (;;) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        FD_SET(wakePipe_[0], &fds);
        if (select(std::max(STDIN_FILENO, wakePipe_[0]) + 1, &fds, nullptr, nullptr, nullptr) < 0) {
            if (errno == EINTR) continue;
            return;
        }
        const auto at = std::chrono::steady_clock::now();
        if (FD_ISSET(wakePipe_[0], &fds)) return;
        const ssize_t n = read(STDIN_FILENO, tmp, sizeof(tmp));
        if (n > 0) {
            std::lock_guard<std::mutex> lk(inMtx_);
            inq_.push_back({std::string(tmp, static_cast<size_t>(n)), at});
        } else {  // 終端機已關閉時 select 會一直回報可讀，避免空轉
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}

void Terminal::parseInput(std::vector<KeyEvent>& events) {
    size_t i = 0;
    while (i < buf_.size()) {
        const unsigned char c = buf_[i];
        if (c != 0x1b) {  // 一般位元組（如 Ctrl-C 0x03）
            events.push_back({c, KeyEvent::Press});
            ++i;
            continue;
        }
        // ESC：可能是 CSI 序列、SS3（功能鍵）或孤立 Esc
        if (i + 1 >= buf_.size()) break;  // 不完整，保留尾段
        if (buf_[i + 1] == 'O') {  // SS3：\eOP..\eOS = F1..F4
            if (i + 2 >= buf_.size()) break;
            const char f = buf_[i + 2];
            if (f == 'P') events.push_back({kKeyF1, KeyEvent::Press});
            else if (f == 'Q') events.push_back({kKeyF2, KeyEvent::Press});
            else if (f == 'R') events.push_back({kKeyF3, KeyEvent::Press});
            else if (f == 'S') events.push_back({kKeyF4, KeyEvent::Press});
            i += 3;
            continue;
        }
        if (buf_[i + 1] != '[') {
            events.push_back({27, KeyEvent::Press});  // 孤立 Esc
            ++i;
            continue;
        }
        // 找 CSI 終止字元 (0x40-0x7E)
        size_t j = i + 2;
        while (j < buf_.size() && !(buf_[j] >= 0x40 && buf_[j] <= 0x7E)) ++j;
        if (j >= buf_.size()) break;  // 不完整

        const char final = buf_[j];
        const std::string body = buf_.substr(i + 2, j - (i + 2));
        // 事件類型在參數最後一段 ":event"，預設 1（按下）
        auto eventType = [](const std::string& b) {
            const size_t semi = b.find(';');  // 前面的 ':' 屬於按鍵欄位，不是事件類型
            const size_t c = semi == std::string::npos ? semi : b.find(':', semi);
            if (c == std::string::npos) return 1;
            try {
                return std::stoi(b.substr(c + 1));
            } catch (...) {
                return 1;
            }
        };
        if (final == 'u') {
            // Kitty: keycode[:alt][;mods[:event]]
            try {
                const size_t semi = body.find(';');
                std::string keyfield = (semi == std::string::npos) ? body : body.substr(0, semi);
                const size_t kc = keyfield.find(':');
                int code = std::stoi(keyfield.substr(0, kc));
                if (code == 57364) code = kKeyF1;  // Kitty 功能鍵 PUA → 合成碼
                else if (code == 57365) code = kKeyF2;
                else if (code == 57366) code = kKeyF3;
                else if (code == 57367) code = kKeyF4;
                const int ev = (semi == std::string::npos) ? 1 : eventType(body);
                KeyEvent event{code, static_cast<KeyEvent::Type>(ev)};
                const int mods =
                    (semi == std::string::npos) ? 1 : std::atoi(body.c_str() + semi + 1);
                if (((mods - 1) & 1) != 0) {  // Shift；字元在第二個 ':' 欄位
                    if (kc != std::string::npos) event.shifted = std::atoi(&keyfield[kc + 1]);
                    else if (code >= 'a' && code <= 'z') event.shifted = code - 32;
                }
                events.push_back(event);
            } catch (...) {
            }
        } else if (final >= 'A' && final <= 'D') {
            // 方向鍵（含 kitty 事件類型，如 \e[1;1:3A）
            const int code = (final == 'A')   ? kKeyUp
                             : (final == 'B') ? kKeyDown
                             : (final == 'C') ? kKeyRight
                                              : kKeyLeft;
            events.push_back({code, static_cast<KeyEvent::Type>(eventType(body))});
        } else if (final == '~') {
            // CSI tilde 功能鍵：11~=F1、12~=F2、13~=F3、14~=F4（前導數字）
            int num = 0;
            try {
                num = std::stoi(body.substr(0, body.find_first_of(";:")));
            } catch (...) {
            }
            if (num == 11) events.push_back({kKeyF1, static_cast<KeyEvent::Type>(eventType(body))});
            else if (num == 12)
                events.push_back({kKeyF2, static_cast<KeyEvent::Type>(eventType(body))});
            else if (num == 13)
                events.push_back({kKeyF3, static_cast<KeyEvent::Type>(eventType(body))});
            else if (num == 14)
                events.push_back({kKeyF4, static_cast<KeyEvent::Type>(eventType(body))});
        }
        i = j + 1;
    }
    buf_.erase(0, i);
}

// ---------------- PixelCanvas ----------------

void PixelCanvas::resize(int cols, int rows) {
    cols_ = std::max(1, cols);
    rows_ = std::max(1, rows);
    const size_t pixels = static_cast<size_t>(cols_) * rows_ * 8;
    on_.assign(pixels, 0);
    px_.assign(pixels, Rgb{0, 0, 0});
    textCp_.assign(static_cast<size_t>(cols_) * rows_, 0);
    textColor_.assign(static_cast<size_t>(cols_) * rows_, Rgb{0, 0, 0});
    bgOn_.assign(static_cast<size_t>(cols_) * rows_, 0);
    bgColor_.assign(static_cast<size_t>(cols_) * rows_, Rgb{0, 0, 0});
    prev_.assign(static_cast<size_t>(cols_) * rows_, Cell{1, 1, 1, 1, 1, 1, 1});  // 強制首幀全畫
}

void PixelCanvas::clear() {
    std::fill(on_.begin(), on_.end(), 0);
    std::fill(textCp_.begin(), textCp_.end(), 0);
    std::fill(bgOn_.begin(), bgOn_.end(), 0);
}

void PixelCanvas::setPixel(int cx, int py, Rgb color) {
    if (cx < 0 || py < 0 || cx >= pxW() || py >= pxH()) return;
    const size_t idx = static_cast<size_t>(py) * cols_ + cx;
    on_[idx] = 1;
    px_[idx] = color;
}

void PixelCanvas::fillRect(int cx0, int py0, int cx1, int py1, Rgb color) {
    if (cx1 < cx0) std::swap(cx0, cx1);
    if (py1 < py0) std::swap(py0, py1);
    cx0 = std::max(0, cx0);
    py0 = std::max(0, py0);
    cx1 = std::min(pxW() - 1, cx1);
    py1 = std::min(pxH() - 1, py1);
    for (int y = py0; y <= py1; ++y)
        for (int x = cx0; x <= cx1; ++x) setPixel(x, y, color);
}

void PixelCanvas::setReserved(int cx0, int cy0, int cx1, int cy1) {
    rcx0_ = cx0;
    rcy0_ = cy0;
    rcx1_ = cx1;
    rcy1_ = cy1;
}

void PixelCanvas::forceRedraw() {
    std::fill(prev_.begin(), prev_.end(), Cell{0xFFFFFFFFu, 1, 1, 1, 1, 1, 1});
}

void PixelCanvas::invalidate(int cx0, int cy0, int cx1, int cy1) {
    cx0 = std::max(0, cx0);
    cy0 = std::max(0, cy0);
    cx1 = std::min(cols_ - 1, cx1);
    cy1 = std::min(rows_ - 1, cy1);
    for (int y = cy0; y <= cy1; ++y)
        for (int x = cx0; x <= cx1; ++x)
            prev_[static_cast<size_t>(y) * cols_ + x] = Cell{0xFFFFFFFFu, 1, 1, 1, 1, 1, 1};
}

void PixelCanvas::fillRectBg(int cx0, int cy0, int cx1, int cy1, Rgb color) {
    if (cx1 < cx0) std::swap(cx0, cx1);
    if (cy1 < cy0) std::swap(cy0, cy1);
    cx0 = std::max(0, cx0);
    cy0 = std::max(0, cy0);
    cx1 = std::min(cols_ - 1, cx1);
    cy1 = std::min(rows_ - 1, cy1);
    for (int y = cy0; y <= cy1; ++y)
        for (int x = cx0; x <= cx1; ++x) {
            const size_t idx = static_cast<size_t>(y) * cols_ + x;
            bgOn_[idx] = 1;
            bgColor_[idx] = color;
        }
}

void PixelCanvas::putText(int cx, int cy, const std::string& s, Rgb color) {
    if (cy < 0 || cy >= rows_) return;
    int x = cx;
    for (size_t i = 0; i < s.size();) {
        const uint32_t cp = strutil::nextCodepoint(s, i);
        const int w = strutil::displayWidth(cp);
        if (x + w > cols_) break;              // 寬字元不夠兩格時整個略過，避免捲到下一列
        if (x >= 0) {
            const size_t idx = static_cast<size_t>(cy) * cols_ + x;
            textCp_[idx] = cp;
            textColor_[idx] = color;
            if (w == 2 && x + 1 < cols_) {     // 寬字元後半格補空白，蓋掉背景層殘影
                textCp_[idx + 1] = ' ';
                textColor_[idx + 1] = color;
            }
        }
        x += w;
    }
}

void PixelCanvas::flush(std::string& out, const std::string& extra) {
    out.clear();
    out += "\x1b[?2026h";  // 開始同步輸出：終端機原子換幀，避免半幀撕裂
    const size_t headerLen = out.size();
    int lr = -1, lg = -1, lb = -1, lbr = -1, lbg = -1, lbb = -1;
    int curRow = -1, curCol = -1;

    for (int y = 0; y < rows_; ++y) {
        for (int x = 0; x < cols_; ++x) {
            // 保留區（kitty 圖片）：不輸出，避免覆蓋圖片
            if (x >= rcx0_ && x <= rcx1_ && y >= rcy0_ && y <= rcy1_) continue;
            const size_t cidx = static_cast<size_t>(y) * cols_ + x;
            Cell cell;
            if (textCp_[cidx] != 0) {  // 文字覆蓋整格
                cell.cp = textCp_[cidx];
                const Rgb c = textColor_[cidx];
                cell.fr = c.r; cell.fg = c.g; cell.fb = c.b;
                if (bgOn_[cidx]) {  // 選取高亮條等背景色
                    const Rgb b = bgColor_[cidx];
                    cell.br = b.r; cell.bg = b.g; cell.bb = b.b;
                }
            } else {
                // 取本格 8 個子像素，找填色範圍（音符為連續色帶）
                int first = -1, last = -1;
                Rgb color{0, 0, 0};
                for (int s = 0; s < 8; ++s) {
                    const size_t pidx = static_cast<size_t>(y * 8 + s) * cols_ + x;
                    if (on_[pidx]) {
                        if (first < 0) {
                            first = s;
                            color = px_[pidx];
                        }
                        last = s;
                    }
                }
                if (first < 0) {
                    cell.cp = ' ';
                    if (bgOn_[cidx]) {  // 空格也要塗背景（高亮條上的留白）
                        const Rgb b = bgColor_[cidx];
                        cell.br = b.r; cell.bg = b.g; cell.bb = b.b;
                    }
                } else if (first == 0 && last == 7) {  // 整格滿
                    cell.cp = lowerEighth(8);
                    cell.fr = color.r; cell.fg = color.g; cell.fb = color.b;
                } else if (first == 0) {  // 上緣對齊：背景=色，下方挖空
                    cell.cp = lowerEighth(8 - (last + 1));
                    cell.br = color.r; cell.bg = color.g; cell.bb = color.b;  // fg 維持黑
                } else {  // 下緣對齊／中段（近似為下對齊）
                    cell.cp = lowerEighth(last - first + 1);
                    cell.fr = color.r; cell.fg = color.g; cell.fb = color.b;
                }
            }

            if (cell == prev_[cidx]) continue;
            prev_[cidx] = cell;

            if (y != curRow || x != curCol) {
                out += "\x1b[";
                appendInt(out, y + 1);
                out += ';';
                appendInt(out, x + 1);
                out += 'H';
            }
            // 只送有變的顏色分量；空格看不到前景色，不必為它切換
            const bool fgDiff =
                cell.cp != ' ' && (cell.fr != lr || cell.fg != lg || cell.fb != lb);
            const bool bgDiff = cell.br != lbr || cell.bg != lbg || cell.bb != lbb;
            if (fgDiff) {
                appendRgb(out, "\x1b[38;2;", cell.fr, cell.fg, cell.fb);
                lr = cell.fr; lg = cell.fg; lb = cell.fb;
            }
            if (bgDiff) {
                appendRgb(out, fgDiff ? ";48;2;" : "\x1b[48;2;", cell.br, cell.bg, cell.bb);
                lbr = cell.br; lbg = cell.bg; lbb = cell.bb;
            }
            if (fgDiff || bgDiff) out += 'm';
            appendUtf8(out, cell.cp);
            curRow = y;
            curCol = x + 1;  // 終端機自動右移
        }
    }
    if (out.size() == headerLen && extra.empty()) {
        out.clear();
        return;
    }
    out += "\x1b[0m";
    out += extra;
    out += "\x1b[?2026l";  // 結束同步輸出
}

std::string base64Encode(const unsigned char* data, std::size_t n) {
    static const char* tbl =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    for (std::size_t i = 0; i < n; i += 3) {
        const unsigned b0 = data[i];
        const unsigned b1 = (i + 1 < n) ? data[i + 1] : 0;
        const unsigned b2 = (i + 2 < n) ? data[i + 2] : 0;
        out += tbl[b0 >> 2];
        out += tbl[((b0 & 0x03) << 4) | (b1 >> 4)];
        out += (i + 1 < n) ? tbl[((b1 & 0x0F) << 2) | (b2 >> 6)] : '=';
        out += (i + 2 < n) ? tbl[b2 & 0x3F] : '=';
    }
    return out;
}

}  // namespace tui
