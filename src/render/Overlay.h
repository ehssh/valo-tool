#pragma once
#include <string>

struct Shared;

namespace Overlay
{
    struct Monitor { int x = 0, y = 0, w = 0, h = 0; };

    /* the primary monitor in real pixels (call after the process is DPI aware) */
    Monitor PrimaryMonitor();

    /*
     *  The render thread: owns the overlay window, draws the newest EspFrame once per display
     *  refresh, and the F1 menu on top. Menu changes go to shared.settings and are saved to
     *  `settings_path` when the menu closes. Returns when shared.running goes false.
     */
    void Run(Shared& shared, const Monitor& mon, const std::wstring& settings_path);
}
