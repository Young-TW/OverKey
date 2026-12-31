#include "collections_screen.h"

#include <algorithm>
#include <future>
#include <set>
#include <thread>
#include <unordered_map>

#include "md5.h"
#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyUp;

namespace {

struct Import {
    std::vector<Collections::Group> groups;  // 已換成本遊戲的譜面雜湊
    int files = 0;
    int missing = 0;  // 譜庫裡沒有的譜面
};

// 讀取 maps/ 內所有 collection.db（stable 的檔案，或匯入工具由 lazer 轉出）
Import readImports(const fs::path& mapsDir, const std::vector<std::pair<fs::path, std::string>>& maps) {
    Import out;
    std::vector<Collections::Group> found;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(
             mapsDir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it->path().filename() != "collection.db") continue;
        ++out.files;
        for (Collections::Group& g : readOsuCollections(it->path())) found.push_back(std::move(g));
    }
    if (found.empty()) return out;
    std::unordered_map<std::string, std::string> byMd5;
    for (const auto& [path, hash] : maps)
        if (path.extension() == ".osu") byMd5.emplace(md5File(path), hash);
    for (const Collections::Group& g : found) {
        Collections::Group converted{g.name, {}};
        for (const std::string& md5 : g.maps) {
            const auto it = byMd5.find(md5);
            if (it == byMd5.end()) ++out.missing;
            else converted.maps.insert(it->second);
        }
        if (!converted.maps.empty()) out.groups.push_back(std::move(converted));
    }
    return out;
}

}  // namespace

void runCollections(Terminal& term, const std::vector<Entry>& entries, int selected,
                    const fs::path& mapsDir, Collections& collections, std::string& shown) {
    const std::string hash = entries.empty() ? "" : entries[selected].hash;
    const std::string label = entries.empty() ? "" : entries[selected].label;
    std::set<std::string> library;
    for (const Entry& e : entries) library.insert(e.hash);

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out, notice, name;
    bool typing = false, confirmDelete = false;
    std::future<Import> importing;
    int row = 0;  // 0 = 全部譜面，n = 第 n 個分組
    for (std::size_t i = 0; i < collections.groups().size(); ++i)
        if (collections.groups()[i].name == shown) row = static_cast<int>(i) + 1;

    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        const auto& groups = collections.groups();
        // 處理按鍵的途中分組數量可能改變，每個按鍵都要重新計算
        auto rowCount = [&] { return static_cast<int>(groups.size()) + 1; };

        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            if (typing) {
                if (e.code == 27) typing = false;
                else if (e.code == 127 || e.code == 8) strutil::popUtf8(name);
                else if (e.code == 13) {
                    typing = false;
                    if (collections.create(name)) {
                        collections.toggle(name, hash);
                        const auto* made = collections.find(name);
                        row = static_cast<int>(made - groups.data()) + 1;
                        notice = "created \"" + name + "\" with this map";
                    } else {
                        notice = "that name is empty or already used";
                    }
                } else if (const int ch = e.text(); ch >= 32 && !(ch >= 0xD800 && ch <= 0xF8FF)) {
                    strutil::appendUtf8(name, static_cast<uint32_t>(ch));
                }
                continue;
            }
            const bool confirmed = confirmDelete && e.code == 'd';
            confirmDelete = false;
            notice.clear();
            if (e.code == 27 || e.code == 'q' || e.code == 'c' || e.code == 3) return;
            if (e.code == kKeyDown || e.code == 'j') row = (row + 1) % rowCount();
            if (e.code == kKeyUp || e.code == 'k') row = (row + rowCount() - 1) % rowCount();
            if (e.type != KeyEvent::Press) continue;
            const std::string current = row > 0 ? groups[static_cast<std::size_t>(row - 1)].name : "";
            if (e.code == 13) {
                shown = current;
                return;
            }
            if (e.code == 32 && row > 0) collections.toggle(current, hash);
            if (e.code == 'n') {
                typing = true;
                name.clear();
            }
            if (e.code == 'd' && row > 0) {
                if (confirmed) {
                    collections.remove(current);
                    row = std::min(row, rowCount() - 1);
                    if (shown == current) shown.clear();
                    notice = "deleted \"" + current + "\"";
                } else {
                    confirmDelete = true;
                    notice = "press d again to delete \"" + current + "\" (no maps are deleted)";
                }
                continue;
            }
            if (e.code == 'i' && !importing.valid()) {
                std::vector<std::pair<fs::path, std::string>> maps;
                for (const Entry& m : entries) maps.emplace_back(m.path, m.hash);
                importing = std::async(std::launch::async, readImports, mapsDir, std::move(maps));
                notice = "importing...";
            }
        }
        if (importing.valid() &&
            importing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const Import result = importing.get();
            if (result.files == 0) {
                notice = "no collection.db found in " + mapsDir.string() + " - see the README";
            } else {
                // 匯入會重新排序：游標留在原本的分組上
                const std::string current = row > 0 ? groups[static_cast<std::size_t>(row - 1)].name : "";
                const int added = collections.merge(result.groups);
                for (std::size_t i = 0; i < groups.size(); ++i)
                    if (groups[i].name == current) row = static_cast<int>(i) + 1;
                notice = "added " + std::to_string(added) + " maps to " +
                         std::to_string(result.groups.size()) + " collections, " +
                         std::to_string(result.missing) + " maps not in your library";
            }
        }

        const int rows = rowCount();
        canvas.clear();
        canvas.putText(2, 1, "COLLECTIONS", kGold);
        canvas.putText(15, 1, strutil::ellipsizeDisplay(label, term.cols() - 17), kWhite);
        canvas.putText(2, 2,
                       strutil::ellipsizeDisplay(
                           "space add/remove this map   enter show   n new   d delete   i import osu!   esc back",
                           term.cols() - 3),
                       kGray);
        const int top = 4, visible = std::max(1, term.rows() - top - 2);
        const int scroll = std::clamp(row - visible / 2, 0, std::max(0, rows - visible));
        for (int i = scroll; i < rows && i < scroll + visible; ++i) {
            const int y = top + i - scroll;
            const bool sel = i == row;
            if (sel) canvas.fillRectBg(1, y, term.cols() - 2, y, kSelBg);
            if (i == 0) {
                canvas.putText(6, y, "All maps", sel ? kWhite : kGray);
                if (shown.empty()) canvas.putText(2, y, "*", kGold);
                continue;
            }
            const Collections::Group& g = groups[static_cast<std::size_t>(i - 1)];
            if (shown == g.name) canvas.putText(2, y, "*", kGold);
            if (g.maps.count(hash) != 0) canvas.putText(4, y, "\u2713", judgeRgb(Judgment::Great));
            const auto here = std::count_if(g.maps.begin(), g.maps.end(),
                                            [&](const std::string& h) { return library.count(h) != 0; });
            const std::string count = std::to_string(here) + " maps";
            canvas.putText(6, y, strutil::ellipsizeDisplay(g.name, term.cols() - 10 - (int)count.size()),
                           sel ? kWhite : kGray);
            canvas.putText(term.cols() - 3 - (int)count.size(), y, count, kGray);
        }
        const std::string line = typing ? "name: " + name + "_   enter create   esc cancel" : notice;
        canvas.putText(2, term.rows() - 1, strutil::ellipsizeDisplay(line, term.cols() - 3), kGold);
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}
