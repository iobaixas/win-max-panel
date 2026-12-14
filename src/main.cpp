// WinMax Panel: TDP, fan, power mode, refresh rate, volume, brightness and keyboard lock
// for the GPD Win Max 2 (2025). Side panel controllable by mouse, touch, keyboard and controller.
#include "common.h"
#include "controller.h"
#include "sysctl.h"
#include "config.h"
#include "lid.h"
#include "kbfilter.h"
#include "gamepad.h"
#include <shellapi.h>
#include <windowsx.h>
#include <powerbase.h>
#include <powersetting.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <powrprof.h>
#include <vector>
#include <string>
#include <cmath>
#include <algorithm>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

// ---------------------------------------------------------------- constants
static const wchar_t* kClass = L"WinMaxPanelWnd";
enum : UINT { WM_APP_TRAY = WM_APP + 1, WM_APP_PAD, WM_APP_BRIGHT, WM_APP_POWERMODE, WM_APP_EXIT, WM_APP_LID, WM_APP_LIDQUERY };
enum { HOTKEY_ID = 1, TIMER_READ = 1, TIMER_LID = 2, TIMER_TRAY = 3 };
enum { ID_TRAY_OPEN = 100, ID_TRAY_AUTOSTART, ID_TRAY_EDITCFG, ID_TRAY_RELOAD, ID_TRAY_EXIT };

static const float W = 380.0f;     // panel width in DIPs
static const float PAD = 16.0f;

enum ItemId { IT_TDP = 0, IT_POWER, IT_RATE, IT_FAN, IT_KB, IT_CPU, IT_VOL, IT_BRI, IT_FOLDER, IT_COUNT };   // IT_FOLDER: mouse only (not in kRows)
static const std::vector<std::vector<int>> kRows = { { IT_TDP, IT_POWER, IT_RATE }, { IT_FAN, IT_KB, IT_CPU }, { IT_VOL }, { IT_BRI } };

static const wchar_t* kPresetNames[4] = { L"Low", L"Medium", L"High", L"Full" };
static const wchar_t* kFanNames[3] = { L"Builtin", L"Quiet", L"Balance" };
static const wchar_t* kPowerNames[3] = { L"Efficiency", L"Balanced", L"Performance" };
static const int kCpuMhz[3] = { 0, 3500, 2500 };
static const wchar_t* kCpuNames[3] = { L"Off", L"3.5 GHz", L"2.5 GHz" };

// ---------------------------------------------------------------- state
struct App {
    HWND hwnd = nullptr;
    Controller ctl;
    LidGuard lid;
    KeyboardFilter kbf;         // keyboard lock
    LidStatus lidSt;            // last status shown in the panel
    bool lidEnabled = true;     // [LidClosed] Enabled
    HPOWERNOTIFY lidNotify = nullptr;
    Gamepad pad;
    BrightnessWorker bright;
    NOTIFYICONDATAW nid{};
    UINT taskbarCreated = 0;
    HPOWERNOTIFY pn[3] = {};
    HANDLE effModeReg = nullptr;

    int tdp[4];
    int tdpIdx = 1;
    int fan = 0;
    int powerMode = -1;
    std::wstring dispDev;
    std::vector<int> rates;
    int rate = 0;
    bool kbLocked = false;
    int cpuIdx = 0;
    int volume = -1;
    int brightness = -1;
    Readings rd;

    bool visible = false;
    DWORD shownAt = 0;
    int focus = IT_TDP;
    bool showFocus = false;
    int hover = -1;
    int drag = -1;
    UINT dpi = 96;
    std::wstring comboText = L"View+Menu";   // controller combo that opens the panel

    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    ID2D1RenderTarget* rt = nullptr;      // what Paint draws on
    ID2D1HwndRenderTarget* hrt = nullptr; // window target (rt points to it)
    float renderH = 0;                    // fixed height when rendering to a file
    ID2D1SolidColorBrush* br = nullptr;
    IDWriteTextFormat *fTitle = nullptr, *fBody = nullptr, *fSmall = nullptr, *fBig = nullptr, *fIcon = nullptr;
    D2D1_RECT_F rc[IT_COUNT]{};
};
static App g;
static Controller* g_ctlForCrash = nullptr;

// ---------------------------------------------------------------- helpers
static D2D1_COLOR_F Hex(UINT rgb, float a = 1.0f) {
    return D2D1::ColorF(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, a);
}
static const UINT C_BG = 0x14161A, C_CARD = 0x1D2026, C_CARD_HOVER = 0x252932, C_BORDER = 0x2C3038,
                  C_ACCENT = 0x3D8AE0, C_ACCENT_BG = 0x16324F, C_TEXT = 0xE8EAEE, C_MUTED = 0x8D93A0,
                  C_ACCENT_TEXT = 0x9CC7F5, C_WARN = 0xE0A03D, C_GOOD = 0x3FB950, C_BAD = 0xE5534B;

static float Dip(int px) { return px * 96.0f / g.dpi; }
static int Px(float dip) { return (int)lroundf(dip * g.dpi / 96.0f); }

static void SaveSettings() {
    RegSetDword(L"TdpPreset", g.tdpIdx);
    RegSetDword(L"FanMode", g.fan);
    RegSetDword(L"CpuLimit", g.cpuIdx);
}

static ULONGLONG g_cfgStamp = 0;

// Reads config.ini (TDP watts and fan curves). Called at start, when the panel opens and from the tray.
static void ReloadConfig(bool force, bool started) {
    ULONGLONG st = ConfigStamp();
    if (!force && st == g_cfgStamp && st) return;
    std::wstring problems;
    Config c = LoadConfig(problems);
    g_cfgStamp = ConfigStamp();
    int oldW = g.tdp[g.tdpIdx];
    for (int i = 0; i < 4; i++) g.tdp[i] = c.tdp[i];
    Log("Settings: TDP %d/%d/%d/%d W, %zu-point Quiet and %zu-point Balance curves",
        c.tdp[0], c.tdp[1], c.tdp[2], c.tdp[3], c.quiet.size(), c.balance.size());
    if (!problems.empty()) Log("Settings problems: %ls", problems.c_str());
    g.pad.SetCombo(c.pad);
    if (c.pad.text != g.comboText && started) {
        g.comboText = c.pad.text;
        swprintf(g.nid.szTip, 128, L"WinMax Panel (hold %s on the controller)", g.comboText.c_str());
        g.nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    }
    g.comboText = c.pad.text;
    Log("Open panel: hold %ls for %d ms", c.pad.text.c_str(), c.pad.holdMs);
    if (!started) return;
    g.ctl.SetCurves(c.quiet, c.balance);
    g.lid.SetConfig(c.lid);
    g.lidEnabled = c.lid.enabled;
    if (g.tdp[g.tdpIdx] != oldW) g.ctl.SetTdp(g.tdp[g.tdpIdx]);
    if (!problems.empty()) {
        g.nid.uFlags = NIF_INFO;
        wcscpy_s(g.nid.szInfoTitle, L"WinMax Panel settings");
        wcsncpy_s(g.nid.szInfo, problems.c_str(), _TRUNCATE);
        g.nid.dwInfoFlags = NIIF_WARNING;
        Shell_NotifyIconW(NIM_MODIFY, &g.nid);
    }
}

static void LoadSettings() {
    ReloadConfig(true, false);
    if (RegHasValue(L"TdpPreset")) {
        g.tdpIdx = std::clamp((int)RegGetDword(L"TdpPreset", 1), 0, 3);
    } else {
        // First run: pick the preset closest to what the old GPD tool used.
        DWORD old = 0, sz = sizeof(old);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\GPDTool", L"TDP_Watts", RRF_RT_REG_DWORD, nullptr, &old, &sz) == ERROR_SUCCESS) {
            int best = 0;
            for (int i = 1; i < 4; i++) if (abs(g.tdp[i] - (int)old) < abs(g.tdp[best] - (int)old)) best = i;
            g.tdpIdx = best;
        }
    }
    g.fan = std::clamp((int)RegGetDword(L"FanMode", 0), 0, 2);
    g.cpuIdx = std::clamp((int)RegGetDword(L"CpuLimit", 0), 0, 2);
}

// ---------------------------------------------------------------- system state
static void RefreshDisplay() {
    g.dispDev = TargetDisplay(g.hwnd);
    g.rates = DisplayRates(g.dispDev, g.rate);
}

static void RefreshSystem() {
    g.powerMode = GetPowerMode();
    g.volume = GetVolumePercent();
    g.kbLocked = g.kbf.Locked();
    RefreshDisplay();
    g.bright.RequestRead();
    g.rd = g.ctl.Get();
}

// ---------------------------------------------------------------- rendering
static void CreateTextFormats() {
    auto mk = [](const wchar_t* fam, float size, DWRITE_FONT_WEIGHT w) {
        IDWriteTextFormat* f = nullptr;
        g.dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
        if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return f;
    };
    g.fTitle = mk(L"Segoe UI", 16, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g.fBody = mk(L"Segoe UI", 13, DWRITE_FONT_WEIGHT_NORMAL);
    g.fSmall = mk(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL);
    g.fBig = mk(L"Segoe UI", 16, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    // Segoe MDL2 Assets ships with Windows 10 and 11
    g.fIcon = mk(L"Segoe MDL2 Assets", 18, DWRITE_FONT_WEIGHT_NORMAL);
}

static void DiscardRT() {
    if (g.br) { g.br->Release(); g.br = nullptr; }
    if (g.rt) { g.rt->Release(); g.rt = nullptr; g.hrt = nullptr; }
}

static bool EnsureRT() {
    if (g.rt) return true;
    RECT r; GetClientRect(g.hwnd, &r);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = props.dpiY = (float)g.dpi;
    if (FAILED(g.d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g.hwnd, D2D1::SizeU(r.right, r.bottom)), &g.hrt))) return false;
    g.rt = g.hrt;
    g.rt->CreateSolidColorBrush(Hex(C_TEXT), &g.br);
    return true;
}

static void Fill(const D2D1_RECT_F& r, UINT c, float radius = 10, float a = 1) {
    g.br->SetColor(Hex(c, a));
    g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g.br);
}
static void Stroke(const D2D1_RECT_F& r, UINT c, float w, float radius = 10) {
    g.br->SetColor(Hex(c));
    g.rt->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g.br, w);
}
static void Text(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, UINT c,
                 DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT pa = DWRITE_PARAGRAPH_ALIGNMENT_NEAR) {
    if (!f) return;
    f->SetTextAlignment(ta);
    f->SetParagraphAlignment(pa);
    g.br->SetColor(Hex(c));
    g.rt->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, g.br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static D2D1_RECT_F R(float l, float t, float w, float h) { return D2D1::RectF(l, t, l + w, t + h); }

static void Layout() {
    float x = PAD, y = 114, inner = W - 2 * PAD;
    float tw = (inner - 2 * 8) / 3, th = 74;
    int tiles[6] = { IT_TDP, IT_POWER, IT_RATE, IT_FAN, IT_KB, IT_CPU };
    for (int i = 0; i < 6; i++) g.rc[tiles[i]] = R(x + (i % 3) * (tw + 8), y + (i / 3) * (th + 8), tw, th);
    y += 2 * (th + 8) + 6;
    g.rc[IT_VOL] = R(x, y, inner, 56);
    g.rc[IT_BRI] = R(x, y + 64, inner, 56);
}

static std::wstring Fmt(const wchar_t* f, double v) { wchar_t b[64]; swprintf(b, 64, f, v); return b; }

static std::wstring ItemValue(int id) {
    switch (id) {
    case IT_TDP:   return g.rd.smuOk ? std::wstring(kPresetNames[g.tdpIdx]) + Fmt(L" \u00B7 %.0f W", g.tdp[g.tdpIdx]) : L"Unavailable";
    case IT_POWER: return g.powerMode < 0 ? L"Unavailable" : kPowerNames[g.powerMode];
    case IT_RATE:  return g.rate ? Fmt(L"%.0f Hz", g.rate) : L"Unavailable";
    case IT_FAN:   return g.rd.fanFailsafe ? L"Failsafe: builtin" : kFanNames[g.fan];
    case IT_KB:    return g.kbLocked ? L"Locked" : L"Unlocked";
    case IT_CPU:   return kCpuNames[g.cpuIdx];
    }
    return L"";
}
static bool ItemOn(int id) {
    // Blue = an on/off feature is on. TDP, power mode and refresh rate are choices, never highlighted.
    switch (id) {
    case IT_FAN:   return g.fan != 0;
    case IT_KB:    return g.kbLocked;
    case IT_CPU:   return g.cpuIdx != 0;
    }
    return false;
}

static void Paint() {
    if (!EnsureRT()) return;
    Layout();
    g.rt->BeginDraw();
    g.rt->Clear(Hex(C_BG));
    float inner = W - 2 * PAD;

    // Header
    SYSTEM_POWER_STATUS ps{};
    GetSystemPowerStatus(&ps);
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t hdr[64];
    if (ps.BatteryLifePercent <= 100)
        swprintf(hdr, 64, L"%s%d%%  ·  %02d:%02d", ps.ACLineStatus == 1 ? L"⚡ " : L"", ps.BatteryLifePercent, st.wHour, st.wMinute);
    else swprintf(hdr, 64, L"%02d:%02d", st.wHour, st.wMinute);
    Text(L"Quick settings", g.fTitle, R(PAD, 16, 200, 24), C_TEXT);
    Text(hdr, g.fBody, R(PAD, 18, inner, 22), C_MUTED, DWRITE_TEXT_ALIGNMENT_TRAILING);

    // Live readings
    const Readings& r = g.rd;
    std::wstring stats[4][2] = {
        { r.havePm ? Fmt(L"%.1fW", r.powerW) : L"–", L"power" },
        { r.haveTemp ? Fmt(L"%.0f°C", r.tempC) : L"–", L"CPU" },
        { r.haveRpm ? Fmt(L"%.0f", r.rpm) : L"–", r.fanPercent >= 0 ? Fmt(L"rpm · %.0f%%", r.fanPercent) : L"fan rpm" },
        { g.rate ? Fmt(L"%.0fHz", g.rate) : L"–", L"display" },
    };
    float sw = (inner - 3 * 6) / 4;
    for (int i = 0; i < 4; i++) {
        D2D1_RECT_F b = R(PAD + i * (sw + 6), 50, sw, 48);
        Fill(b, C_CARD, 8);
        Text(stats[i][0], g.fBig, R(b.left + 9, b.top + 5, sw - 12, 22), C_TEXT);
        Text(stats[i][1], g.fSmall, R(b.left + 9, b.top + 27, sw - 12, 16), C_MUTED);
    }

    // Tiles
    struct TileDef { int id; const wchar_t* icon; const wchar_t* title; };
    TileDef tiles[6] = {
        { IT_TDP, L"\uEC4A", L"TDP Limiter" },
        { IT_POWER, L"", L"Power mode" },
        { IT_RATE, L"", L"Refresh rate" },
        { IT_FAN, L"", L"Fan" },
        { IT_KB, L"", L"Keyboard" },
        { IT_CPU, L"", L"CPU limit" },
    };
    for (auto& t : tiles) {
        bool on = ItemOn(t.id);
        D2D1_RECT_F b = g.rc[t.id];
        Fill(b, on ? C_ACCENT_BG : (g.hover == t.id ? C_CARD_HOVER : C_CARD), 10);
        Stroke(b, on ? C_ACCENT : C_BORDER, 1, 10);
        Text(t.icon, g.fIcon, R(b.left + 10, b.top + 9, 24, 22), on ? C_ACCENT_TEXT : C_TEXT);
        Text(t.title, g.fBody, R(b.left + 10, b.top + 34, b.right - b.left - 14, 18), C_TEXT);
        Text(ItemValue(t.id), g.fSmall, R(b.left + 10, b.top + 52, b.right - b.left - 14, 16),
             (t.id == IT_FAN && g.rd.fanFailsafe) || (t.id == IT_TDP && !g.rd.smuOk) ? C_WARN : (on ? C_ACCENT_TEXT : C_MUTED));
    }

    // Sliders
    auto slider = [&](int id, const wchar_t* icon, const wchar_t* label, int v) {
        D2D1_RECT_F b = g.rc[id];
        Fill(b, g.hover == id || g.drag == id ? C_CARD_HOVER : C_CARD, 10);
        Text(icon, g.fIcon, R(b.left + 10, b.top + 7, 24, 22), C_TEXT);
        Text(label, g.fBody, R(b.left + 38, b.top + 9, 150, 18), C_TEXT);
        Text(v < 0 ? L"n/a" : Fmt(L"%.0f", v), g.fBody, R(b.right - 70, b.top + 9, 58, 18), C_TEXT, DWRITE_TEXT_ALIGNMENT_TRAILING);
        D2D1_RECT_F track = R(b.left + 12, b.top + 36, b.right - b.left - 24, 6);
        Fill(track, C_BORDER, 3);
        if (v >= 0) {
            float w = (track.right - track.left) * v / 100.0f;
            Fill(R(track.left, track.top, w, 6), C_ACCENT, 3);
            g.br->SetColor(Hex(0xFFFFFF));
            g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(track.left + w, track.top + 3), 8, 8), g.br);
        }
    };
    slider(IT_VOL, L"", L"Volume", g.volume);
    slider(IT_BRI, L"", L"Brightness", g.brightness);

    // Focus ring (controller / keyboard navigation)
    if (g.showFocus) Stroke(g.rc[g.focus], 0xF0F2F5, 2, 10);

    // Footer
    RECT cr{}; if (g.hwnd) GetClientRect(g.hwnd, &cr);
    float H = g.renderH > 0 ? g.renderH : Dip(cr.bottom);
    std::wstring status;
    if (!r.hwOk) status = L"Hardware access unavailable (PawnIO). See log.";
    else if (!r.lastTdpOk) status = L"Last TDP write failed. See log.";
    if (!status.empty()) Text(status, g.fSmall, R(PAD, H - 78, inner, 16), C_WARN);

    // Lid: green dot = open (touch input on), red = closed (touch input off), gray = unknown
    {
        const LidStatus& l = g.lidSt;
        UINT dot = C_MUTED;
        std::wstring label = L"Lid state unknown";
        if (l.state == LidState::Open) {
            dot = C_GOOD;
            label = l.devicesOff ? L"Lid open \u00B7 turning touch input back on" : L"Lid open \u00B7 touch input on";
        } else if (l.state == LidState::Closed) {
            dot = C_BAD;
            if (!g.lidEnabled) label = L"Lid closed \u00B7 touch control off in settings";
            else if (l.devicesOff) label = L"Lid closed \u00B7 touch input off (" + std::to_wstring(l.devicesOff) + (l.devicesOff == 1 ? L" device)" : L" devices)");
            else label = L"Lid closed \u00B7 no touch devices to turn off";
        }
        if (!l.lastOk) label += L" \u00B7 error, see log";
        Fill(R(PAD + 1, H - 50, 9, 9), dot, 4.5f);
        Text(label, g.fSmall, R(PAD + 18, H - 54, inner - 18, 16), l.lastOk ? C_TEXT : C_WARN);
    }
    Text(L"Ⓐ Select   Ⓑ Close   Right stick: TDP / volume", g.fSmall, R(PAD, H - 30, inner, 16), C_MUTED);
    // Settings folder link (mouse only: not in kRows)
    const float lw = 84;
    g.rc[IT_FOLDER] = R(W - PAD - lw, H - 33, lw, 22);
    Text(L"Settings folder", g.fSmall, R(W - PAD - lw, H - 30, lw, 16),
         g.hover == IT_FOLDER ? C_TEXT : C_ACCENT_TEXT, DWRITE_TEXT_ALIGNMENT_TRAILING);

    if (g.rt->EndDraw() == D2DERR_RECREATE_TARGET) DiscardRT();
}

// ---------------------------------------------------------------- actions
static void ShowPanel();
static void HidePanel();

static void SetTdpIdx(int i) {
    i = std::clamp(i, 0, 3);
    if (i == g.tdpIdx) return;
    g.tdpIdx = i;
    g.ctl.SetTdp(g.tdp[i]);
    SaveSettings();
}

static void Activate(int id) {
    switch (id) {
    case IT_FOLDER: {
        // config.ini and log.txt live here
        std::wstring dir = AppDataDir();
        HidePanel();
        ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"\"" + dir + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        return;
    }
    case IT_TDP: SetTdpIdx((g.tdpIdx + 1) % 4); break;
    case IT_POWER: {
        int next = g.powerMode < 0 ? 1 : (g.powerMode + 1) % 3;
        if (SetPowerMode(next)) g.powerMode = next;
        g.ctl.OnPowerEvent();
        break;
    }
    case IT_RATE: {
        RefreshDisplay();
        if (g.rates.size() > 1) {
            auto it = std::find(g.rates.begin(), g.rates.end(), g.rate);
            int next = (it == g.rates.end() || it + 1 == g.rates.end()) ? g.rates.front() : *(it + 1);
            if (SetDisplayRate(g.dispDev, next)) g.rate = next;
        }
        break;
    }
    case IT_FAN:
        g.fan = (g.fan + 1) % 3;
        g.ctl.SetFan((FanMode)g.fan);
        SaveSettings();
        break;
    case IT_KB:
        if (g.kbf.Locked()) g.kbf.Unlock();
        else if (!g.kbf.Lock()) MessageBeep(MB_ICONWARNING);
        g.kbLocked = g.kbf.Locked();
        break;
    case IT_CPU:
        g.cpuIdx = (g.cpuIdx + 1) % 3;
        ApplyCpuLimit(kCpuMhz[g.cpuIdx]);
        SaveSettings();
        break;
    }
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

static void SliderSet(int id, int v) {
    v = std::clamp(v, 0, 100);
    if (id == IT_VOL) { g.volume = v; SetVolumePercent(v); }
    else if (id == IT_BRI) { g.brightness = v; g.bright.Set(v); }
    InvalidateRect(g.hwnd, nullptr, FALSE);
}
static void SliderStep(int id, int d) {
    int cur = id == IT_VOL ? g.volume : g.brightness;
    if (cur < 0) return;
    SliderSet(id, cur + d);
}

static void FindFocus(int& row, int& col) {
    for (int r = 0; r < (int)kRows.size(); r++)
        for (int c = 0; c < (int)kRows[r].size(); c++)
            if (kRows[r][c] == g.focus) { row = r; col = c; return; }
    row = 0; col = 0;
}

static void Navigate(int dx, int dy) {
    g.showFocus = true;
    int row, col; FindFocus(row, col);
    if (dy) {
        float frac = kRows[row].size() > 1 ? (float)col / (kRows[row].size() - 1) : 0.0f;
        row = std::clamp(row + dy, 0, (int)kRows.size() - 1);
        col = kRows[row].size() > 1 ? (int)lroundf(frac * (kRows[row].size() - 1)) : 0;
        g.focus = kRows[row][col];
    } else if (dx) {
        if (g.focus == IT_VOL || g.focus == IT_BRI) { SliderStep(g.focus, dx * 5); return; }
        col = std::clamp(col + dx, 0, (int)kRows[row].size() - 1);
        g.focus = kRows[row][col];
    }
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

static void OnPad(int cmd) {
    if (cmd == PAD_TOGGLE) { g.visible ? HidePanel() : ShowPanel(); return; }
    if (!g.visible) return;
    switch (cmd) {
    case PAD_UP: Navigate(0, -1); break;
    case PAD_DOWN: Navigate(0, 1); break;
    case PAD_LEFT: Navigate(-1, 0); break;
    case PAD_RIGHT: Navigate(1, 0); break;
    case PAD_A: g.showFocus = true; Activate(g.focus); break;
    case PAD_B: HidePanel(); break;
    case PAD_RS_LEFT: SetTdpIdx(g.tdpIdx - 1); InvalidateRect(g.hwnd, nullptr, FALSE); break;
    case PAD_RS_RIGHT: SetTdpIdx(g.tdpIdx + 1); InvalidateRect(g.hwnd, nullptr, FALSE); break;
    case PAD_RS_UP: SliderStep(IT_VOL, 5); break;
    case PAD_RS_DOWN: SliderStep(IT_VOL, -5); break;
    }
}

// ---------------------------------------------------------------- show / hide
static void ForceForeground(HWND h) {
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    SetForegroundWindow(h);
    BringWindowToTop(h);
    SetFocus(h);
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, FALSE);
}

static void ShowPanel() {
    if (g.visible) return;
    ReloadConfig(false, true);
    g.lidSt = g.lid.Status();
    // Open on the monitor of the window in front (the game), full height, left edge.
    HMONITOR mon = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    typedef HRESULT(WINAPI* PFN)(HMONITOR, int, UINT*, UINT*);
    static PFN getDpi = (PFN)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if (getDpi) getDpi(mon, 0, &dx, &dy);
    if (dx != g.dpi) { g.dpi = dx; DiscardRT(); }
    RECT wa = mi.rcWork;
    SetWindowPos(g.hwnd, HWND_TOPMOST, wa.left, wa.top, Px(W), wa.bottom - wa.top, SWP_NOACTIVATE);
    DiscardRT();
    RefreshSystem();
    g.visible = true;
    KeyboardFilter::SetEscapePasses(true);
    g.shownAt = GetTickCount();
    g.showFocus = false;
    g.ctl.SetPanelVisible(true);
    g.pad.SetActive(true);
    ShowWindow(g.hwnd, SW_SHOW);
    ForceForeground(g.hwnd);
    SetTimer(g.hwnd, TIMER_READ, 1000, nullptr);
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

static void HidePanel() {
    if (!g.visible) return;
    g.visible = false;
    KeyboardFilter::SetEscapePasses(false);
    KillTimer(g.hwnd, TIMER_READ);
    ShowWindow(g.hwnd, SW_HIDE);
    g.ctl.SetPanelVisible(false);
    g.pad.SetActive(false);
    g.drag = -1;
    DiscardRT();   // free GPU memory while hidden
}

// ---------------------------------------------------------------- tray
static void AddTray() {
    g.nid.cbSize = sizeof(g.nid);
    g.nid.hWnd = g.hwnd;
    g.nid.uID = 1;
    g.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g.nid.uCallbackMessage = WM_APP_TRAY;
    g.nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    swprintf(g.nid.szTip, 128, L"WinMax Panel (hold %s on the controller)", g.comboText.c_str());
    if (Shell_NotifyIconW(NIM_ADD, &g.nid) || Shell_NotifyIconW(NIM_MODIFY, &g.nid)) {
        KillTimer(g.hwnd, TIMER_TRAY);
        return;
    }
    // At logon the panel can start before the taskbar is ready: keep trying every 2 s.
    static int tries = 0;
    if (tries++ == 0) Log("Tray icon not added yet (taskbar not ready?), retrying");
    SetTimer(g.hwnd, TIMER_TRAY, 2000, nullptr);
}

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_TRAY_OPEN, L"Open panel");
    AppendMenuW(m, MF_STRING | (AutostartEnabled() ? MF_CHECKED : 0), ID_TRAY_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_TRAY_EDITCFG, L"Edit settings file (TDP, fan curves)");
    AppendMenuW(m, MF_STRING, ID_TRAY_RELOAD, L"Reload settings");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_TRAY_EXIT, L"Exit (fan back to builtin)");
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g.hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == ID_TRAY_OPEN) ShowPanel();
    else if (cmd == ID_TRAY_AUTOSTART) {
        bool on = !AutostartEnabled();
        if (!SetAutostart(on)) MessageBoxW(nullptr, L"Could not change the startup task. See the log.", L"WinMax Panel", MB_ICONWARNING);
    } else if (cmd == ID_TRAY_EDITCFG) {
        std::wstring path = ConfigPath();
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) ReloadConfig(true, true);   // recreates it
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    } else if (cmd == ID_TRAY_RELOAD) {
        ReloadConfig(true, true);
        if (g.visible) InvalidateRect(g.hwnd, nullptr, FALSE);
    } else if (cmd == ID_TRAY_EXIT) DestroyWindow(g.hwnd);
}

// ---------------------------------------------------------------- power notifications
static ULONG CALLBACK DeviceNotify(PVOID, ULONG type, PVOID) {
    if (type == PBT_APMSUSPEND) g.ctl.OnSuspend();
    else if (type == PBT_APMRESUMEAUTOMATIC || type == PBT_APMRESUMESUSPEND) {
        g.ctl.OnResume();
        PostMessageW(g.hwnd, WM_APP_LIDQUERY, 0, 0);   // devices may have re-appeared during sleep
    }
    return 0;
}

// Windows has no call to read the lid state, but it always sends the current state right after
// registering, so (re-)registering works as a query.
static void QueryLid() {
    if (g.lidNotify) UnregisterPowerSettingNotification(g.lidNotify);
    g.lidNotify = RegisterPowerSettingNotification(g.hwnd, &GUID_LIDSWITCH_STATE_CHANGE, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!g.lidNotify) Log("Lid notification registration failed: %lu", GetLastError());
}

static void CALLBACK EffectiveModeChanged(EFFECTIVE_POWER_MODE, VOID*) {
    PostMessageW(g.hwnd, WM_APP_POWERMODE, 0, 0);
}

static void RegisterPower() {
    g.pn[0] = RegisterPowerSettingNotification(g.hwnd, &GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_WINDOW_HANDLE);
    g.pn[1] = RegisterPowerSettingNotification(g.hwnd, &GUID_ACTIVE_POWERSCHEME, DEVICE_NOTIFY_WINDOW_HANDLE);
    // Suspend/resume via callback: also works when the window is hidden.
    static DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS p{ DeviceNotify, nullptr };
    HPOWERNOTIFY h = nullptr;
    if (PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &p, &h) == ERROR_SUCCESS) g.pn[2] = h;
    PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2, EffectiveModeChanged, nullptr, &g.effModeReg);
    QueryLid();
    // Safety net for a missed lid notification; while closed it also turns off devices that came back.
    SetTimer(g.hwnd, TIMER_LID, 60 * 1000, nullptr);
}

static void UnregisterPower() {
    if (g.pn[0]) UnregisterPowerSettingNotification(g.pn[0]);
    if (g.pn[1]) UnregisterPowerSettingNotification(g.pn[1]);
    if (g.pn[2]) PowerUnregisterSuspendResumeNotification(g.pn[2]);
    if (g.effModeReg) PowerUnregisterFromEffectivePowerModeNotifications(g.effModeReg);
    if (g.lidNotify) UnregisterPowerSettingNotification(g.lidNotify);
    g.lidNotify = nullptr;
}

// ---------------------------------------------------------------- window proc
static int HitTest(float x, float y) {
    for (int i = 0; i < IT_COUNT; i++) {
        const auto& r = g.rc[i];
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) return i;
    }
    return -1;
}
static int SliderValueAt(int id, float x) {
    const auto& b = g.rc[id];
    float l = b.left + 12, w = b.right - b.left - 24;
    return (int)lroundf(std::clamp((x - l) / w, 0.0f, 1.0f) * 100);
}

static void Cleanup();

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == g.taskbarCreated && g.taskbarCreated) { AddTray(); return 0; }
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(h, &ps);
        Paint();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: if (g.hrt) g.hrt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp))); return 0;
    case WM_DPICHANGED: g.dpi = HIWORD(wp); DiscardRT(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g.visible && GetTickCount() - g.shownAt > 300) HidePanel();
        return 0;
    case WM_TIMER:
        if (wp == TIMER_LID) { QueryLid(); return 0; }
        if (wp == TIMER_TRAY) { AddTray(); return 0; }
        if (wp == TIMER_READ && g.visible) {
            g.rd = g.ctl.Get();
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE: {
        float x = Dip(GET_X_LPARAM(lp)), y = Dip(GET_Y_LPARAM(lp));
        if (g.drag >= 0) { SliderSet(g.drag, SliderValueAt(g.drag, x)); return 0; }
        int hv = HitTest(x, y);
        if (hv != g.hover) { g.hover = hv; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 }; TrackMouseEvent(&t);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g.hover == IT_FOLDER) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_MOUSELEAVE: g.hover = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        float x = Dip(GET_X_LPARAM(lp)), y = Dip(GET_Y_LPARAM(lp));
        int id = HitTest(x, y);
        g.showFocus = false;
        if (id < 0) return 0;
        if (id != IT_FOLDER) g.focus = id;
        if (id == IT_VOL || id == IT_BRI) { g.drag = id; SetCapture(h); SliderSet(id, SliderValueAt(id, x)); }
        else Activate(id);
        return 0;
    }
    case WM_LBUTTONUP: if (g.drag >= 0) { g.drag = -1; ReleaseCapture(); InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_ESCAPE: HidePanel(); break;
        case VK_UP: Navigate(0, -1); break;
        case VK_DOWN: Navigate(0, 1); break;
        case VK_LEFT: Navigate(-1, 0); break;
        case VK_RIGHT: Navigate(1, 0); break;
        case VK_RETURN: case VK_SPACE: g.showFocus = true; Activate(g.focus); break;
        }
        return 0;
    case WM_HOTKEY: if (wp == HOTKEY_ID) { g.visible ? HidePanel() : ShowPanel(); } return 0;
    case WM_APP_PAD: OnPad((int)wp); return 0;
    case WM_APP_EXIT: DestroyWindow(h); return 0;
    case WM_APP_BRIGHT: g.brightness = (int)wp; if (g.visible) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_APP_POWERMODE:
        g.ctl.OnPowerEvent();
        if (g.visible) { g.powerMode = GetPowerMode(); InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) { g.visible ? HidePanel() : ShowPanel(); }
        else if (LOWORD(lp) == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_POWERSETTINGCHANGE) {
            auto* s = (POWERBROADCAST_SETTING*)lp;
            if (IsEqualGUID(s->PowerSetting, GUID_LIDSWITCH_STATE_CHANGE)) {
                if (s->DataLength >= sizeof(DWORD)) g.lid.OnLid(*(DWORD*)s->Data == 0);   // 0 = closed
                return TRUE;
            }
            if (IsEqualGUID(s->PowerSetting, GUID_ACTIVE_POWERSCHEME) && g.cpuIdx) ApplyCpuLimit(kCpuMhz[g.cpuIdx]);
            g.ctl.OnPowerEvent();
        }
        return TRUE;
    case WM_APP_LID:
        g.lidSt = g.lid.Status();
        if (g.visible) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_LIDQUERY: QueryLid(); return 0;
    case WM_DISPLAYCHANGE: if (g.visible) { RefreshDisplay(); InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wp) Cleanup(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------------------------------------------------------- lifecycle
static bool g_cleaned = false;
static void Cleanup() {
    if (g_cleaned) return;
    g_cleaned = true;
    g.pad.Stop();
    g.bright.Stop();
    UnregisterPower();
    g.lid.Stop();              // touch devices back on
    g.ctl.Stop();              // fan back to builtin
    if (g.cpuIdx) ApplyCpuLimit(0);
    g.kbf.Unlock();
    Shell_NotifyIconW(NIM_DELETE, &g.nid);
    Log("Exited cleanly");
}

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS* e) {
    Log("Crash 0x%08lX: returning fan to builtin", e->ExceptionRecord->ExceptionCode);
    if (g_ctlForCrash) g_ctlForCrash->EmergencyFanAuto();
    // The keyboard filter needs nothing here: Windows removes the hook with the process.
    return EXCEPTION_CONTINUE_SEARCH;
}

// Read-only check of every hardware path, for the first test.
static int SelfTest() {
    Hardware hw;
    std::wstring out;
    wchar_t b[256];
    bool ok = hw.Init();
    swprintf(b, 256, L"PawnIO: %s\nSMU module: %s\nEC access: %s\n", ok ? L"ok" : L"FAILED", hw.SmuOk() ? L"ok" : L"FAILED", hw.EcOk() ? L"ok" : L"FAILED");
    out += b;
    float t;
    if (hw.ReadTempC(t)) swprintf(b, 256, L"CPU temperature: %.1f C\n", t); else swprintf(b, 256, L"CPU temperature: FAILED\n");
    out += b;
    PmData pm;
    if (hw.ReadPm(pm)) swprintf(b, 256, L"PM table 0x%06X: STAPM %.1f/%.1f W, fast %.1f/%.1f W, slow %.1f/%.1f W, Tctl %.1f C\n",
                                pm.version, pm.stapmValue, pm.stapmLimit, pm.fastValue, pm.fastLimit, pm.slowValue, pm.slowLimit, pm.tctl);
    else swprintf(b, 256, L"PM table: FAILED\n");
    out += b;
    int rpm;
    uint8_t man = 0, pwm = 0;
    bool e1 = hw.ReadFanRpm(rpm), e2 = hw.ReadEc(0x0275, man), e3 = hw.ReadEc(0x1809, pwm);
    if (e1 && e2 && e3) swprintf(b, 256, L"Fan: %d rpm, manual flag %u, duty register %u/184\n", rpm, man, pwm);
    else swprintf(b, 256, L"Fan EC read: FAILED\n");
    out += b;
    uint8_t c1 = 0, c2 = 0, c3 = 0;
    if (hw.ReadEc(0x1841, c1) && hw.ReadEc(0x1842, c2) && hw.ReadEc(0x1843, c3)) {
        swprintf(b, 256, L"Fan setup registers 0x1841-43: %02X %02X %02X (expected B8)\n", c1, c2, c3);
        out += b;
    }
    int cur; auto rates = DisplayRates(TargetDisplay(nullptr), cur);
    swprintf(b, 256, L"Display: %d Hz, %d rate(s) available\nPower mode: %d   Volume: %d\n", cur, (int)rates.size(), GetPowerMode(), GetVolumePercent());
    out += b;
    {
        std::wstring p; Config c = LoadConfig(p);
        out += std::wstring(L"Lid-closed devices") + (c.lid.enabled ? L":\n" : L" (disabled in config):\n") + LidGuard::Describe(c.lid);
    }
    std::string narrow(out.begin(), out.end());
    Log("Self-test:\n%s", narrow.c_str());
    MessageBoxW(nullptr, out.c_str(), L"WinMax Panel self-test (read only)", MB_OK);
    return 0;
}

// --png <file>: draw the panel with sample readings into a PNG (layout check without a screen).
static int RenderPng(const std::wstring& path) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return 1;
    g.dpi = 144;
    const float H = 760;
    IWICBitmap* bmp = nullptr;
    wic->CreateBitmap(Px(W), Px(H), GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 144, 144);
    if (!bmp || FAILED(g.d2d->CreateWicBitmapRenderTarget(bmp, props, &g.rt))) return 1;
    g.rt->CreateSolidColorBrush(Hex(C_TEXT), &g.br);
    g.renderH = H;
    // Sample state
    g.rd.hwOk = g.rd.smuOk = g.rd.ecOk = true;
    g.rd.haveTemp = true; g.rd.tempC = 71; g.rd.haveRpm = true; g.rd.rpm = 3150; g.rd.fanPercent = 51;
    g.rd.havePm = true; g.rd.powerW = 24.6f; g.rd.tdpLimitW = 25;
    g.tdpIdx = 2; g.fan = 1; g.powerMode = 2; g.rates = { 40, 60 }; g.rate = 60; g.cpuIdx = 0;
    g.volume = 45; g.brightness = 70; g.showFocus = true; g.focus = IT_TDP;
    g.lidSt.state = LidState::Closed; g.lidSt.devicesOff = 3;
    Paint();
    IWICStream* st = nullptr; IWICBitmapEncoder* enc = nullptr; IWICBitmapFrameEncode* fr = nullptr;
    wic->CreateStream(&st);
    st->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st, WICBitmapEncoderNoCache);
    enc->CreateNewFrame(&fr, nullptr);
    fr->Initialize(nullptr);
    fr->WriteSource(bmp, nullptr);
    fr->Commit(); enc->Commit();
    fr->Release(); enc->Release(); st->Release(); bmp->Release(); wic->Release();
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int) {
    LogInit();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring args = cmd ? cmd : L"";

    // Rendering the layout to an image (--png) is not an instance: skip the single-instance check.
    bool pngOnly = args.find(L"--png") != std::wstring::npos;
    HANDLE single = pngOnly ? nullptr : CreateMutexW(nullptr, TRUE, L"Local\\WinMaxPanelSingleton");
    if (!pngOnly && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(kClass, nullptr);
        if (other) PostMessageW(other, args.find(L"--exit") != std::wstring::npos ? WM_APP_EXIT : WM_HOTKEY, HOTKEY_ID, 0);
        return 0;
    }
    // --preview: UI only, no hardware access (used to check the layout)
    bool preview = args.find(L"--preview") != std::wstring::npos;
    if (!preview && GpdToolRunning()) {
        MessageBoxW(nullptr, L"GPDTool is running. It controls the same fan and TDP hardware, and two tools at once can conflict.\n\n"
                             L"Stop the GPDToolService service and close GPDTool, then start WinMax Panel again.",
                    L"WinMax Panel", MB_ICONWARNING);
        return 1;
    }
    if (args.find(L"--selftest") != std::wstring::npos) return SelfTest();
    if (args.find(L"--install") != std::wstring::npos) return SetAutostart(true) ? 0 : 1;
    if (args.find(L"--uninstall") != std::wstring::npos) return SetAutostart(false) ? 0 : 1;

    Log(preview ? "Starting (preview, no hardware)" : "Starting");
    LoadSettings();
    if (!preview) {
        // Undo anything a previous crash may have left behind.
        RestoreCpuLimitIfDirty();
        g_ctlForCrash = &g.ctl;
        SetUnhandledExceptionFilter(CrashHandler);
        g.ctl.Start(g.tdp[g.tdpIdx], (FanMode)g.fan);
        { std::wstring p; Config c = LoadConfig(p); g.ctl.SetCurves(c.quiet, c.balance); g.lid.SetConfig(c.lid); g.lidEnabled = c.lid.enabled; }
        LidGuard::RestoreLeftovers();   // devices a crashed run left off
        if (g.cpuIdx) ApplyCpuLimit(kCpuMhz[g.cpuIdx]);
    }

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g.d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g.dw);
    CreateTextFormats();
    size_t pngArg = args.find(L"--png ");
    if (preview && pngArg != std::wstring::npos) {
        std::wstring path = args.substr(pngArg + 6);
        if (!path.empty() && path.front() == L'"') path = path.substr(1, path.find(L'"', 1) - 1);
        return RenderPng(path);
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    g.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass, L"WinMax Panel", WS_POPUP,
                             0, 0, 380, 800, nullptr, nullptr, inst, nullptr);
    g.dpi = GetDpiForWindow(g.hwnd);
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // The panel runs as administrator and Explorer does not: without this, Windows filters out
    // Explorer's "taskbar was (re)created" broadcast and the tray icon never comes back.
    ChangeWindowMessageFilterEx(g.hwnd, g.taskbarCreated, MSGFLT_ALLOW, nullptr);
    AddTray();
    if (!preview) g.lid.Start(g.hwnd, WM_APP_LID);
    RegisterPower();
    g.bright.Start(g.hwnd, WM_APP_BRIGHT);
    g.pad.Start(g.hwnd, WM_APP_PAD);
    if (preview) ShowPanel();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Cleanup();
    if (single) CloseHandle(single);
    return 0;
}
