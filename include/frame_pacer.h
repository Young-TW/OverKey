#ifndef FRAME_PACER_H
#define FRAME_PACER_H

#include <chrono>

// 幀節奏與執行緒排程：讓主迴圈準時醒來、背景工作不搶它的 CPU。
// 所有排程設定都是盡力而為，權限不足（如 Linux 無 rtprio）時靜默退回一般排程。

// 在作用域內把目前執行緒升為即時排程，離開時還原。
class RealtimeScope {
public:
    explicit RealtimeScope(std::chrono::nanoseconds period);
    ~RealtimeScope();
    RealtimeScope(const RealtimeScope&) = delete;
    RealtimeScope& operator=(const RealtimeScope&) = delete;

private:
    bool active_ = false;
    int oldPolicy_ = 0;
    int oldPriority_ = 0;
};

// 把目前執行緒降為背景優先級（難度計算等可延後的 CPU 工作）
void lowerThreadPriority();

// 固定節奏的幀等待：睡到死線前一小段，再自旋到準點。
// 自旋長度依實測的喚醒遲到量自動調整，排程準時就幾乎不空轉。
class FramePacer {
public:
    using Clock = std::chrono::steady_clock;

    explicit FramePacer(std::chrono::nanoseconds period);

    void wait();   // 等到本幀死線，並排定下一個
    void reset();  // 從現在重新起算（長時間阻塞之後用）

    // 輕微遲到維持原節奏；明顯遲到則從現在重新起算，避免緊接一個過短的幀
    static Clock::time_point nextDeadline(Clock::time_point deadline, Clock::time_point now,
                                          std::chrono::nanoseconds period);

private:
    std::chrono::nanoseconds period_;
    std::chrono::nanoseconds spin_;
    Clock::time_point deadline_;
};

#endif
