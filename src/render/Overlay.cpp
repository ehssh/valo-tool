#include "Overlay.h"
#include "Com.h"
#include "Menu.h"
#include "../core/Log.h"
#include "../core/Pacer.h"
#include "../game/World.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_5.h>
#include <windowsx.h>
#include <cmath>

/* d3d11, d2d1, dxgi and dwrite are linked from the .vcxproj */
#pragma comment(lib, "gdi32.lib")

/*
 *  Overlay renderer
 *  ================
 *  Direct3D 11 + Direct2D on the GPU, flip-model swap chain, one frame of queue
 *  (frame-latency waitable object). Each refresh the thread wakes when the GPU is ready for
 *  the next frame, takes the NEWEST boxes at that moment, draws, and presents with vsync.
 *  So the boxes on screen are at most one refresh old and never torn.
 *
 *  Pixel-exactness for the chroma key: the ESP is drawn aliased on integer pixel edges, the
 *  background is cleared to exactly RGB(0,0,0) and no colour drawn is pure black. The F1 menu
 *  (Menu.cpp) is drawn on top, anti-aliased, only while it is open.
 */

namespace
{
    D2D1_COLOR_F Rgb(uint32_t rgb)
    {
        return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.f, ((rgb >> 8) & 0xFF) / 255.f, (rgb & 0xFF) / 255.f, 1.f);
    }

    /* red -> yellow -> green, never black */
    D2D1_COLOR_F HealthColor(float t)
    {
        return D2D1::ColorF(t < 0.5f ? 1.f : 2.f * (1.f - t), t < 0.5f ? 2.f * t : 1.f, 0.f, 1.f);
    }

    /* window procedure state - the window belongs to the render thread, so only it touches these */
    std::atomic<bool>* g_menu_flag = nullptr;
    MenuInput*         g_input     = nullptr;
    HCURSOR            g_cursor    = nullptr;   /* nullptr = hidden (it would show in the fused picture) */

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        MenuInput* in = g_input;
        switch (msg) {
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) { SetCursor(g_cursor); return TRUE; }
            break;
        /* WM_ERASEBKGND is left to Windows: the class brush is black, so before the first frame
           (or if the GPU device can't be created) the window is plain black, never junk */
        case WM_MOUSEMOVE:
            if (in) { in->mx = (float)GET_X_LPARAM(lp); in->my = (float)GET_Y_LPARAM(lp); }
            return 0;
        case WM_LBUTTONDOWN:
            if (in) {
                in->mx = (float)GET_X_LPARAM(lp);
                in->my = (float)GET_Y_LPARAM(lp);
                in->down = in->pressed = true;
            }
            SetCapture(hwnd);
            return 0;
        case WM_LBUTTONUP:
            if (in) { in->down = false; in->released = true; }
            ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            if (in && in->down) { in->down = false; in->released = true; }
            return 0;
        case WM_MOUSEWHEEL:
            if (in) in->wheel += GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
            return 0;
        case WM_CHAR:
            if (in) {
                if (wp == 0x16) in->paste = true;   /* Ctrl+V */
                else if (wp >= 0x20 && wp != 0x7F) in->chars += (wchar_t)wp;
            }
            return 0;
        case WM_KEYDOWN:
            if (in) {
                switch (wp) {
                case VK_BACK:   in->back   = true; break;
                case VK_DELETE: in->del    = true; break;
                case VK_LEFT:   in->left   = true; break;
                case VK_RIGHT:  in->right  = true; break;
                case VK_HOME:   in->home   = true; break;
                case VK_END:    in->end    = true; break;
                case VK_RETURN: in->enter  = true; break;
                case VK_ESCAPE: in->escape = true; break;
                }
            }
            return 0;
        case WM_CLOSE:
            /* Alt+F4 on the overlay closes the menu instead of killing the window */
            if (g_menu_flag) g_menu_flag->store(false);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    class Renderer
    {
    public:
        ~Renderer() { DestroyDevice(); if (hwnd_) DestroyWindow(hwnd_); }

        bool CreateWindowOnce(const Overlay::Monitor& mon)
        {
            if (hwnd_) return true;
            w_ = mon.w;
            h_ = mon.h;

            WNDCLASSEXW wc = {};
            wc.cbSize        = sizeof(wc);
            wc.style         = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc   = WndProc;
            wc.hInstance     = GetModuleHandleW(nullptr);
            wc.hCursor       = nullptr;
            wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
            wc.lpszClassName = L"ValorantDmaEspOverlay";
            RegisterClassExW(&wc);

            hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Valorant DMA ESP",
                                    WS_POPUP, mon.x, mon.y, mon.w, mon.h, nullptr, nullptr, wc.hInstance, nullptr);
            if (!hwnd_) {
                Log::Warn("Could not create the overlay window (error %lu).", GetLastError());
                return false;
            }
            return true;
        }

        /* DirectWrite doesn't depend on the GPU device, so it is made once */
        IDWriteFactory* DWrite()
        {
            if (!dw_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                   (IUnknown**)dw_.Put())))
                Log::Warn("DirectWrite unavailable - the menu can't be shown.");
            return dw_.Get();
        }

        bool CreateDevice(bool vsync)
        {
            DestroyDevice();
            vsync_ = vsync;

            const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                                 D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
            const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;   /* required for Direct2D */
            HRESULT hr = E_FAIL;
            const char* driver = "hardware";
            for (D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP }) {
                hr = D3D11CreateDevice(nullptr, type, nullptr, flags, levels, 4, D3D11_SDK_VERSION, dev_.Put(), nullptr, ctx_.Put());
                if (hr == E_INVALIDARG)   /* pre-11.1 runtime doesn't know 11_1 */
                    hr = D3D11CreateDevice(nullptr, type, nullptr, flags, levels + 1, 3, D3D11_SDK_VERSION, dev_.Put(), nullptr, ctx_.Put());
                if (SUCCEEDED(hr)) break;
                driver = "WARP (software)";
            }
            if (FAILED(hr)) { Log::Warn("D3D11CreateDevice failed (0x%08lx).", hr); return false; }

            Com<IDXGIDevice> dxgi_dev;
            Com<IDXGIAdapter> adapter;
            Com<IDXGIFactory2> factory;
            if (FAILED(dev_.As(dxgi_dev)) || FAILED(dxgi_dev->GetAdapter(adapter.Put())) ||
                FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)factory.Put()))) {
                Log::Warn("DXGI 1.2 not available (Windows 8+ is required).");
                return false;
            }

            /* tearing is only used when vsync is off */
            tearing_ = false;
            if (!vsync_) {
                Com<IDXGIFactory5> f5;
                BOOL allow = FALSE;
                if (SUCCEEDED(factory.As(f5)) &&
                    SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
                    tearing_ = allow != FALSE;
            }

            DXGI_SWAP_CHAIN_DESC1 sd = {};
            sd.Width       = (UINT)w_;
            sd.Height      = (UINT)h_;
            sd.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;   /* not sRGB: colours stay exact */
            sd.SampleDesc  = { 1, 0 };
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.Scaling     = DXGI_SCALING_STRETCH;
            sd.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
            sd.Flags       = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                             (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);

            const char* model = "flip-discard";
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;            /* Windows 10+ */
            hr = factory->CreateSwapChainForHwnd(dev_.Get(), hwnd_, &sd, nullptr, nullptr, sc_.Put());
            if (FAILED(hr)) {
                model = "flip-sequential";
                sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;     /* Windows 8 */
                hr = factory->CreateSwapChainForHwnd(dev_.Get(), hwnd_, &sd, nullptr, nullptr, sc_.Put());
            }
            if (FAILED(hr)) { Log::Warn("CreateSwapChainForHwnd failed (0x%08lx).", hr); return false; }
            factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

            Com<IDXGISwapChain2> sc2;
            if (SUCCEEDED(sc_.As(sc2))) {
                sc2->SetMaximumFrameLatency(1);
                waitable_ = sc2->GetFrameLatencyWaitableObject();
            }

            /* Direct2D on the same device, drawing straight into the swap chain's back buffer */
            D2D1_FACTORY_OPTIONS fo = {};
            hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)d2f_.Put());
            if (FAILED(hr)) { Log::Warn("D2D1CreateFactory failed (0x%08lx).", hr); return false; }
            if (FAILED(hr = d2f_->CreateDevice(dxgi_dev.Get(), d2dev_.Put())) ||
                FAILED(hr = d2dev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.Put()))) {
                Log::Warn("Direct2D device creation failed (0x%08lx).", hr);
                return false;
            }

            /* in D3D11 flip model, buffer 0 always refers to the current back buffer, so one target is enough */
            Com<IDXGISurface> surface;
            if (FAILED(hr = sc_->GetBuffer(0, __uuidof(IDXGISurface), (void**)surface.Put()))) {
                Log::Warn("GetBuffer failed (0x%08lx).", hr);
                return false;
            }
            const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.f, 96.f);
            if (FAILED(hr = dc_->CreateBitmapFromDxgiSurface(surface.Get(), &bp, target_.Put()))) {
                Log::Warn("CreateBitmapFromDxgiSurface failed (0x%08lx).", hr);
                return false;
            }
            dc_->SetTarget(target_.Get());
            dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            dc_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
            if (FAILED(hr = dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush_.Put()))) {
                Log::Warn("CreateSolidColorBrush failed (0x%08lx).", hr);
                return false;
            }

            Log::Info("Overlay %dx%d: Direct3D 11 %s, %s swap chain, %s%s", w_, h_, driver, model,
                      vsync_ ? "vsync" : (tearing_ ? "no vsync (tearing)" : "no vsync"),
                      waitable_ ? ", 1 frame latency" : "");
            return true;
        }

        void DestroyDevice()
        {
            if (waitable_) { CloseHandle(waitable_); waitable_ = nullptr; }
            brush_.Reset(); target_.Reset(); dc_.Reset(); d2dev_.Reset(); d2f_.Reset();
            sc_.Reset(); ctx_.Reset(); dev_.Reset();
        }

        bool HasDevice() const { return (bool)sc_; }
        bool VSync() const { return vsync_; }
        HWND Window() const { return hwnd_; }
        ID2D1DeviceContext*   Context() const { return dc_.Get(); }
        ID2D1SolidColorBrush* Brush() const { return brush_.Get(); }

        /* the monitor's DPI scale (1.0 = 100 %), for the menu */
        float DpiScale() const
        {
            using Fn = UINT(WINAPI*)(HWND);
            static const Fn fn = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
            const UINT dpi = (fn && hwnd_) ? fn(hwnd_) : 96;
            return dpi ? dpi / 96.f : 1.f;
        }

        /* blocks until the GPU can take the next frame (about once per refresh) */
        void WaitForFrame()
        {
            if (waitable_) WaitForSingleObjectEx(waitable_, 100, TRUE);
        }

        void Begin()
        {
            dc_->BeginDraw();
            dc_->SetTransform(D2D1::Matrix3x2F::Identity());
            dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            dc_->Clear(D2D1::ColorF(0, 0, 0, 1));   /* the chroma key */
        }

        void DrawEsp(const EspFrame& f, const Settings& cfg)
        {
            const D2D1_COLOR_F outline = Rgb(cfg.outline_color);
            const D2D1_COLOR_F box     = Rgb(cfg.box_color);
            const D2D1_COLOR_F bar_bg  = Rgb(cfg.bar_bg_color);
            const D2D1_COLOR_F skel    = Rgb(cfg.skeleton_color);
            const int th = cfg.box_thickness;

            for (int i = 0; i < f.count; i++) {
                const EspBox& b = f.boxes[i];
                /* clamp first: NaN fails both tests -> 0 */
                float hp = b.hp;
                if (!(hp >= 0.f)) hp = 0.f;
                if (hp > 1.f) hp = 1.f;

                /* round once to whole pixels; every layer is drawn from the same edges */
                const float l = std::round(b.l), t = std::round(b.t), r = std::round(b.r), btm = std::round(b.b);
                if (r - l < 2 || btm - t < 2) continue;

                /* skeleton under the box, so the box edges stay clean */
                if (cfg.skeleton && b.line_count > 0) {
                    brush_->SetColor(skel);
                    /* aliased lines: odd widths sit on pixel centres */
                    const float o = (cfg.skeleton_thickness % 2) ? 0.5f : 0.f;
                    for (int k = 0; k < b.line_count && k < EspBox::kMaxLines; k++) {
                        const EspLine& ln = b.lines[k];
                        dc_->DrawLine(D2D1::Point2F(std::round(ln.x0) + o, std::round(ln.y0) + o),
                                      D2D1::Point2F(std::round(ln.x1) + o, std::round(ln.y1) + o),
                                      brush_.Get(), (float)cfg.skeleton_thickness);
                    }
                }

                /* outer outline | box | inner outline */
                if (cfg.box) {
                    if (cfg.box_outline) Border(l - 1, t - 1, r + 1, btm + 1, 1, outline);
                    Border(l, t, r, btm, (float)th, box);
                    if (cfg.box_outline && r - l > 2 * th + 2 && btm - t > 2 * th + 2)
                        Border(l + th, t + th, r - th, btm - th, 1, outline);
                }

                if (cfg.health_bar) {
                    /* 3 px fill with a 1 px frame, left of the box */
                    const float bx = l - 6;
                    Fill(bx - 1, t - 1, bx + 4, btm + 1, bar_bg);
                    const float fill_top = btm - std::round((btm - t) * hp);
                    if (fill_top < btm)
                        Fill(bx, fill_top, bx + 3, btm, HealthColor(hp));
                }
            }
        }

        /* false = the device was lost; recreate it */
        bool End()
        {
            HRESULT hr = dc_->EndDraw();
            if (hr == (HRESULT)D2DERR_RECREATE_TARGET) return false;

            const UINT sync  = vsync_ ? 1 : 0;
            const UINT flags = (!vsync_ && tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0;
            hr = sc_->Present(sync, flags);
            if (hr == (HRESULT)DXGI_ERROR_DEVICE_REMOVED || hr == (HRESULT)DXGI_ERROR_DEVICE_RESET) return false;
            return true;
        }

    private:
        void Fill(float l, float t, float r, float b, const D2D1_COLOR_F& c)
        {
            brush_->SetColor(c);
            dc_->FillRectangle(D2D1::RectF(l, t, r, b), brush_.Get());
        }

        /* hollow rectangle `w` pixels wide, from fills so every edge lands on exact pixels */
        void Border(float l, float t, float r, float b, float w, const D2D1_COLOR_F& c)
        {
            brush_->SetColor(c);
            dc_->FillRectangle(D2D1::RectF(l, t, r, t + w), brush_.Get());
            dc_->FillRectangle(D2D1::RectF(l, b - w, r, b), brush_.Get());
            dc_->FillRectangle(D2D1::RectF(l, t + w, l + w, b - w), brush_.Get());
            dc_->FillRectangle(D2D1::RectF(r - w, t + w, r, b - w), brush_.Get());
        }

        HWND hwnd_ = nullptr;
        int  w_ = 0, h_ = 0;
        bool vsync_ = true, tearing_ = false;
        HANDLE waitable_ = nullptr;

        Com<IDWriteFactory>        dw_;
        Com<ID3D11Device>          dev_;
        Com<ID3D11DeviceContext>   ctx_;
        Com<IDXGISwapChain1>       sc_;
        Com<ID2D1Factory1>         d2f_;
        Com<ID2D1Device>           d2dev_;
        Com<ID2D1DeviceContext>    dc_;
        Com<ID2D1Bitmap1>          target_;
        Com<ID2D1SolidColorBrush>  brush_;
    };
}

namespace Overlay
{
    Monitor PrimaryMonitor()
    {
        Monitor m;
        MONITORINFO mi = { sizeof(mi) };
        if (GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            m.x = mi.rcMonitor.left;
            m.y = mi.rcMonitor.top;
            m.w = mi.rcMonitor.right - mi.rcMonitor.left;
            m.h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        } else {
            m.w = GetSystemMetrics(SM_CXSCREEN);
            m.h = GetSystemMetrics(SM_CYSCREEN);
        }
        return m;
    }

    void Run(Shared& sh, const Monitor& mon, const std::wstring& settings_path)
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

        MenuInput input;
        g_input = &input;
        g_menu_flag = &sh.menu_open;

        Settings live = sh.settings.Get();   /* this thread's copy; the menu edits it */
        bool dirty = false;                  /* changed since the last save */
        auto save = [&] { if (Config::SaveSettings(settings_path, live)) dirty = false; };

        Renderer r;
        Menu menu;
        const bool menu_ok = menu.Init(r.DWrite());

        bool shown = false, menu_was_open = false;
        int64_t next_device_try = 0;
        const int64_t toast_until = NowUs() + 8000000;
        int frames = 0, fps = 0;
        int64_t fps_t0 = NowUs();

        while (sh.running.load(std::memory_order_relaxed)) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            const int64_t now = NowUs();
            const bool menu_open = menu_ok && sh.menu_open.load(std::memory_order_relaxed);
            if (menu_open != menu_was_open) {
                if (!menu_open) {
                    menu.OnClose();
                    if (dirty) save();
                } else if (shown) {
                    SetForegroundWindow(r.Window());   /* so typing goes to the menu */
                }
                menu_was_open = menu_open;
            }

            /* the window is up while there is something to show: ESP, menu, or the start-up hint */
            const bool toast = now < toast_until;
            const bool want  = live.esp_enabled || menu_open || toast;
            if (want && !shown) {
                if (!r.CreateWindowOnce(mon)) { sh.running.store(false); break; }
                ShowWindow(r.Window(), SW_SHOW);
                SetWindowPos(r.Window(), HWND_TOPMOST, mon.x, mon.y, mon.w, mon.h, SWP_SHOWWINDOW);
                if (menu_open) SetForegroundWindow(r.Window());
                shown = true;
            } else if (!want && shown) {
                ShowWindow(r.Window(), SW_HIDE);
                shown = false;
            }

            /* the cursor only shows while the menu is open */
            const HCURSOR cursor = menu_open ? LoadCursorW(nullptr, menu.WantsIBeam() ? IDC_IBEAM : IDC_ARROW) : nullptr;
            if (cursor != g_cursor) {
                g_cursor = cursor;
                POINT p;
                if (shown && GetCursorPos(&p) && WindowFromPoint(p) == r.Window()) SetCursor(cursor);
            }

            if (!shown) { input.EndFrame(); Sleep(30); continue; }

            if (r.HasDevice() && r.VSync() != live.vsync) r.DestroyDevice();   /* vsync changed in the menu */
            if (!r.HasDevice()) {
                if (now < next_device_try) { input.EndFrame(); Sleep(50); continue; }
                if (!r.CreateDevice(live.vsync)) {
                    r.DestroyDevice();
                    next_device_try = now + 2000000;
                    continue;
                }
            }

            r.WaitForFrame();

            /* the newest boxes at the last possible moment before drawing */
            sh.frames.Acquire();
            const EspFrame& f = sh.frames.ReadSlot();
            const bool fresh = NowUs() - f.time_us <= (int64_t)live.stale_ms * 1000;

            r.Begin();
            if (live.esp_enabled && fresh) r.DrawEsp(f, live);

            const float scale = r.DpiScale() * (float)live.menu_scale;
            if (menu_open) {
                MenuStatus st;
                st.link          = sh.status.link.load(std::memory_order_relaxed);
                st.pid           = sh.status.pid.load(std::memory_order_relaxed);
                st.enemies       = sh.status.enemies.load(std::memory_order_relaxed);
                st.reads_per_sec = sh.status.reads_per_sec.load(std::memory_order_relaxed);
                st.fps           = fps;

                MenuActions act;
                if (menu.Frame(r.Context(), r.Brush(), input, live, st, dirty, act, scale, mon.w, mon.h)) {
                    sh.settings.Set(live);
                    dirty = true;
                }
                if (act.reset) {
                    Settings d;
                    d.menu_x = live.menu_x;   /* keep the menu where it is */
                    d.menu_y = live.menu_y;
                    live = d;
                    sh.settings.Set(live);
                    dirty = true;
                    Log::Note("Settings reset to the defaults.");
                }
                if (act.save)      save();
                if (act.reconnect) sh.reconnect_request.store(true);
                if (act.close)     sh.menu_open.store(false);
                if (act.exit)      { Log::Note("Exit from the menu."); sh.running.store(false); }
            } else if (toast && menu_ok) {
                menu.DrawToast(r.Context(), r.Brush(), live, mon.w, scale, (toast_until - now) / 1e6f);
            }
            input.EndFrame();

            if (!r.End()) {
                Log::Warn("Graphics device lost - recreating.");
                r.DestroyDevice();
            }

            frames++;
            if (now - fps_t0 >= 1000000) {
                fps = (int)(frames * 1000000LL / (now - fps_t0));
                frames = 0;
                fps_t0 = now;
            }
            if (!live.vsync) Sleep(1);   /* without vsync, don't spin a core */
        }

        if (dirty) save();
        g_input = nullptr;
        g_menu_flag = nullptr;
    }
}
