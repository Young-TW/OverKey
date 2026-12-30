#include "frame_pacer.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <thread>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

namespace {

using std::chrono::nanoseconds;

constexpr nanoseconds kMinSpin = std::chrono::microseconds(50);
constexpr nanoseconds kMaxSpin = std::chrono::microseconds(1000);

// 自旋時不用 yield()：系統忙碌時那會把 CPU 讓出去，反而錯過死線
inline void cpuRelax() {
#if defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

#if defined(__APPLE__)
uint64_t toMachTicks(nanoseconds ns) {
    static const mach_timebase_info_data_t tb = [] {
        mach_timebase_info_data_t t;
        mach_timebase_info(&t);
        return t;
    }();
    return static_cast<uint64_t>(ns.count()) * tb.denom / tb.numer;
}
#endif

void coarseSleepUntil(FramePacer::Clock::time_point t) {
#if defined(__APPLE__)
    const auto remain = t - FramePacer::Clock::now();
    if (remain > nanoseconds::zero())
        mach_wait_until(mach_absolute_time() + toMachTicks(remain));
#elif defined(__linux__)
    const auto ns = std::chrono::duration_cast<nanoseconds>(t.time_since_epoch()).count();
    const timespec ts{static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
#else
    std::this_thread::sleep_until(t);
#endif
}

}  // namespace

RealtimeScope::RealtimeScope(nanoseconds period) {
#if defined(__APPLE__)
    thread_time_constraint_policy_data_t p{};
    p.period = static_cast<uint32_t>(toMachTicks(period));
    p.computation = static_cast<uint32_t>(toMachTicks(period / 4));
    p.constraint = static_cast<uint32_t>(toMachTicks(period / 2));
    p.preemptible = TRUE;
    active_ = thread_policy_set(pthread_mach_thread_np(pthread_self()),
                                THREAD_TIME_CONSTRAINT_POLICY,
                                reinterpret_cast<thread_policy_t>(&p),
                                THREAD_TIME_CONSTRAINT_POLICY_COUNT) == KERN_SUCCESS;
#elif defined(__linux__)
    (void)period;
    prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);  // 預設 50µs 的計時器合併改為 1ns
    sched_param old{};
    if (pthread_getschedparam(pthread_self(), &oldPolicy_, &old) != 0) return;
    oldPriority_ = old.sched_priority;
    sched_param sp{};
    sp.sched_priority = sched_get_priority_min(SCHED_RR);
    // RESET_ON_FORK：之後建立的背景執行緒不繼承即時排程
    active_ = sched_setscheduler(0, SCHED_RR | SCHED_RESET_ON_FORK, &sp) == 0;
#else
    (void)period;
#endif
}

RealtimeScope::~RealtimeScope() {
#if defined(__APPLE__)
    if (!active_) return;
    thread_standard_policy_data_t p{};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY,
                      reinterpret_cast<thread_policy_t>(&p), THREAD_STANDARD_POLICY_COUNT);
#elif defined(__linux__)
    prctl(PR_SET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL);  // 0 = 還原預設
    if (!active_) return;
    sched_param sp{};
    sp.sched_priority = oldPriority_;
    // 無特權行程不得清除 RESET_ON_FORK，故保留它
    sched_setscheduler(0, oldPolicy_ | SCHED_RESET_ON_FORK, &sp);
#endif
}

void lowerThreadPriority() {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#endif
}

FramePacer::FramePacer(nanoseconds period)
    : period_(period), spin_(std::min(kMaxSpin, period / 4)), deadline_(Clock::now() + period) {}

void FramePacer::reset() { deadline_ = Clock::now() + period_; }

FramePacer::Clock::time_point FramePacer::nextDeadline(Clock::time_point deadline,
                                                       Clock::time_point now,
                                                       nanoseconds period) {
    return (now - deadline > period / 4) ? now + period : deadline + period;
}

void FramePacer::wait() {
    const auto coarse = deadline_ - spin_;
    if (Clock::now() < coarse) {
        coarseSleepUntil(coarse);
        // 遲到變大就立刻加長自旋，變小則緩慢縮回
        const nanoseconds late = Clock::now() - coarse;
        spin_ = std::clamp(std::max(late * 3 / 2, spin_ * 199 / 200), kMinSpin,
                           std::min(kMaxSpin, period_ / 2));
    }
    while (Clock::now() < deadline_) cpuRelax();
    deadline_ = nextDeadline(deadline_, Clock::now(), period_);
}
