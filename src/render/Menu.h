#pragma once
#include "Com.h"
#include "../core/Config.h"
#include "../core/Frame.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

/* mouse + keyboard since the last frame, filled by the overlay's window procedure (pixels) */
struct MenuInput
{
    float mx = -1, my = -1;
    bool  down     = false;   /* left button held */
    bool  pressed  = false;   /* went down since the last frame */
    bool  released = false;
    float wheel    = 0;       /* notches, + = away from the user */
    std::wstring chars;       /* typed printable characters */
    bool  back = false, del = false, left = false, right = false, home = false, end = false;
    bool  enter = false, escape = false, paste = false;

    void EndFrame()
    {
        pressed = released = false;
        wheel = 0;
        chars.clear();
        back = del = left = right = home = end = enter = escape = paste = false;
    }
};

struct MenuStatus
{
    LinkState link = LinkState::NoDevice;
    uint32_t  pid = 0;
    int       enemies = 0;
    int       reads_per_sec = 0;
    int       fps = 0;
};

/* what the user asked for this frame */
struct MenuActions
{
    bool close = false, exit = false, reconnect = false, save = false, reset = false;
};

/*
 *  The F1 menu: a small immediate-mode GUI drawn with Direct2D + DirectWrite on top of the
 *  ESP. Everything is laid out in "menu units" (pixels at 100 %) and scaled by the monitor's
 *  DPI times settings.menu_scale. Render thread only.
 */
class Menu
{
public:
    bool Init(IDWriteFactory* dw);

    /* draws the menu into the current frame and edits `s`; true if `s` changed */
    bool Frame(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush, const MenuInput& in, Settings& s,
               const MenuStatus& st, bool unsaved, MenuActions& act, float scale, int screen_w, int screen_h);

    /* the "running, press F1" hint shown for a few seconds after start-up */
    void DrawToast(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush, const Settings& s,
                   int screen_w, float scale, float seconds_left);

    void OnClose();
    bool WantsIBeam() const { return ibeam_; }

private:
    /* sections of the frame */
    void TitleBar(const MenuInput& raw);
    void Tabs();
    void Content();
    void Footer(bool unsaved);
    void TabVisuals();
    void TabColours();
    void TabAdvanced();
    void TabInfo();

    /* widgets - each lays itself out at y_ and moves y_ down */
    void Section(const wchar_t* label);
    void Note(const wchar_t* text);
    void Toggle(const wchar_t* label, bool& v);
    void Slider(const wchar_t* label, double& v, double lo, double hi, double step, const char* fmt, double shown_mul = 1);
    void SliderI(const wchar_t* label, int& v, int lo, int hi, int step, const char* fmt, double shown_mul = 1);
    void SliderF(const wchar_t* label, float& v, float lo, float hi, float step, const char* fmt);
    void ColourRow(const wchar_t* label, uint32_t& c);
    void Picker(uint32_t id, uint32_t& c);
    void EditRow(const wchar_t* label, std::string& value, size_t max_len);
    bool EditBox(uint32_t id, float l, float t, float r, float b, std::string& value, size_t max_len, bool hex);
    bool Button(const wchar_t* label, float l, float r, int style, const wchar_t* key = nullptr);
    void InfoRow(const wchar_t* label, std::wstring_view value, uint32_t colour, bool dot = false);

    /* helpers */
    uint32_t Id(const wchar_t* s) const;
    bool  Hover(float l, float t, float r, float b) const;      /* inside the scrolled content */
    bool  HoverAny(float l, float t, float r, float b) const;   /* anywhere on the menu */
    float& Anim(uint32_t id, float init);
    float Approach(float cur, float target, float speed = 14.f) const;
    void  RowBg(bool on);

    /* drawing */
    void  Fill(float l, float t, float r, float b, uint32_t c, float a = 1.f);
    void  Round(float l, float t, float r, float b, float rad, uint32_t c, float a = 1.f);
    void  Stroke(float l, float t, float r, float b, float rad, uint32_t c, float w = 1.f);
    void  Circle(float x, float y, float rad, uint32_t c, float a = 1.f);
    void  Text(std::wstring_view s, float l, float t, float r, float b, IDWriteTextFormat* f, uint32_t c,
               DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING, float a = 1.f);
    float TextWidth(std::wstring_view s, IDWriteTextFormat* f) const;

    /* resources */
    bool ok_ = false;
    IDWriteFactory* dw_ = nullptr;
    Com<IDWriteTextFormat> f_body_, f_small_, f_title_, f_section_, f_tab_, f_mono_, f_note_, f_button_;

    /* per frame */
    ID2D1RenderTarget*    rt_ = nullptr;
    ID2D1SolidColorBrush* br_ = nullptr;
    Settings*          s_   = nullptr;
    const MenuStatus*  st_  = nullptr;
    MenuActions*       act_ = nullptr;
    MenuInput in_;                     /* mouse in menu units */
    float k_ = 1, dt_ = 0, alpha_ = 1;
    int64_t now_us_ = 0, last_us_ = 0;
    uint32_t accent_ = 0xF02C56;
    bool  changed_ = false, over_ = false, in_view_ = false, ibeam_ = false, first_ = true;
    float x0_ = 0, x1_ = 0, y_ = 0, vt_ = 0, vb_ = 0;

    /* kept between frames */
    bool  placed_ = false, drag_ = false;
    float pos_x_ = 0, pos_y_ = 0, drag_dx_ = 0, drag_dy_ = 0;
    int   tab_ = 0;
    float tab_x_ = -1;
    float scroll_[4] = {}, content_h_[4] = {};
    uint32_t active_ = 0;              /* widget being dragged / pressed */
    uint32_t picker_ = 0;              /* colour row whose picker is open */
    uint32_t picker_rgb_ = 0;
    float ph_ = 0, ps_ = 0, pv_ = 0;   /* the open picker's HSV */
    uint32_t edit_ = 0;                /* focused text box */
    std::wstring edit_buf_;
    size_t edit_caret_ = 0;
    bool   edit_all_ = false;          /* everything selected (typing replaces it) */
    int64_t blink_t0_ = 0;
    int64_t reset_armed_ = 0;
    std::unordered_map<uint32_t, float> anim_;
};
