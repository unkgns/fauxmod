/* platform.hpp - OS timing, thread affinity, and pthread synchronization primitives.
 * SPDX-License-Identifier: MIT
 */
#ifndef FAUXMOD_CORE_PLATFORM_HPP
#define FAUXMOD_CORE_PLATFORM_HPP

#include <atomic>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#ifdef FAUXMOD_HORIZ
#include <switch.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define FAUX_PUBLIC __attribute__((visibility("default")))
#else
#define FAUX_PUBLIC
#endif

namespace faux {

template <typename... Args>
constexpr void Unused(const Args&...) noexcept
{}

#ifndef UNUSED
#define UNUSED(...) ::faux::Unused(__VA_ARGS__)
#endif

inline uint64_t CurrentThreadTag()
{
    static __thread uint64_t tag = 0;
    if (!tag) {
        static std::atomic<uint64_t> next_tag { 0 };
        tag = next_tag.fetch_add(1ull, std::memory_order_relaxed) + 1ull;
    }
    return tag;
}

class CondVar;

class Mutex {
public:
    constexpr explicit Mutex(bool recursive = false) : recursive_(recursive) {}
    ~Mutex() = default;

    Mutex(const Mutex&)            = delete;
    Mutex& operator=(const Mutex&) = delete;

    void lock()
    {
        ensure_init();
        pthread_mutex_lock(&mu_);
        if (depth_ == 0) {
            owner_tag_.store(CurrentThreadTag(), std::memory_order_relaxed);
        }
        depth_++;
    }

    bool try_lock()
    {
        ensure_init();
        if (pthread_mutex_trylock(&mu_) != 0) return false;
        if (depth_ == 0) {
            owner_tag_.store(CurrentThreadTag(), std::memory_order_relaxed);
        }
        depth_++;
        return true;
    }

    void unlock()
    {
        ensure_init();
        if (depth_ > 0 && --depth_ == 0) {
            owner_tag_.store(0ull, std::memory_order_relaxed);
        }
        pthread_mutex_unlock(&mu_);
    }

    bool is_held_by_current_thread() const
    {
        return owner_tag_.load(std::memory_order_relaxed) == CurrentThreadTag();
    }

    pthread_mutex_t* native()
    {
        ensure_init();
        return &mu_;
    }

private:
    friend class CondVar;

    uint32_t release_for_cond_wait()
    {
        uint32_t saved = depth_;
        depth_         = 0;
        owner_tag_.store(0ull, std::memory_order_relaxed);
        return saved;
    }

    void reacquire_after_cond_wait(uint32_t saved_depth)
    {
        owner_tag_.store(CurrentThreadTag(), std::memory_order_relaxed);
        depth_ = saved_depth;
    }

    void ensure_init()
    {
        int s = state_.load(std::memory_order_acquire);
        if (s == 2) return;
        int expected = 0;
        if (state_.compare_exchange_strong(
                expected, 1, std::memory_order_acq_rel, std::memory_order_acquire
            )) {
            pthread_mutexattr_t attr;
            if (pthread_mutexattr_init(&attr) != 0) abort();
            if (recursive_ &&
                pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE) != 0) {
                abort();
            }
            if (pthread_mutex_init(&mu_, &attr) != 0) abort();
            pthread_mutexattr_destroy(&attr);
            state_.store(2, std::memory_order_release);
            return;
        }
        while (state_.load(std::memory_order_acquire) != 2) {
            struct timespec ts { 0, 10000L };
            nanosleep(&ts, nullptr);
        }
    }

    pthread_mutex_t mu_ {};
    bool recursive_ { false };
    std::atomic<int> state_ { 0 };
    uint32_t depth_ { 0 };
    std::atomic<uint64_t> owner_tag_ { 0 };
};

class LockGuard {
public:
    explicit LockGuard(Mutex& m) : m_(m) { m_.lock(); }
    ~LockGuard() { m_.unlock(); }
    LockGuard(const LockGuard&)            = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    Mutex& m_;
};

class CondVar {
public:
    constexpr CondVar() = default;
    ~CondVar()          = default;

    CondVar(const CondVar&)            = delete;
    CondVar& operator=(const CondVar&) = delete;

    void notify_one()
    {
        ensure_init();
        pthread_cond_signal(&cv_);
    }
    void notify_all()
    {
        ensure_init();
        pthread_cond_broadcast(&cv_);
    }

    void wait_for_ms(Mutex& m, uint32_t ms)
    {
        /* pthread_cond_timedwait only unlocks one layer and is invalid on
         * recursive mutexes; require a non-recursive Mutex held at depth 1. */
        if (m.recursive_ || m.depth_ != 1) abort();
        ensure_init();
        struct timespec ts {};
        clock_gettime(monotonic_ ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);
        uint64_t nsec =
            static_cast<uint64_t>(ts.tv_nsec) + static_cast<uint64_t>(ms) * 1000000ull;
        ts.tv_sec           += static_cast<time_t>(nsec / 1000000000ull);
        ts.tv_nsec           = static_cast<long>(nsec % 1000000000ull);
        uint32_t saved_depth = m.release_for_cond_wait();
        pthread_cond_timedwait(&cv_, m.native(), &ts);
        m.reacquire_after_cond_wait(saved_depth);
    }

private:
    void ensure_init()
    {
        int s = state_.load(std::memory_order_acquire);
        if (s == 2) return;
        int expected = 0;
        if (state_.compare_exchange_strong(
                expected, 1, std::memory_order_acq_rel, std::memory_order_acquire
            )) {
            bool mono = false;
#if !defined(__APPLE__) && !defined(FAUXMOD_HORIZ)
            pthread_condattr_t attr;
            if (pthread_condattr_init(&attr) == 0) {
                if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0 &&
                    pthread_cond_init(&cv_, &attr) == 0) {
                    mono = true;
                }
                pthread_condattr_destroy(&attr);
            }
#endif
            if (!mono) pthread_cond_init(&cv_, nullptr);
            monotonic_ = mono;
            state_.store(2, std::memory_order_release);
            return;
        }
        while (state_.load(std::memory_order_acquire) != 2) {
            struct timespec ts { 0, 10000L };
            nanosleep(&ts, nullptr);
        }
    }

    pthread_cond_t cv_ {};
    bool monotonic_ { false };
    std::atomic<int> state_ { 0 };
};

inline uint64_t NowTicks()
{
#ifdef FAUXMOD_HORIZ
    return armGetSystemTick();
#else
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull +
           static_cast<uint64_t>(ts.tv_nsec);
#endif
}

inline double TicksToMs(uint64_t ticks)
{
#ifdef FAUXMOD_HORIZ
    return static_cast<double>(ticks) * 1000.0 /
           static_cast<double>(armGetSystemTickFreq());
#else
    return static_cast<double>(ticks) / 1000000.0;
#endif
}

inline double NowMs()
{
#ifdef FAUXMOD_HORIZ
    uint64_t t = armGetSystemTick(), f = armGetSystemTickFreq();
    return static_cast<double>(t / f) * 1000.0 +
           static_cast<double>(t % f) * 1000.0 / static_cast<double>(f);
#else
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 +
           static_cast<double>(ts.tv_nsec) / 1000000.0;
#endif
}

inline uint64_t ThreadCpuTicks()
{
#ifdef FAUXMOD_HORIZ
    u64 ticks = 0;
    if (R_FAILED(
            svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX)
        ))
        return 0;
    return ticks;
#else
    struct timespec ts {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull +
           static_cast<uint64_t>(ts.tv_nsec);
#endif
}

inline int CurrentCore()
{
#ifdef FAUXMOD_HORIZ
    return static_cast<int>(svcGetCurrentProcessorNumber());
#else
    return -1;
#endif
}

inline void SleepMs(uint32_t ms)
{
    if (ms == 0) ms = 1;
    struct timespec ts { static_cast<time_t>(ms / 1000u),
                         static_cast<long>(ms % 1000u) * 1000000L };
    nanosleep(&ts, nullptr);
}

inline void PinMixerThread()
{
#ifdef FAUXMOD_HORIZ
    static __thread int done = 0;
    if (done) return;
    done          = 1;
    u64 core_mask = 0, prio_mask = 0;
    s32 prio = 0;
    int core = -1;
    if (R_FAILED(svcGetInfo(&core_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) ||
        !core_mask)
        return;
    svcGetInfo(&prio_mask, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0);
    for (int c = 63; c >= 0; c--) {
        if (core_mask & (1ull << c)) {
            core = c;
            break;
        }
    }
    if (core >= 0) svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1ull << core);
    if (R_SUCCEEDED(svcGetThreadPriority(&prio, CUR_THREAD_HANDLE)) && prio > 0 &&
        (prio_mask & (1ull << (prio - 1)))) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, prio - 1);
    }
#endif
}

} // namespace faux

#endif /* FAUXMOD_CORE_PLATFORM_HPP */
