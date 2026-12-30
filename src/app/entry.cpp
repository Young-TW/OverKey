#include "entry.h"

#include <algorithm>
#include <system_error>

namespace {

// 探測單一譜面檔；支援（mania 1K–10K）則填入 out 回傳 true。指標優先套磁碟快取。
bool tryMakeEntry(const fs::path& dir, const fs::path& p, MenuCache& cache,
                  ScoreBook& scores, Entry& out) {
    if (p.extension() != ".osu" && p.extension() != ".qua") return false;
    const BeatmapHeader h = probeBeatmap(p);
    if (!h.isSupported()) return false;
    std::string label = h.label();
    if (label.empty()) label = p.lexically_relative(dir).replace_extension("").string();
    out = Entry{p, std::move(label), {}, h.keyCount, cache.hashOf(p)};
    scores.adopt(p.string(), out.hash);
    cache.apply(p, out.metrics);  // 快取有的摘要／難度直接補上，背景就不必重算
    return true;
}

}  // namespace

std::vector<Entry> scanMaps(const fs::path& dir, MenuCache& cache, ScoreBook& scores) {
    std::vector<Entry> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(
             dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        Entry e;
        if (tryMakeEntry(dir, it->path(), cache, scores, e)) out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(),
              [](const Entry& a, const Entry& b) { return a.label < b.label; });
    scores.saveIfMigrated();
    return out;
}

void ingestNewMaps(MapImporter& importer, const fs::path& dir, std::vector<Entry>& entries,
                   int& selected, MenuCache& cache, ScoreBook& scores) {
    std::vector<fs::path> fresh = importer.drainNewMaps();
    if (fresh.empty()) return;
    const fs::path selPath = entries.empty() ? fs::path{} : entries[selected].path;
    for (const auto& p : fresh) {
        if (std::any_of(entries.begin(), entries.end(),
                        [&](const Entry& e) { return e.path == p; }))
            continue;
        Entry e;
        if (tryMakeEntry(dir, p, cache, scores, e)) entries.push_back(std::move(e));
    }
    scores.saveIfMigrated();
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.label < b.label; });
    if (!selPath.empty()) {
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [&](const Entry& e) { return e.path == selPath; });
        if (it != entries.end()) selected = static_cast<int>(it - entries.begin());
    }
}
