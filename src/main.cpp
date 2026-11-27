/*
 *  Valorant DMA Box ESP - second-PC program
 *  ========================================
 *  Reads Valorant's memory over an FPGA DMA card (MemProcFS) and draws boxes and
 *  health bars on a black fullscreen window that a hardware fuser chroma-keys onto the game.
 *
 *  Threads:
 *      main    - start-up, hotkeys, shutdown
 *      data    - all DMA reads, builds the boxes (game/World.cpp)
 *      render  - the overlay window, draws the newest boxes every refresh (render/Overlay.cpp)
 *
 *  Hotkeys (global, work without focus):
 *      F1  open / close the menu     F2  exit
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <conio.h>
#include <mmsystem.h>
#include <filesystem>
#include <thread>

#include "core/Config.h"
#include "core/Log.h"
#include "dma/Dma.h"
#include "game/World.h"
#include "render/Overlay.h"

namespace
{
    Shared* g_shared = nullptr;
    HANDLE  g_exit_done = nullptr;

    /* console closed / Ctrl+C: stop the threads and close the DMA handle properly */
    BOOL WINAPI ConsoleHandler(DWORD type)
    {
        if (!g_shared) return FALSE;
        g_shared->running.store(false);
        if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT)
            WaitForSingleObject(g_exit_done, 4000);   /* Windows kills the process when this returns */
        return TRUE;
    }

    void EnableDpiAwareness()
    {
        /* real pixels, not DPI-scaled ones - otherwise at 125%/150% Windows stretches the overlay */
        using Fn = BOOL(WINAPI*)(HANDLE);
        if (HMODULE user32 = GetModuleHandleW(L"user32.dll"))
            if (auto fn = (Fn)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext"))
                if (fn((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */))
                    return;
        SetProcessDPIAware();
    }

    int Fail(const char* msg)
    {
        Log::Warn("%s", msg);
        Log::Note("Press any key to exit.");
        _getch();
        Log::Shutdown();
        return 1;
    }
}

int main()
{
    EnableDpiAwareness();
    timeBeginPeriod(1);
    SetConsoleTitleW(L"Valorant DMA ESP");

    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(exe).parent_path();

    Log::Init((dir / L"valorant-esp.log").c_str());
    printf("========================================\n"
           "      Valorant DMA Box ESP  (2nd PC)\n"
           "========================================\n\n");

    /* 1. config - both files are read from the exe's folder, whatever the start-up folder is */
    const std::wstring settings_path = (dir / L"settings.json").wstring();
    Settings cfg;
    Config::LoadSettings(settings_path, cfg);

    GameOffsets off;
    if (!Config::LoadOffsets((dir / L"offsets.json").wstring(), off))
        return Fail("offsets.json is required next to the exe (every offset must be present).");

    /* 2. DMA */
    if (!dma::LoadLibraries())
        return Fail("vmm.dll and leechcore.dll (and FTD3XX.dll for USB boards) must be next to the exe.");

    dma::Vmm vmm;
    Log::Note("Initializing DMA device...");
    if (!vmm.Open(dma::MakeOpenOptions(cfg)))
        return Fail("DMA init failed. Check the FPGA connection.");

    /* 3. threads */
    Shared shared;
    shared.settings.Set(cfg);
    const Overlay::Monitor mon = Overlay::PrimaryMonitor();
    shared.screen_w = mon.w;
    shared.screen_h = mon.h;

    g_shared = &shared;
    g_exit_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);

    std::thread data([&] { World::Run(vmm, off, shared); });
    std::thread render([&] { Overlay::Run(shared, mon, settings_path); });

    printf("\n"
           "  F1  -  Open / close the menu\n"
           "  F2  -  Exit\n\n");
    Log::Note("Press F1 for the menu.");

    /* 4. hotkeys - edge-triggered on the key-down bit */
    bool prev[256] = {};
    auto pressed = [&](int vk) {
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool edge = down && !prev[vk];
        prev[vk] = down;
        return edge;
    };

    while (shared.running.load()) {
        if (pressed(VK_F1)) shared.menu_open.store(!shared.menu_open.load());
        if (pressed(VK_F2)) {
            Log::Note("Shutting down...");
            shared.running.store(false);
            break;
        }
        Sleep(15);
    }

    /* the data thread is joined before the handle is closed, so no read can be in flight */
    render.join();
    data.join();
    vmm.Close();
    timeEndPeriod(1);

    Log::Info("Done.");
    Log::Shutdown();
    SetEvent(g_exit_done);
    return 0;
}
