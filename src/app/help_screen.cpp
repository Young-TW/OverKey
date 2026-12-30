#include "help_screen.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <thread>

#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyUp;

namespace {

struct Line {
    const char* key;   // nullptr = 段落標題；空字串 = 空行
    const char* text;
};

constexpr Line kLines[] = {
    {nullptr, "SONG SELECT"},
    {"up/down j/k", "select a map"},
    {"enter", "play"},
    {"r", "best result"},
    {"h", "play history and replays"},
    {"p F1", "preview the map"},
    {"i", "osu! and Quaver replays"},
    {"x", "practice a section"},
    {"m", "mods"},
    {"t", "statistics"},
    {"tab", "settings"},
    {"q esc", "quit"},
    {"", ""},
    {nullptr, "FIND AND SORT"},
    {"/", "search, esc clears"},
    {"s", "next sort order"},
    {"S", "reverse the order"},
    {"1-9 0", "show or hide a key count"},
    {"f", "mark as favorite"},
    {"F", "favorites only"},
    {"c", "collections"},
    {"", ""},
    {nullptr, "SEARCH CONDITIONS"},
    {"star>4", "osu! star rating"},
    {"qd<20", "Quaver difficulty"},
    {"keys=7", "key count"},
    {"length<3:00", "song length"},
    {"notes>1000", "number of notes"},
    {"acc<95", "best accuracy"},
    {"grade>=A", "best grade"},
    {"played<7", "days since last played"},
    {"", ""},
    {nullptr, "MAP PREVIEW"},
    {"left/right", "seek 5 seconds"},
    {"up/down", "change map"},
    {"p F1 esc", "close"},
    {"", ""},
    {nullptr, "PLAYING"},
    {"esc", "pause"},
    {"`", "retry"},
    {"3 4", "scroll speed"},
    {"space", "skip the intro"},
    {"", ""},
    {nullptr, "PRACTICING"},
    {"up/down", "change the rate"},
    {"left", "start the loop here"},
    {"right", "end the loop here"},
    {"", ""},
    {nullptr, "WATCHING A REPLAY"},
    {"space", "pause"},
    {"left/right", "seek 5 seconds"},
    {"h l", "seek 30 seconds"},
    {"up/down", "slower or faster"},
};
constexpr int kLineCount = static_cast<int>(std::size(kLines));

}  // namespace

void runHelp(Terminal& term) {
    constexpr int kTop = 3, kColumn = 40, kKeyWidth = 13;
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    int scroll = 0;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        const int columns = std::clamp((term.cols() - 2) / kColumn, 1, 3);
        const int perColumn = std::max(1, term.rows() - kTop - 2);
        const int maxScroll = std::max(0, kLineCount - columns * perColumn);

        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 13 || e.code == 3 || e.text() == '?')
                return;
            if (e.code == kKeyDown || e.code == 'j') ++scroll;
            if (e.code == kKeyUp || e.code == 'k') --scroll;
            scroll = std::clamp(scroll, 0, maxScroll);
        }
        scroll = std::min(scroll, maxScroll);

        canvas.clear();
        canvas.putText(2, 1, "KEYS", kGold);
        for (int i = scroll; i < kLineCount && i - scroll < columns * perColumn; ++i) {
            const int x = 2 + (i - scroll) / perColumn * kColumn;
            const int y = kTop + (i - scroll) % perColumn;
            const Line& l = kLines[i];
            if (l.key == nullptr) {
                canvas.putText(x, y, l.text, kGold);
                continue;
            }
            canvas.putText(x, y, l.key, kWhite);
            canvas.putText(x + kKeyWidth, y, strutil::ellipsizeDisplay(l.text, kColumn - kKeyWidth - 1),
                           kGray);
        }
        canvas.putText(2, term.rows() - 1, maxScroll > 0 ? "up/down scroll   esc back" : "esc back",
                       kGray);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
