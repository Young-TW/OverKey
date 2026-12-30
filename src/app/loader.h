#ifndef APP_LOADER_H
#define APP_LOADER_H

#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <type_traits>

#include "frame_pacer.h"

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


#endif
