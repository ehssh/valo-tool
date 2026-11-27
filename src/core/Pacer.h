#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdint>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/*
 *  Monotonic clock in microseconds (QueryPerformanceCounter).
 */
inline int64_t NowUs()
{
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (int64_t)f.QuadPart; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (int64_t)((c.QuadPart / freq) * 1000000 + (c.QuadPart % freq) * 1000000 / freq);
}

/*
 *  Fixed-rate loop pacing for the data thread.
 *
 *  Sleep(n) sleeps longer than asked (more without timeBeginPeriod), so this keeps a fixed
 *  schedule instead: each tick is due `interval` after the previous one was due, using a
 *  high-resolution waitable timer (Windows 10 1803+), which wakes within a fraction of a
 *  millisecond. If a tick ran long, the
 *  schedule restarts from now rather than firing a burst of catch-up ticks.
 */
class Pacer
{
public:
    explicit Pacer(int64_t interval_us) : interval_(interval_us)
    {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) {
            high_res_ = false;
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }
        next_ = NowUs() + interval_;
    }
    ~Pacer() { if (timer_) CloseHandle(timer_); }
    Pacer(const Pacer&) = delete;
    Pacer& operator=(const Pacer&) = delete;

    bool HighResolution() const { return high_res_; }
    void SetInterval(int64_t us) { interval_ = us; }

    /* sleeps until the next tick is due */
    void Wait()
    {
        const int64_t now = NowUs();
        if (next_ - now > 50) {
            if (timer_) {
                LARGE_INTEGER due;
                due.QuadPart = -(LONGLONG)((next_ - now) * 10);   /* relative, 100 ns units */
                if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0))
                    WaitForSingleObject(timer_, INFINITE);
                else
                    Sleep((DWORD)((next_ - now) / 1000));
            } else {
                Sleep((DWORD)((next_ - now) / 1000));
            }
        }
        const int64_t after = NowUs();
        next_ += interval_;
        if (next_ < after)   /* fell behind - restart the schedule instead of bursting */
            next_ = after + interval_;
    }

private:
    HANDLE  timer_    = nullptr;
    bool    high_res_ = true;
    int64_t interval_;
    int64_t next_;
};
