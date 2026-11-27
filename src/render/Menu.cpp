#include "Menu.h"
#include "../core/Pacer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>

namespace
{
    /* layout, in menu units (pixels at 100 %) */
    constexpr float kW = 500, kH = 600;
    constexpr float kTitleH = 50, kTabsH = 40, kFooterH = 36;
    constexpr float kPadX = 24, kRowH = 34, kPickerH = 178;

    /* theme - nothing is near black, because the fuser keys black out */
    constexpr uint32_t kPanel   = 0x22232C;
    constexpr uint32_t kTitleBg = 0x2A2B35;
    constexpr uint32_t kField   = 0x25262F;
    constexpr uint32_t kCard    = 0x2C2D38;
    constexpr uint32_t kHover   = 0x363745;
    constexpr uint32_t kTrack   = 0x464759;
    constexpr uint32_t kLine    = 0x3B3C4A;
    constexpr uint32_t kText    = 0xECEDF3;
    constexpr uint32_t kDim     = 0xA3A5B8;
    constexpr uint32_t kFaint   = 0x77798F;
    constexpr uint32_t kGood    = 0x3DDC97;
    constexpr uint32_t kWarn    = 0xFFC145;
    constexpr uint32_t kBad     = 0xFF5C6C;

    constexpr uint32_t kPresets[8] = { 0xF02C56, 0xFF8C42, 0xFFD23F, 0x3DDC97,
                                       0x2EC4F1, 0x5B8CFF, 0xA66BFF, 0xFFFFFF };

    D2D1_COLOR_F Col(uint32_t c, float a = 1.f)
    {
        return D2D1::ColorF(((c >> 16) & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f, (c & 0xFF) / 255.f, a);
    }

    float Clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

    uint32_t Mix(uint32_t a, uint32_t b, float t)
    {
        t = Clamp01(t);
        auto ch = [&](int sh) {
            const float x = ((a >> sh) & 0xFF) + (((b >> sh) & 0xFF) - (float)((a >> sh) & 0xFF)) * t;
            return (uint32_t)std::lround(x) << sh;
        };
        return ch(16) | ch(8) | ch(0);
    }

    uint32_t HsvToRgb(float h, float s, float v)
    {
        h = (h - std::floor(h)) * 6.f;
        const int   i = (int)h % 6;
        const float f = h - std::floor(h);
        const float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
        float r, g, b;
        switch (i) {
        case 0:  r = v; g = t; b = p; break;
        case 1:  r = q; g = v; b = p; break;
        case 2:  r = p; g = v; b = t; break;
        case 3:  r = p; g = q; b = v; break;
        case 4:  r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
        }
        return ((uint32_t)std::lround(r * 255) << 16) | ((uint32_t)std::lround(g * 255) << 8) | (uint32_t)std::lround(b * 255);
    }

    /* leaves h alone for greys, so the hue doesn't jump while dragging through white/black */
    void RgbToHsv(uint32_t c, float& h, float& s, float& v)
    {
        const float r = ((c >> 16) & 0xFF) / 255.f, g = ((c >> 8) & 0xFF) / 255.f, b = (c & 0xFF) / 255.f;
        const float mx = std::max({ r, g, b }), mn = std::min({ r, g, b }), d = mx - mn;
        v = mx;
        s = mx > 0 ? d / mx : 0;
        if (d <= 0) return;
        if (mx == r)      h = (g - b) / d + (g < b ? 6.f : 0.f);
        else if (mx == g) h = (b - r) / d + 2.f;
        else              h = (r - g) / d + 4.f;
        h /= 6.f;
    }

    std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    std::wstring Fmt(const char* fmt, double v)
    {
        char buf[64];
        snprintf(buf, sizeof(buf), fmt, v);
        return Widen(buf);
    }

    std::wstring ClipboardText()
    {
        std::wstring out;
        if (!OpenClipboard(nullptr)) return out;
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) {
                out = p;
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
        return out;
    }

    D2D1_POINT_2F P(float x, float y) { return D2D1::Point2F(x, y); }
}

/* ---- set-up ---------------------------------------------------------------------------------- */

bool Menu::Init(IDWriteFactory* dw)
{
    dw_ = dw;
    auto make = [&](Com<IDWriteTextFormat>& f, const wchar_t* font, DWRITE_FONT_WEIGHT w, float size, bool wrap) {
        if (!dw || FAILED(dw->CreateTextFormat(font, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                               size, L"en-us", f.Put())))
            return false;
        f->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        return true;
    };
    ok_ = make(f_body_,    L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    14.f, false) &&
          make(f_small_,   L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    12.f, false) &&
          make(f_title_,   L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD,      15.f, false) &&
          make(f_section_, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.f, false) &&
          make(f_tab_,     L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.5f, false) &&
          make(f_button_,  L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.5f, false) &&
          make(f_mono_,    L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    14.f, false) &&
          make(f_note_,    L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    12.5f, true);
    return ok_;
}

void Menu::OnClose()
{
    edit_ = picker_ = active_ = 0;
    drag_ = false;
    reset_armed_ = 0;
}

/* ---- frame ----------------------------------------------------------------------------------- */

bool Menu::Frame(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush, const MenuInput& raw, Settings& s,
                 const MenuStatus& st, bool unsaved, MenuActions& act, float scale, int screen_w, int screen_h)
{
    if (!ok_) return false;
    rt_ = dc; br_ = brush; s_ = &s; st_ = &st; act_ = &act;
    changed_ = false; ibeam_ = false; alpha_ = 1.f;

    now_us_ = NowUs();
    dt_ = last_us_ ? std::min(0.1f, (float)(now_us_ - last_us_) / 1e6f) : 0.f;
    last_us_ = now_us_;
    accent_ = s.menu_accent;
    k_ = std::clamp(scale, 0.5f, 4.f);

    /* position: saved, else centred; dragged by the title bar; always fully on screen */
    const float pw = kW * k_, ph = kH * k_;
    if (!placed_) {
        pos_x_ = s.menu_x >= 0 ? (float)s.menu_x : (screen_w - pw) * 0.5f;
        pos_y_ = s.menu_y >= 0 ? (float)s.menu_y : (screen_h - ph) * 0.5f;
        placed_ = true;
    }
    if (drag_) {
        if (raw.down) {
            pos_x_ = raw.mx - drag_dx_;
            pos_y_ = raw.my - drag_dy_;
        } else {
            drag_ = false;
            s.menu_x = (int)pos_x_;
            s.menu_y = (int)pos_y_;
            changed_ = true;
        }
    }
    pos_x_ = std::round(std::clamp(pos_x_, 0.f, std::max(0.f, screen_w - pw)));
    pos_y_ = std::round(std::clamp(pos_y_, 0.f, std::max(0.f, screen_h - ph)));

    in_ = raw;
    in_.mx = (raw.mx - pos_x_) / k_;
    in_.my = (raw.my - pos_y_) / k_;
    over_ = in_.mx >= 0 && in_.mx < kW && in_.my >= 0 && in_.my < kH;

    /* Esc: leave the text box, else close the picker, else close the menu */
    if (raw.escape) {
        if (edit_) edit_ = 0;
        else if (picker_) picker_ = 0;
        else act.close = true;
    }

    rt_->SetTransform(D2D1::Matrix3x2F::Scale(k_, k_) * D2D1::Matrix3x2F::Translation(pos_x_, pos_y_));
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    Round(0, 0, kW, kH, 12, kPanel);
    TitleBar(raw);
    Tabs();
    Content();
    Footer(unsaved);
    Stroke(0.5f, 0.5f, kW - 0.5f, kH - 0.5f, 12, kLine);

    if (!raw.down) active_ = 0;

    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    return changed_;
}

void Menu::TitleBar(const MenuInput& raw)
{
    Round(0, 0, kW, kTitleH + 12, 12, kTitleBg);
    Fill(0, kTitleH, kW, kTitleH + 12, kPanel);
    Fill(0, kTitleH - 1, kW, kTitleH, kLine);

    Round(kPadX, kTitleH / 2 - 6, kPadX + 12, kTitleH / 2 + 6, 3.5f, accent_);
    Text(L"VALORANT ESP", kPadX + 22, 0, kW - 60, kTitleH, f_title_.Get(), kText);
    const float tw = TextWidth(L"VALORANT ESP", f_title_.Get());
    Text(L"DMA OVERLAY", kPadX + 22 + tw + 10, 1, kW - 60, kTitleH, f_section_.Get(), kFaint);

    /* close button */
    const float cl = kW - 46, ct = kTitleH / 2 - 15, cr = kW - 16, cb = kTitleH / 2 + 15;
    const bool  ch = HoverAny(cl, ct, cr, cb);
    if (ch) Round(cl, ct, cr, cb, 7, kHover);
    br_->SetColor(Col(ch ? kText : kDim));
    const float mx = (cl + cr) / 2, my = (ct + cb) / 2, d = 5;
    rt_->DrawLine(P(mx - d, my - d), P(mx + d, my + d), br_, 1.6f);
    rt_->DrawLine(P(mx - d, my + d), P(mx + d, my - d), br_, 1.6f);

    if (in_.pressed) {
        if (ch) act_->close = true;
        else if (HoverAny(0, 0, kW, kTitleH)) {
            drag_ = true;
            drag_dx_ = raw.mx - pos_x_;
            drag_dy_ = raw.my - pos_y_;
        }
    }
}

void Menu::Tabs()
{
    static const wchar_t* const names[] = { L"Visuals", L"Colours", L"Advanced", L"Info" };
    const float top = kTitleH, bot = kTitleH + kTabsH, w = (kW - 24) / 4;
    for (int i = 0; i < 4; i++) {
        const float l = 12 + i * w;
        const bool  h = HoverAny(l, top, l + w, bot);
        if (h && in_.pressed && tab_ != i) {
            tab_ = i;
            edit_ = picker_ = 0;
        }
        const uint32_t c = tab_ == i ? kText : (h ? Mix(kDim, kText, 0.6f) : kDim);
        Text(names[i], l, top, l + w, bot - 2, f_tab_.Get(), c, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    const float target = 12 + tab_ * w;
    tab_x_ = tab_x_ < 0 ? target : Approach(tab_x_, target, 18.f);
    Round(tab_x_ + w * 0.28f, bot - 3, tab_x_ + w * 0.72f, bot, 1.5f, accent_);
    Fill(0, bot, kW, bot + 1, kLine);
}

void Menu::Content()
{
    vt_ = kTitleH + kTabsH + 1;
    vb_ = kH - kFooterH;
    const float view = vb_ - vt_;
    in_view_ = over_ && in_.my >= vt_ && in_.my < vb_;

    float& sc = scroll_[tab_];
    if (in_view_ && in_.wheel != 0 && !active_) sc -= in_.wheel * 50.f;
    sc = std::clamp(sc, 0.f, std::max(0.f, content_h_[tab_] - view));

    rt_->PushAxisAlignedClip(D2D1::RectF(0, vt_, kW, vb_), D2D1_ANTIALIAS_MODE_ALIASED);
    x0_ = kPadX;
    x1_ = kW - kPadX;
    y_ = vt_ + 12 - sc;
    first_ = true;
    switch (tab_) {
    case 0:  TabVisuals();  break;
    case 1:  TabColours();  break;
    case 2:  TabAdvanced(); break;
    default: TabInfo();     break;
    }
    content_h_[tab_] = y_ + sc - vt_ + 16;
    rt_->PopAxisAlignedClip();

    /* scrollbar */
    const float total = content_h_[tab_];
    if (total > view) {
        const float th = std::max(30.f, view * view / total);
        const float ty = vt_ + (view - th) * (sc / (total - view));
        Round(kW - 9, ty + 4, kW - 5, ty + th - 4, 2, kTrack);
    }
}

void Menu::Footer(bool unsaved)
{
    Fill(0, vb_, kW, vb_ + 1, kLine);
    Text(L"F1  close menu      F2  exit", kPadX, vb_, kW * 0.6f, kH, f_small_.Get(), kFaint);
    if (unsaved) {
        const wchar_t* msg = L"Saves when the menu closes";
        Text(msg, kW * 0.45f, vb_, kW - kPadX, kH, f_small_.Get(), accent_, DWRITE_TEXT_ALIGNMENT_TRAILING);
        Circle(kW - kPadX - TextWidth(msg, f_small_.Get()) - 9, (vb_ + kH) / 2, 3.5f, accent_);
    } else
        Text(L"All changes saved", kW * 0.45f, vb_, kW - kPadX, kH, f_small_.Get(), kFaint, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

/* ---- tabs ------------------------------------------------------------------------------------ */

void Menu::TabVisuals()
{
    Settings& s = *s_;
    Section(L"ESP");
    Toggle(L"Enable ESP", s.esp_enabled);

    Section(L"BOX");
    Toggle(L"Show box", s.box);
    Toggle(L"Box outline", s.box_outline);
    SliderI(L"Box thickness", s.box_thickness, 1, 8, 1, "%.0f px");
    Toggle(L"Fit box to skeleton", s.box_from_bones);
    Slider(L"Box padding", s.bone_box_padding, 0, 0.3, 0.01, "%.0f %%", 100);

    Section(L"SKELETON");
    Toggle(L"Show skeleton", s.skeleton);
    SliderI(L"Line thickness", s.skeleton_thickness, 1, 8, 1, "%.0f px");

    Section(L"HEALTH BAR");
    Toggle(L"Show health bar", s.health_bar);
}

void Menu::TabColours()
{
    Settings& s = *s_;
    Section(L"ESP");
    ColourRow(L"Box", s.box_color);
    ColourRow(L"Box outline", s.outline_color);
    ColourRow(L"Skeleton", s.skeleton_color);
    ColourRow(L"Health bar background", s.bar_bg_color);

    Section(L"MENU");
    ColourRow(L"Accent", s.menu_accent);
    Slider(L"Menu size", s.menu_scale, 0.75, 2.0, 0.05, "%.0f %%", 100);
    Note(L"Pure black (#000000) is the colour the fuser keys out, so anything that dark is invisible.");
}

void Menu::TabAdvanced()
{
    Settings& s = *s_;
    Section(L"OVERLAY");
    Toggle(L"VSync", s.vsync);
    SliderI(L"Hide data older than", s.stale_ms, 50, 2000, 10, "%.0f ms");

    Section(L"ENEMIES");
    SliderF(L"Max plausible health", s.max_sane_health, 10, 5000, 10, "%.0f");
    SliderF(L"Assumed max health", s.assumed_max_health, 1, 1000, 1, "%.0f");
    Slider(L"Max bone distance", s.max_bone_distance, 500, 10000, 50, "%.0f cm");
    Slider(L"Min mesh distance", s.min_mesh_world_distance, 0, 5000, 50, "%.0f cm");

    Section(L"FALLBACK BOX (NO SKELETON)");
    Slider(L"Head above centre", s.box_head_above, 0, 300, 1, "%.0f cm");
    Slider(L"Feet below centre", s.box_foot_below, 0, 300, 1, "%.0f cm");
    Slider(L"Radius", s.box_radius, 5, 200, 1, "%.0f cm");

    Section(L"TIMING");
    SliderI(L"Read interval", s.tick_interval_us, 250, 20000, 250, "%.2f ms", 0.001);
    SliderI(L"Enemy re-scan", s.resolve_interval_ms, 10, 2000, 10, "%.0f ms");
    SliderI(L"Pointer chain re-walk", s.chain_interval_ms, 100, 10000, 100, "%.0f ms");

    Section(L"DMA");
    EditRow(L"Device", s.device, 120);
    Toggle(L"Auto memory map", s.memmap_auto);
    Toggle(L"MemProcFS background refresh", s.background_refresh);
    Toggle(L"Allow paged reads", s.allow_paged_reads);
    Toggle(L"FPGA register fix (experimental)", s.fpga_register_fix);
    Note(L"Device, memory map, background refresh and the register fix apply on the next reconnect.");
    y_ += 4;
    if (Button(L"Reconnect DMA", x0_, x1_, 1)) act_->reconnect = true;
    y_ += 34;
}

void Menu::TabInfo()
{
    const MenuStatus& st = *st_;
    Section(L"STATUS");
    switch (st.link) {
    case LinkState::NoDevice:       InfoRow(L"DMA", L"Not connected", kBad, true); break;
    case LinkState::WaitingForGame: InfoRow(L"DMA", L"Waiting for the game", kWarn, true); break;
    case LinkState::Loading:        InfoRow(L"DMA", L"Menu / loading screen", kWarn, true); break;
    case LinkState::InGame:         InfoRow(L"DMA", L"In game", kGood, true); break;
    case LinkState::Paused:         InfoRow(L"DMA", L"ESP is off", kDim, true); break;
    }
    InfoRow(L"Game PID", st.pid ? std::to_wstring(st.pid) : L"-", kText);
    InfoRow(L"Enemies on screen", std::to_wstring(st.enemies), kText);
    InfoRow(L"Reads per second", std::to_wstring(st.reads_per_sec), kText);
    InfoRow(L"Overlay FPS", std::to_wstring(st.fps), kText);

    Section(L"HOTKEYS");
    InfoRow(L"F1", L"Open / close this menu", kDim);
    InfoRow(L"F2", L"Exit the program", kDim);
    InfoRow(L"Esc", L"Close the menu", kDim);

    Section(L"SETTINGS");
    Note(L"Changes apply straight away and are saved to settings.json when the menu closes.");
    y_ += 4;
    const float mid = (x0_ + x1_) / 2;
    if (Button(L"Save now", x0_, mid - 5, 0)) act_->save = true;
    const bool armed = reset_armed_ && now_us_ - reset_armed_ < 3000000;
    if (Button(armed ? L"Click again to reset" : L"Reset to defaults", mid + 5, x1_, armed ? 2 : 0, L"reset")) {
        if (armed) { act_->reset = true; reset_armed_ = 0; }
        else reset_armed_ = now_us_;
    }
    y_ += 44;
    if (Button(L"Exit program", x0_, x1_, 2)) act_->exit = true;
    y_ += 34;
}

/* ---- widgets --------------------------------------------------------------------------------- */

void Menu::Section(const wchar_t* label)
{
    y_ += first_ ? 2.f : 16.f;
    first_ = false;
    Text(label, x0_, y_, x1_, y_ + 20, f_section_.Get(), kFaint);
    y_ += 24;
}

void Menu::Note(const wchar_t* text)
{
    Com<IDWriteTextLayout> lay;
    if (FAILED(dw_->CreateTextLayout(text, (UINT32)wcslen(text), f_note_.Get(), x1_ - x0_, 1000.f, lay.Put()))) return;
    DWRITE_TEXT_METRICS m = {};
    lay->GetMetrics(&m);
    br_->SetColor(Col(kFaint, alpha_));
    rt_->DrawTextLayout(P(x0_, y_ + 4), lay.Get(), br_);
    y_ += m.height + 12;
}

void Menu::RowBg(bool on)
{
    if (on) Round(x0_ - 10, y_, x1_ + 10, y_ + kRowH, 7, kCard);
}

void Menu::Toggle(const wchar_t* label, bool& v)
{
    const uint32_t id = Id(label);
    const bool hover = Hover(x0_ - 10, y_, x1_ + 10, y_ + kRowH);
    if (hover && in_.pressed) {
        v = !v;
        changed_ = true;
    }
    RowBg(hover);
    Text(label, x0_, y_, x1_ - 60, y_ + kRowH, f_body_.Get(), kText);

    float& a = Anim(id, v ? 1.f : 0.f);
    a = Approach(a, v ? 1.f : 0.f, 16.f);
    const float w = 40, h = 22, l = x1_ - w, t = y_ + (kRowH - h) / 2;
    Round(l, t, l + w, t + h, h / 2, Mix(kTrack, accent_, a));
    Circle(l + h / 2 + a * (w - h), t + h / 2, h / 2 - 3, Mix(0xC9CBD8, 0xFFFFFF, a));
    y_ += kRowH;
}

void Menu::Slider(const wchar_t* label, double& v, double lo, double hi, double step, const char* fmt, double shown_mul)
{
    const uint32_t id = Id(label);
    const float tl = x0_ + (x1_ - x0_) * 0.46f, tr = x1_ - 72, cy = y_ + kRowH / 2;
    const bool row   = Hover(x0_ - 10, y_, x1_ + 10, y_ + kRowH);
    const bool track = Hover(tl - 10, y_, tr + 10, y_ + kRowH);
    if (track && in_.pressed) active_ = id;
    if (active_ == id) {
        double nv = lo + Clamp01((in_.mx - tl) / (tr - tl)) * (hi - lo);
        if (step > 0) nv = lo + std::round((nv - lo) / step) * step;
        nv = std::clamp(nv, lo, hi);
        if (nv != v) { v = nv; changed_ = true; }
    }

    RowBg(row || active_ == id);
    Text(label, x0_, y_, tl - 14, y_ + kRowH, f_body_.Get(), kText);

    const float t  = Clamp01((float)((v - lo) / (hi - lo)));
    const float kx = tl + t * (tr - tl);
    Round(tl, cy - 2, tr, cy + 2, 2, kTrack);
    Round(tl, cy - 2, kx, cy + 2, 2, accent_);
    float& a = Anim(id, 0.f);
    a = Approach(a, (track || active_ == id) ? 1.f : 0.f, 18.f);
    Circle(kx, cy, 6.f + 2.f * a, 0xFFFFFF);
    Circle(kx, cy, 2.5f, accent_);

    Text(Fmt(fmt, v * shown_mul), tr + 10, y_, x1_, y_ + kRowH, f_body_.Get(), kDim, DWRITE_TEXT_ALIGNMENT_TRAILING);
    y_ += kRowH;
}

void Menu::SliderI(const wchar_t* label, int& v, int lo, int hi, int step, const char* fmt, double shown_mul)
{
    double d = v;
    Slider(label, d, lo, hi, step, fmt, shown_mul);
    v = (int)std::lround(d);
}

void Menu::SliderF(const wchar_t* label, float& v, float lo, float hi, float step, const char* fmt)
{
    double d = v;
    Slider(label, d, lo, hi, step, fmt);
    v = (float)d;
}

void Menu::ColourRow(const wchar_t* label, uint32_t& c)
{
    const uint32_t id = Id(label);
    const bool hover = Hover(x0_ - 10, y_, x1_ + 10, y_ + kRowH);
    if (hover && in_.pressed) {
        if (picker_ == id) {
            picker_ = 0;
        } else {
            picker_ = id;
            ph_ = 0;
            RgbToHsv(c, ph_, ps_, pv_);
            picker_rgb_ = c;
        }
        edit_ = 0;
    }
    const bool open = picker_ == id;

    RowBg(hover || open);
    Text(label, x0_, y_, x1_ - 150, y_ + kRowH, f_body_.Get(), kText);
    char hex[16];
    snprintf(hex, sizeof(hex), "#%06X", c & 0xFFFFFF);
    Text(Widen(hex), x1_ - 160, y_, x1_ - 54, y_ + kRowH, f_mono_.Get(), kDim, DWRITE_TEXT_ALIGNMENT_TRAILING);
    Round(x1_ - 44, y_ + 7, x1_, y_ + kRowH - 7, 5, c);
    Stroke(x1_ - 44, y_ + 7, x1_, y_ + kRowH - 7, 5, open ? accent_ : kLine, open ? 1.5f : 1.f);
    y_ += kRowH;

    if (open) Picker(id, c);
}

void Menu::Picker(uint32_t id, uint32_t& c)
{
    if (c != picker_rgb_) {   /* changed from outside (reset, hex box) */
        RgbToHsv(c, ph_, ps_, pv_);
        picker_rgb_ = c;
    }
    const float t = y_ + 4, b = t + kPickerH - 12;
    Round(x0_ - 10, t, x1_ + 10, b, 8, kCard);

    const float sl = x0_ + 4, st = t + 14, sr = sl + 190, sb = b - 14;   /* saturation / value square */
    const float hl = sr + 14, hr = hl + 16;                              /* hue bar */
    const uint32_t id_sv = id + 1, id_hue = id + 2, id_hex = id + 3;

    if (in_.pressed && Hover(sl, st, sr, sb))         active_ = id_sv;
    if (in_.pressed && Hover(hl - 3, st, hr + 3, sb)) active_ = id_hue;
    if (active_ == id_sv) {
        ps_ = Clamp01((in_.mx - sl) / (sr - sl));
        pv_ = 1.f - Clamp01((in_.my - st) / (sb - st));
    }
    if (active_ == id_hue)
        ph_ = std::min(0.9999f, Clamp01((in_.my - st) / (sb - st)));
    if (active_ == id_sv || active_ == id_hue) {
        const uint32_t nc = HsvToRgb(ph_, ps_, pv_);
        if (nc != c) { c = nc; changed_ = true; }
        picker_rgb_ = c;
    }

    /* the square: hue, then white fading right-to-left, then black fading in towards the bottom */
    Round(sl, st, sr, sb, 4, HsvToRgb(ph_, 1, 1));
    auto gradient = [&](D2D1_POINT_2F p0, D2D1_POINT_2F p1, const D2D1_GRADIENT_STOP* stops, UINT32 n, float l, float tp, float r, float bt, float rad) {
        Com<ID2D1GradientStopCollection> coll;
        Com<ID2D1LinearGradientBrush> lg;
        if (FAILED(rt_->CreateGradientStopCollection(stops, n, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, coll.Put()))) return;
        if (FAILED(rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1),
                                                  D2D1::BrushProperties(alpha_), coll.Get(), lg.Put()))) return;
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, tp, r, bt), rad, rad), lg.Get());
    };
    const D2D1_GRADIENT_STOP white[2] = { { 0.f, D2D1::ColorF(1, 1, 1, 1) }, { 1.f, D2D1::ColorF(1, 1, 1, 0) } };
    const D2D1_GRADIENT_STOP black[2] = { { 0.f, D2D1::ColorF(0, 0, 0, 0) }, { 1.f, D2D1::ColorF(0, 0, 0, 1) } };
    gradient(P(sl, st), P(sr, st), white, 2, sl, st, sr, sb, 4);
    gradient(P(sl, st), P(sl, sb), black, 2, sl, st, sr, sb, 4);
    Stroke(sl, st, sr, sb, 4, kLine);

    const float cx = sl + ps_ * (sr - sl), cyy = st + (1 - pv_) * (sb - st);
    br_->SetColor(Col(0xFFFFFF, alpha_));
    rt_->DrawEllipse(D2D1::Ellipse(P(cx, cyy), 6, 6), br_, 2.f);
    br_->SetColor(Col(0x303030, alpha_));
    rt_->DrawEllipse(D2D1::Ellipse(P(cx, cyy), 8, 8), br_, 1.f);

    /* hue bar */
    D2D1_GRADIENT_STOP hue[7];
    for (int i = 0; i < 7; i++) hue[i] = { i / 6.f, Col(HsvToRgb(i / 6.f, 1, 1)) };
    gradient(P(hl, st), P(hl, sb), hue, 7, hl, st, hr, sb, 4);
    const float hy = st + ph_ * (sb - st);
    Round(hl - 3, hy - 3, hr + 3, hy + 3, 2, 0xFFFFFF);
    Stroke(hl - 3, hy - 3, hr + 3, hy + 3, 2, 0x303030);

    /* right column: hex box, presets, warning */
    const float rl = hr + 18, rr = x1_;
    Text(L"HEX", rl, st - 2, rr, st + 14, f_section_.Get(), kFaint);
    char hex[8];
    snprintf(hex, sizeof(hex), "%06X", c & 0xFFFFFF);
    std::string hs = hex;
    if (EditBox(id_hex, rl, st + 18, rr, st + 48, hs, 6, true)) {
        const uint32_t nc = (uint32_t)strtoul(hs.c_str(), nullptr, 16);
        if (nc != c) { c = nc; changed_ = true; }
    }

    Text(L"PRESETS", rl, st + 58, rr, st + 74, f_section_.Get(), kFaint);
    const float sw = 24, gap = (rr - rl - 4 * sw) / 3;
    for (int i = 0; i < 8; i++) {
        const float pl = rl + (i % 4) * (sw + gap), pt = st + 80 + (i / 4) * (sw + 8);
        const bool  h  = Hover(pl, pt, pl + sw, pt + sw);
        Round(pl, pt, pl + sw, pt + sw, 5, kPresets[i]);
        Stroke(pl, pt, pl + sw, pt + sw, 5, (c == kPresets[i]) ? 0xFFFFFF : (h ? kDim : kLine), (c == kPresets[i]) ? 1.5f : 1.f);
        if (h && in_.pressed && c != kPresets[i]) { c = kPresets[i]; changed_ = true; }
    }

    if (std::max({ (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF }) < 0x30)
        Text(L"Too dark - may be keyed out", rl, sb - 18, rr + 6, sb, f_small_.Get(), kWarn);

    y_ = b + 8;
}

void Menu::EditRow(const wchar_t* label, std::string& value, size_t max_len)
{
    Text(label, x0_, y_, x1_, y_ + kRowH, f_body_.Get(), kText);
    if (EditBox(Id(label), x0_ + (x1_ - x0_) * 0.36f, y_ + 3, x1_, y_ + kRowH - 3, value, max_len, false))
        changed_ = true;
    y_ += kRowH;
}

/*
 *  Single-line text box. Clicking it selects everything (typing replaces it); the value is
 *  written back on every edit (hex boxes only once all 6 digits are there), so leaving the box
 *  never needs a separate "commit". Returns true when `value` was changed.
 */
bool Menu::EditBox(uint32_t id, float l, float t, float r, float b, std::string& value, size_t max_len, bool hex)
{
    const bool hover = Hover(l, t, r, b);
    if (hover) ibeam_ = true;
    if (in_.pressed) {
        if (hover && edit_ != id) {
            edit_ = id;
            edit_buf_ = Widen(value);
            edit_caret_ = edit_buf_.size();
            edit_all_ = true;
            blink_t0_ = now_us_;
        } else if (!hover && edit_ == id) {
            edit_ = 0;
        }
    }
    const bool focused = edit_ == id;

    bool modified = false;
    if (focused) {
        auto accept = [&](wchar_t ch) { return hex ? iswxdigit(ch) != 0 : (ch >= 0x20 && ch < 0x7F); };
        auto clear_all = [&] { edit_buf_.clear(); edit_caret_ = 0; edit_all_ = false; };
        auto insert = [&](const std::wstring& text) {
            for (wchar_t ch : text) {
                if (!accept(ch)) continue;
                if (edit_all_) clear_all();
                if (edit_buf_.size() >= max_len) break;
                edit_buf_.insert(edit_caret_++, 1, hex ? (wchar_t)towupper(ch) : ch);
                modified = true;
            }
        };
        if (in_.paste) insert(ClipboardText());
        insert(in_.chars);
        if (in_.back) {
            if (edit_all_) clear_all();
            else if (edit_caret_ > 0) edit_buf_.erase(--edit_caret_, 1);
            modified = true;
        }
        if (in_.del) {
            if (edit_all_) clear_all();
            else if (edit_caret_ < edit_buf_.size()) edit_buf_.erase(edit_caret_, 1);
            modified = true;
        }
        if (in_.left)  { edit_all_ = false; if (edit_caret_ > 0) edit_caret_--; }
        if (in_.right) { edit_all_ = false; if (edit_caret_ < edit_buf_.size()) edit_caret_++; }
        if (in_.home)  { edit_all_ = false; edit_caret_ = 0; }
        if (in_.end)   { edit_all_ = false; edit_caret_ = edit_buf_.size(); }
        if (in_.enter) edit_ = 0;
        if (modified || in_.left || in_.right || in_.home || in_.end) blink_t0_ = now_us_;
    }

    bool committed = false;
    if (modified) {
        std::string n;   /* ASCII only, see accept() */
        for (wchar_t ch : edit_buf_) n += (char)ch;
        if ((!hex || n.size() == 6) && n != value) {
            value = n;
            committed = true;
        }
    }

    Round(l, t, r, b, 6, kField);
    Stroke(l + 0.5f, t + 0.5f, r - 0.5f, b - 0.5f, 6, focused ? accent_ : (hover ? 0x50516A : kLine), focused ? 1.5f : 1.f);

    const std::wstring prefix = hex ? L"#" : L"";
    const std::wstring shown = prefix + (focused ? edit_buf_ : Widen(value));
    const float tx = l + 10;
    rt_->PushAxisAlignedClip(D2D1::RectF(l + 2, t, r - 2, b), D2D1_ANTIALIAS_MODE_ALIASED);
    if (focused && edit_all_ && !edit_buf_.empty()) {
        const float pw = TextWidth(prefix, f_mono_.Get()), w = TextWidth(shown, f_mono_.Get());
        Round(tx + pw - 1, t + 6, tx + w + 1, b - 6, 3, accent_, 0.35f);
    }
    Text(shown, tx, t, r + 400, b, f_mono_.Get(), focused ? kText : kDim);
    if (focused && ((now_us_ - blink_t0_) / 530000) % 2 == 0) {
        const float cx = tx + TextWidth(prefix + edit_buf_.substr(0, edit_caret_), f_mono_.Get());
        Fill(cx, t + 7, cx + 1.5f, b - 7, kText);
    }
    rt_->PopAxisAlignedClip();
    return committed;
}

/* style: 0 normal, 1 accent, 2 danger. Clicks on release, like a normal button. */
bool Menu::Button(const wchar_t* label, float l, float r, int style, const wchar_t* key)
{
    const uint32_t id = Id(key ? key : label);
    const float t = y_, b = y_ + 34;
    const bool hover = Hover(l, t, r, b);
    if (hover && in_.pressed) active_ = id;
    const bool clicked = active_ == id && in_.released && hover;

    float& a = Anim(id, 0.f);
    a = Approach(a, hover ? 1.f : 0.f, 16.f);
    const uint32_t base = style == 1 ? accent_ : style == 2 ? 0x55283A : kHover;
    const uint32_t lit  = style == 1 ? Mix(accent_, 0xFFFFFF, 0.18f) : style == 2 ? 0xC2414F : 0x434456;
    uint32_t c = Mix(base, lit, a);
    if (active_ == id && in_.down) c = Mix(c, kPanel, 0.25f);
    Round(l, t, r, b, 7, c);
    Text(label, l, t, r, b, f_button_.Get(), kText, DWRITE_TEXT_ALIGNMENT_CENTER);
    return clicked;
}

void Menu::InfoRow(const wchar_t* label, std::wstring_view value, uint32_t colour, bool dot)
{
    Text(label, x0_, y_, x1_, y_ + 30, f_body_.Get(), kDim);
    Text(value, x0_, y_, x1_, y_ + 30, f_body_.Get(), colour, DWRITE_TEXT_ALIGNMENT_TRAILING);
    if (dot) Circle(x1_ - TextWidth(value, f_body_.Get()) - 12, y_ + 15, 4, colour);
    y_ += 30;
}

/* ---- toast ----------------------------------------------------------------------------------- */

void Menu::DrawToast(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush, const Settings& s,
                     int screen_w, float scale, float seconds_left)
{
    if (!ok_) return;
    rt_ = dc; br_ = brush;
    alpha_ = Clamp01(seconds_left / 0.6f);   /* fades out over the last 0.6 s */
    const float k = std::clamp(scale, 0.5f, 4.f);

    const std::wstring msg = L"Valorant ESP is running     F1  menu     F2  exit";
    const float w = TextWidth(msg, f_body_.Get()) + 58, h = 40;
    rt_->SetTransform(D2D1::Matrix3x2F::Scale(k, k) *
                      D2D1::Matrix3x2F::Translation(std::round((screen_w - w * k) / 2), std::round(40 * k)));
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    Round(0, 0, w, h, h / 2, kTitleBg);
    Stroke(0.5f, 0.5f, w - 0.5f, h - 0.5f, h / 2, kLine);
    Circle(24, h / 2, 4.5f, s.menu_accent);
    Text(msg, 38, 0, w, h, f_body_.Get(), kText);

    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    alpha_ = 1.f;
}

/* ---- helpers --------------------------------------------------------------------------------- */

uint32_t Menu::Id(const wchar_t* s) const
{
    uint32_t h = 2166136261u ^ ((uint32_t)tab_ * 0x9E3779B9u);
    for (; *s; s++) { h ^= (uint32_t)*s; h *= 16777619u; }
    return (h & ~7u) | 8u;   /* never 0, and id+1..+3 stay free for a widget's parts */
}

bool Menu::Hover(float l, float t, float r, float b) const
{
    return in_view_ && !drag_ && in_.mx >= l && in_.mx < r && in_.my >= t && in_.my < b;
}

bool Menu::HoverAny(float l, float t, float r, float b) const
{
    return over_ && !drag_ && in_.mx >= l && in_.mx < r && in_.my >= t && in_.my < b;
}

float& Menu::Anim(uint32_t id, float init)
{
    auto it = anim_.find(id);
    if (it == anim_.end()) it = anim_.emplace(id, init).first;
    return it->second;
}

float Menu::Approach(float cur, float target, float speed) const
{
    return cur + (target - cur) * std::min(1.f, dt_ * speed);
}

void Menu::Fill(float l, float t, float r, float b, uint32_t c, float a)
{
    br_->SetColor(Col(c, a * alpha_));
    rt_->FillRectangle(D2D1::RectF(l, t, r, b), br_);
}

void Menu::Round(float l, float t, float r, float b, float rad, uint32_t c, float a)
{
    if (r <= l || b <= t) return;
    br_->SetColor(Col(c, a * alpha_));
    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, t, r, b), rad, rad), br_);
}

void Menu::Stroke(float l, float t, float r, float b, float rad, uint32_t c, float w)
{
    br_->SetColor(Col(c, alpha_));
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, t, r, b), rad, rad), br_, w);
}

void Menu::Circle(float x, float y, float rad, uint32_t c, float a)
{
    br_->SetColor(Col(c, a * alpha_));
    rt_->FillEllipse(D2D1::Ellipse(P(x, y), rad, rad), br_);
}

void Menu::Text(std::wstring_view s, float l, float t, float r, float b, IDWriteTextFormat* f, uint32_t c,
                DWRITE_TEXT_ALIGNMENT al, float a)
{
    f->SetTextAlignment(al);
    br_->SetColor(Col(c, a * alpha_));
    rt_->DrawText(s.data(), (UINT32)s.size(), f, D2D1::RectF(l, t, r, b), br_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float Menu::TextWidth(std::wstring_view s, IDWriteTextFormat* f) const
{
    Com<IDWriteTextLayout> lay;
    if (s.empty() || FAILED(dw_->CreateTextLayout(s.data(), (UINT32)s.size(), f, 10000.f, 100.f, lay.Put()))) return 0.f;
    DWRITE_TEXT_METRICS m = {};
    lay->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}
