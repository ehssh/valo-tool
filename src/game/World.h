#pragma once
#include "../core/Config.h"
#include "../core/Frame.h"
#include <atomic>
#include <mutex>

namespace dma { class Vmm; }

/*
 *  The live settings. The menu (render thread) changes them; the data thread takes a copy
 *  whenever the version moves on, so neither thread ever reads a half-written value.
 */
class SettingsStore
{
public:
    void Set(const Settings& s)
    {
        std::lock_guard<std::mutex> lock(m_);
        s_ = s;
        version_.fetch_add(1, std::memory_order_release);
    }
    Settings Get() const
    {
        std::lock_guard<std::mutex> lock(m_);
        return s_;
    }
    uint32_t Version() const { return version_.load(std::memory_order_acquire); }

private:
    mutable std::mutex    m_;
    Settings              s_;
    std::atomic<uint32_t> version_{ 1 };
};

/* data thread -> menu */
struct Status
{
    std::atomic<LinkState> link{ LinkState::NoDevice };
    std::atomic<uint32_t>  pid{ 0 };
    std::atomic<int>       enemies{ 0 };         /* boxes in the last frame */
    std::atomic<int>       reads_per_sec{ 0 };
};

/* state shared between the main, data and render threads */
struct Shared
{
    std::atomic<bool> running{ true };
    std::atomic<bool> menu_open{ false };
    std::atomic<bool> reconnect_request{ false };   /* menu button */

    /* overlay size in pixels - set once before the threads start */
    int screen_w = 0;
    int screen_h = 0;

    /* data thread -> render thread */
    TripleBuffer<EspFrame> frames;

    SettingsStore settings;
    Status        status;
};

namespace World
{
    /*
     *  The data thread. The ONLY thread that touches the DMA handle. Returns when
     *  shared.running goes false.
     */
    void Run(dma::Vmm& vmm, const GameOffsets& off, Shared& shared);
}
