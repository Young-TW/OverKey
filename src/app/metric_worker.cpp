#include "metric_worker.h"

#include <algorithm>
#include <chrono>

bool MetricWorker::update(std::vector<Entry>& entries, MenuCache& cache) {
    if (jobs_.empty()) {
        for (const Entry& en : entries) {
            if (en.metrics.info && en.metrics.quaverDiff) continue;
            jobs_.push_back({en.path, loader_.submit([p = en.path, stop = stop_] {
                MapMetrics m;
                if (!*stop) loadMetrics(p, m, true);
                return m;
            })});
        }
        total_ = static_cast<int>(jobs_.size());
    }
    bool merged = false;
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        if (it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;
            continue;
        }
        const fs::path path = it->path;
        const MapMetrics m = it->result.get();
        it = jobs_.erase(it);
        const auto entry = std::find_if(entries.begin(), entries.end(),
                                        [&](const Entry& en) { return en.path == path; });
        if (entry == entries.end()) continue;
        if (!entry->metrics.info && m.info) entry->metrics.info = m.info;
        if (!entry->metrics.quaverDiff && m.quaverDiff) {
            entry->metrics.quaverDiff = m.quaverDiff;
            entry->metrics.osuStar = m.osuStar;
        }
        cache.store(path, entry->metrics);  // 算好的指標留給下次啟動
        merged = true;
    }
    return merged;
}
