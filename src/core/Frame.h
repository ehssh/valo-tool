#pragma once
#include <atomic>
#include <cstdint>

/* what the data thread is doing, shown in the menu */
enum class LinkState : int { NoDevice, WaitingForGame, Loading, InGame, Paused };

/*
 *  What the data thread hands to the render thread: finished screen-space boxes and, when the
 *  skeleton was read, its line segments.
 */
struct EspLine
{
    float x0, y0, x1, y1;   /* pixels */
};

struct EspBox
{
    static constexpr int kMaxLines = 16;

    float   l, t, r, b;     /* pixels */
    float   hp;             /* 0..1 */
    int     line_count;     /* 0 = no skeleton */
    EspLine lines[kMaxLines];
};

struct EspFrame
{
    static constexpr int kMaxBoxes = 64;

    int64_t  time_us = 0;    /* NowUs() when the camera + positions were read */
    int      count   = 0;
    EspBox   boxes[kMaxBoxes];
};

/*
 *  Lock-free single-producer / single-consumer "latest value" buffer.
 *
 *  Three slots: the writer fills its own, then swaps it with the shared middle slot; the reader
 *  swaps the middle slot with its own when a new one is waiting. Neither side ever waits for
 *  the other and nothing is allocated. The reader always gets the newest complete frame; older
 *  unread ones are simply overwritten.
 */
template<class T>
class TripleBuffer
{
public:
    T&   WriteSlot() { return slots_[write_]; }

    void Publish()
    {
        const uint32_t old = middle_.exchange(write_ | kFresh, std::memory_order_acq_rel);
        write_ = old & kIndex;
    }

    /* true if a newer frame was taken; ReadSlot() is the newest either way */
    bool Acquire()
    {
        if (!(middle_.load(std::memory_order_relaxed) & kFresh)) return false;
        const uint32_t old = middle_.exchange(read_, std::memory_order_acq_rel);
        read_ = old & kIndex;
        return true;
    }

    const T& ReadSlot() const { return slots_[read_]; }

private:
    static constexpr uint32_t kIndex = 3;
    static constexpr uint32_t kFresh = 4;

    T                     slots_[3]{};
    uint32_t              write_ = 0;
    uint32_t              read_  = 1;
    std::atomic<uint32_t> middle_{ 2 };
};
