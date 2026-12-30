#include "foreign_screen.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <future>
#include <thread>
#include <unordered_map>

#include "foreign_replay.h"
#include "md5.h"
#include "rating_tracker.h"
#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyUp;

namespace {

constexpr const char* kExportDir = "exported";

struct Item {
    ForeignReplay replay;
    std::string file;
    std::optional<Entry> entry;  // 譜庫中對應的譜面
    HitCounts judged{};          // 以本遊戲移植的規則重新判定的次數
};

std::string dayLabel(std::int64_t unixSec) {
    const std::time_t t = static_cast<std::time_t>(unixSec);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

HitCounts judge(const ForeignReplay& r, const Beatmap& map) {
    const Beatmap played = r.mods.apply(map, 0);
    const Replay replay = r.toReplay(map, "");
    auto run = [&](auto&& judge) {
        for (const ReplayEvent& e : replay.events) {
            if (e.press) judge.press(e.lane, e.timeMs);
            else judge.release(e.lane, e.timeMs);
        }
        judge.advance(1.0e9);
        return judge.counts();
    };
    if (r.game == ForeignReplay::Game::Quaver) return run(QuaverJudge{played.notes, r.mods.rate()});
    return run(OsuManiaJudge{played.notes, played.overallDifficulty, r.mods.rate()});
}

std::vector<Item> loadItems(const std::vector<Entry>& entries, const fs::path& dir) {
    std::vector<Item> out;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator();
         it.increment(ec))
        if (auto r = readForeignReplay(it->path()))
            out.push_back({std::move(*r), it->path().filename().string(), std::nullopt, {}});
    if (out.empty()) return out;
    std::unordered_map<std::string, const Entry*> byMd5;
    for (const Entry& e : entries) byMd5.emplace(md5File(e.path), &e);
    for (Item& item : out) {
        const auto it = byMd5.find(item.replay.mapMd5);
        if (it == byMd5.end()) continue;
        item.entry = *it->second;
        if (item.replay.unsupported.empty())
            item.judged = judge(item.replay, loadBeatmap(item.entry->path));
    }
    std::sort(out.begin(), out.end(), [](const Item& a, const Item& b) {
        return a.replay.playedAt > b.replay.playedAt;
    });
    return out;
}

std::string countsText(const HitCounts& c) {
    std::string s;
    for (const int n : c) s += (s.empty() ? "" : " / ") + std::to_string(n);
    return s;
}

}  // namespace

std::optional<ForeignChoice> runForeignReplays(Terminal& term, const std::vector<Entry>& entries,
                                               const fs::path& replayDir, int& row) {
    std::future<std::vector<Item>> loading =
        std::async(std::launch::async, [&] { return loadItems(entries, replayDir); });
    std::optional<std::vector<Item>> items;
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    while (true) {
        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows())
            canvas.resize(term.cols(), term.rows());
        if (!items && loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            items = loading.get();
        const int count = items ? static_cast<int>(items->size()) : 0;
        if (items) row = std::clamp(row, 0, std::max(0, count - 1));

        for (const KeyEvent& e : term.poll()) {
            if (e.type == KeyEvent::Release) continue;
            if (e.code == 27 || e.code == 'q' || e.code == 'i' || e.code == 3) return std::nullopt;
            if (count == 0) continue;
            if (e.code == kKeyDown || e.code == 'j') row = (row + 1) % count;
            if (e.code == kKeyUp || e.code == 'k') row = (row + count - 1) % count;
            if (e.type == KeyEvent::Press && (e.code == 13 || e.code == 'w')) {
                const Item& item = (*items)[static_cast<std::size_t>(row)];
                if (!item.entry || !item.replay.unsupported.empty()) continue;
                return ForeignChoice{*item.entry, item.replay.toReplay(loadBeatmap(item.entry->path),
                                                                       item.entry->hash)};
            }
        }

        canvas.clear();
        canvas.putText(2, 1, "REPLAYS FROM OSU! AND QUAVER", kGold);
        canvas.putText(2, 2, "up/down select   enter watch   esc back", kGray);
        if (!items) {
            canvas.putText(2, 4, "loading...", kGray);
        } else if (count == 0) {
            canvas.putText(2, 4, "none found - put .osr or .qr files in " + replayDir.string() + "/",
                           kGray);
        } else {
            const int top = 5, visible = std::max(1, term.rows() - top - 5);
            const int scroll = std::clamp(row - visible / 2, 0, std::max(0, count - visible));
            canvas.putText(4, top - 1, "date        game    player            accuracy  map", kGray);
            for (int i = scroll; i < count && i < scroll + visible; ++i) {
                const Item& item = (*items)[static_cast<std::size_t>(i)];
                const ForeignReplay& r = item.replay;
                const int y = top + i - scroll;
                const bool sel = i == row;
                const bool playable = item.entry && r.unsupported.empty();
                if (sel) canvas.fillRectBg(1, y, term.cols() - 2, y, kSelBg);
                const Rgb text = !playable ? kComboDim : (sel ? kWhite : kGray);
                canvas.putText(4, y, dayLabel(r.playedAt), text);
                canvas.putText(16, y, r.game == ForeignReplay::Game::Osu ? "osu!" : "Quaver", text);
                canvas.putText(24, y, strutil::ellipsizeDisplay(r.player, 16), text);
                char acc[16];
                std::snprintf(acc, sizeof(acc), "%7.2f%%", r.accuracy());
                canvas.putText(42, y, acc, text);
                std::string label = item.entry ? item.entry->label : "not in your library: " + item.file;
                if (const std::string mods = r.mods.label(); !mods.empty()) label = "[" + mods + "] " + label;
                canvas.putText(52, y, strutil::ellipsizeDisplay(label, term.cols() - 54), text);
            }
            const Item& item = (*items)[static_cast<std::size_t>(row)];
            const int y = term.rows() - 4;
            canvas.putText(2, y, "in the file   " + countsText(item.replay.counts), kWhite);
            if (!item.entry) {
                canvas.putText(2, y + 1, "the map is not in your library", kGold);
            } else if (!item.replay.unsupported.empty()) {
                canvas.putText(2, y + 1, "cannot be replayed: " + item.replay.unsupported, kGold);
            } else {
                canvas.putText(2, y + 1, "judged here   " + countsText(item.judged), kWhite);
                if (!item.replay.judgesAlike)
                    canvas.putText(2, y + 2, "played with different timing windows, so the counts differ", kGray);
            }
        }
        canvas.flush(out);
        term.write(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}

std::string exportReplay(const Entry& entry, const ScoreRecord& play, const fs::path& replayDir,
                         const std::string& player) {
    const auto replay = Replay::load(replayDir / play.replay);
    if (play.replay.empty() || !replay) return "this play has no replay";
    const Beatmap map = loadBeatmap(entry.path);
    const ReplayExport data{*replay, map, md5File(entry.path), player, play.playedAt};
    const bool quaver = entry.path.extension() == ".qua";
    std::string error;
    const std::string bytes = quaver ? writeQr(data, error) : writeOsr(data, error);
    if (bytes.empty()) return "not exported: " + error;

    std::string name = entry.label.substr(0, 100) + " " + dayLabel(play.playedAt) + "-" +
                       std::to_string(play.playedAt % 86400) + (quaver ? ".qr" : ".osr");
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string("/\\:*?\"<>|").find(c) != std::string::npos)
            c = '_';
    const fs::path file = replayDir / kExportDir / name;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << bytes;
    return f.flush() ? "saved " + file.string() : "could not write " + file.string();
}
