#ifndef APP_METRIC_WORKER_H
#define APP_METRIC_WORKER_H

#include <atomic>
#include <future>
#include <memory>
#include <vector>

#include "entry.h"
#include "loader.h"

// 背景指標計算（長度／音符／難度）：獨立的低優先執行緒，避免擋住試聽與摘要載入
class MetricWorker {
public:
    ~MetricWorker() { *stop_ = true; }  // 讓佇列中的任務快速返回

    // 每幀呼叫：派出缺少的計算，並把完成的併入 entries 與快取。有新結果時回傳 true
    bool update(std::vector<Entry>& entries, MenuCache& cache);
    bool busy() const { return !jobs_.empty(); }
    int total() const { return total_; }
    int done() const { return total_ - static_cast<int>(jobs_.size()); }

private:
    struct Job {
        fs::path path;
        std::future<MapMetrics> result;
    };
    std::shared_ptr<std::atomic<bool>> stop_ = std::make_shared<std::atomic<bool>>(false);
    std::vector<Job> jobs_;
    int total_ = 0;
    Loader loader_{true};
};

#endif
