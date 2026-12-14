#include "config.h"
#include "lid.h"
#include <cmath>
#include <cwchar>
#include <algorithm>

static const wchar_t* kDefaultFile =
    L"; WinMax Panel settings\r\n"
    L"; Changes are picked up the next time the panel opens (or from the tray menu: Reload settings).\r\n"
    L"; If a value is invalid the default is used and the problem is written to log.txt.\r\n"
    L"\r\n"
    L"[TDP]\r\n"
    L"; Watts for each step of the \"TDP Limiter\" tile, 5 to 40.\r\n"
    L"Low=12\r\n"
    L"Medium=18\r\n"
    L"High=25\r\n"
    L"Full=35\r\n"
    L"\r\n"
    L"; Fan curves: temperature:percent points (CPU temperature in C, fan speed in %),\r\n"
    L"; from low to high temperature. Between points the speed is interpolated in a straight line;\r\n"
    L"; below the first point and above the last one it stays at that point's speed.\r\n"
    L"; Defaults are GPDTool's curves for this model.\r\n"
    L"\r\n"
    L"[FanQuiet]\r\n"
    L"Points=30:10, 80:60, 100:100\r\n"
    L"\r\n"
    L"[FanBalance]\r\n"
    L"Points=30:20, 90:80, 100:100\r\n";

std::wstring ConfigPath() { return AppDataDir() + L"\\config.ini"; }

ULONGLONG ConfigStamp() {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(ConfigPath().c_str(), GetFileExInfoStandard, &a)) return 0;
    return ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

static void WriteDefault(const std::wstring& path, const Config& c) {
    // Keep watts a user already changed in the registry (earlier builds stored them there).
    std::wstring text = kDefaultFile;
    const wchar_t* names[4] = { L"Low=", L"Medium=", L"High=", L"Full=" };
    const int defs[4] = { 12, 18, 25, 35 };
    for (int i = 0; i < 4; i++) {
        if (c.tdp[i] == defs[i]) continue;
        std::wstring from = std::wstring(names[i]) + std::to_wstring(defs[i]) + L"\r\n";
        std::wstring to = std::wstring(names[i]) + std::to_wstring(c.tdp[i]) + L"\r\n";
        size_t p = text.find(from);
        if (p != std::wstring::npos) text.replace(p, from.size(), to);
    }
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    // UTF-16 with BOM: what GetPrivateProfileString reads natively; Notepad opens it fine.
    DWORD w; WORD bom = 0xFEFF;
    WriteFile(f, &bom, 2, &w, nullptr);
    WriteFile(f, text.c_str(), (DWORD)(text.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(f);
    Log("Created %ls", path.c_str());
}

static bool ParseCurve(const wchar_t* s, FanCurve& out, std::wstring& why) {
    FanCurve c;
    const wchar_t* p = s;
    while (*p) {
        while (*p == L' ' || *p == L',' || *p == L'\t') p++;
        if (!*p) break;
        wchar_t* end;
        long t = wcstol(p, &end, 10);
        if (end == p || *end != L':') { why = L"expected temperature:percent"; return false; }
        p = end + 1;
        long v = wcstol(p, &end, 10);
        if (end == p) { why = L"missing percent after ':'"; return false; }
        p = end;
        if (t < 0 || t > 110) { why = L"temperature must be 0 to 110"; return false; }
        if (v < 0 || v > 100) { why = L"percent must be 0 to 100"; return false; }
        if (!c.empty() && t <= c.back().temp) { why = L"temperatures must go up from point to point"; return false; }
        c.push_back({ (int)t, (int)v });
    }
    if (c.size() < 2) { why = L"need at least two points"; return false; }
    out = c;
    return true;
}

Config LoadConfig(std::wstring& problems) {
    Config c;
    problems.clear();
    // Earlier builds kept preset watts in the registry; use them as the starting values.
    for (int i = 0; i < 4; i++) {
        wchar_t n[16]; swprintf(n, 16, L"Tdp%d", i);
        if (RegHasValue(n)) c.tdp[i] = std::clamp((int)RegGetDword(n, c.tdp[i]), 5, kMaxTdpW);
    }
    std::wstring path = ConfigPath();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) WriteDefault(path, c);

    const wchar_t* keys[4] = { L"Low", L"Medium", L"High", L"Full" };
    for (int i = 0; i < 4; i++) {
        int v = (int)GetPrivateProfileIntW(L"TDP", keys[i], -1, path.c_str());
        if (v == -1) continue;
        if (v < 5 || v > kMaxTdpW) {
            problems += L"[TDP] " + std::wstring(keys[i]) + L"=" + std::to_wstring(v) + L" is outside 5-40 W, using " + std::to_wstring(c.tdp[i]) + L". ";
            continue;
        }
        c.tdp[i] = v;
    }
    struct { const wchar_t* sec; FanCurve* curve; } curves[2] = { { L"FanQuiet", &c.quiet }, { L"FanBalance", &c.balance } };
    for (auto& cv : curves) {
        wchar_t buf[1024] = {};
        GetPrivateProfileStringW(cv.sec, L"Points", L"", buf, 1024, path.c_str());
        if (!buf[0]) continue;
        std::wstring why;
        if (!ParseCurve(buf, *cv.curve, why)) problems += L"[" + std::wstring(cv.sec) + L"] " + why + L", using the default curve. ";
    }
    // [LidClosed]: Enabled and a list of device paths. When Devices= is missing (new file, or the
    // older per-type keys) it is filled once with the built-in touch devices found now.
    int en = (int)GetPrivateProfileIntW(L"LidClosed", L"Enabled", 1, path.c_str());
    if (en == 0 || en == 1) c.lid.enabled = en == 1;
    else problems += L"[LidClosed] Enabled must be 0 or 1. ";
    wchar_t dev[4096] = {};
    GetPrivateProfileStringW(L"LidClosed", L"Devices", L"\x01", dev, 4096, path.c_str());
    if (dev[0] == 1 && dev[1] == 0) {
        auto oldFlag = [&](const wchar_t* key) { return GetPrivateProfileIntW(L"LidClosed", key, 1, path.c_str()) != 0; };
        bool ts = oldFlag(L"TouchScreen"), pen = oldFlag(L"Pen"), tp = oldFlag(L"TouchPad");
        std::wstring list, notes;
        for (auto& d : LidGuard::DetectTouchDevices()) {
            if ((d.kind == L"touch screen" && !ts) || (d.kind == L"pen" && !pen) || (d.kind == L"touch pad" && !tp)) continue;
            if (!list.empty()) list += L", ";
            list += d.path;
            notes += L"; " + d.path + L" = " + d.kind + L"\n";
        }
        wchar_t extra[2048] = {};
        GetPrivateProfileStringW(L"LidClosed", L"Extra", L"", extra, 2048, path.c_str());
        if (extra[0]) { if (!list.empty()) list += L", "; list += extra; }
        std::wstring sec =
            L"; Input devices to turn off while the lid is closed. Enabled=0 turns this off.\n"
            L"; Devices: device instance paths separated by commas, as Device Manager shows them\n"
            L"; (device > Properties > Details > Device instance path). The last part, after the final \\,\n"
            L"; can be left out: it changes with where the device is connected.\n"
            L"; Found when this section was written:\n" + notes +
            L"Enabled=" + std::to_wstring(c.lid.enabled ? 1 : 0) + L"\n"
            L"Devices=" + list + L"\n";
        for (auto& ch : sec) if (ch == L'\n') ch = 0;   // section format: NUL-separated lines
        sec.push_back(0);
        if (WritePrivateProfileSectionW(L"LidClosed", sec.c_str(), path.c_str()))
            Log("Wrote [LidClosed] Devices=%ls", list.c_str());
        lstrcpynW(dev, list.c_str(), 4096);
    }
    wchar_t* ctx = nullptr;
    for (wchar_t* tok = wcstok_s(dev, L",;", &ctx); tok; tok = wcstok_s(nullptr, L",;", &ctx)) {
        std::wstring t = tok;
        t.erase(0, t.find_first_not_of(L" \t"));
        t.erase(t.find_last_not_of(L" \t") + 1);
        if (!t.empty()) c.lid.devices.push_back(t);
    }
    // [Controller]: the button combo that opens the panel. Added once if missing.
    wchar_t combo[256] = {};
    GetPrivateProfileStringW(L"Controller", L"OpenPanel", L"\x01", combo, 256, path.c_str());
    if (combo[0] == 1 && combo[1] == 0) {
        std::wstring sec =
            L"; Hold these controller buttons together to open or close the panel.\n"
            L"; Buttons: A B X Y LB RB LT RT View Menu LS RS Up Down Left Right, joined with +.\n"
            L"; The default matches the nearest the Win Max 2 has to the ROG Ally X Command Center\n"
            L"; button (the Ally X has a dedicated one; the Win Max 2 controller has no spare button).\n"
            L"OpenPanel=View+Menu\n"
            L"; How long to hold them, in milliseconds (100 to 3000).\n"
            L"HoldMs=500\n";
        for (auto& ch : sec) if (ch == L'\n') ch = 0;
        sec.push_back(0);
        if (WritePrivateProfileSectionW(L"Controller", sec.c_str(), path.c_str())) Log("Wrote [Controller] section");
        lstrcpyW(combo, L"View+Menu");
    }
    {
        static const struct { const wchar_t* name; WORD bit; } kNames[] = {
            { L"A", XINPUT_GAMEPAD_A }, { L"B", XINPUT_GAMEPAD_B }, { L"X", XINPUT_GAMEPAD_X }, { L"Y", XINPUT_GAMEPAD_Y },
            { L"LB", XINPUT_GAMEPAD_LEFT_SHOULDER }, { L"RB", XINPUT_GAMEPAD_RIGHT_SHOULDER },
            { L"View", XINPUT_GAMEPAD_BACK }, { L"Back", XINPUT_GAMEPAD_BACK },
            { L"Menu", XINPUT_GAMEPAD_START }, { L"Start", XINPUT_GAMEPAD_START },
            { L"LS", XINPUT_GAMEPAD_LEFT_THUMB }, { L"RS", XINPUT_GAMEPAD_RIGHT_THUMB },
            { L"Up", XINPUT_GAMEPAD_DPAD_UP }, { L"Down", XINPUT_GAMEPAD_DPAD_DOWN },
            { L"Left", XINPUT_GAMEPAD_DPAD_LEFT }, { L"Right", XINPUT_GAMEPAD_DPAD_RIGHT },
        };
        PadCombo pc; pc.buttons = 0; pc.text.clear();
        bool bad = false;
        wchar_t* ctx = nullptr;
        for (wchar_t* tok = wcstok_s(combo, L"+", &ctx); tok; tok = wcstok_s(nullptr, L"+", &ctx)) {
            std::wstring t = tok;
            t.erase(0, t.find_first_not_of(L" \t"));
            t.erase(t.find_last_not_of(L" \t") + 1);
            if (t.empty()) continue;
            bool found = false;
            if (_wcsicmp(t.c_str(), L"LT") == 0) { pc.lt = true; found = true; }
            else if (_wcsicmp(t.c_str(), L"RT") == 0) { pc.rt = true; found = true; }
            else for (auto& n : kNames) if (_wcsicmp(t.c_str(), n.name) == 0) { pc.buttons |= n.bit; found = true; break; }
            if (!found) { problems += L"[Controller] OpenPanel: unknown button \"" + t + L"\", using View+Menu. "; bad = true; break; }
            if (!pc.text.empty()) pc.text += L"+";
            pc.text += t;
        }
        int bits = 0; for (WORD w = pc.buttons; w; w &= w - 1) bits++;
        if (!bad && bits + pc.lt + pc.rt < 2) { problems += L"[Controller] OpenPanel needs at least two buttons, using View+Menu. "; bad = true; }
        int hold = (int)GetPrivateProfileIntW(L"Controller", L"HoldMs", 500, path.c_str());
        if (hold < 100 || hold > 3000) { problems += L"[Controller] HoldMs must be 100 to 3000, using 500. "; hold = 500; }
        if (bad) pc = PadCombo();
        pc.holdMs = hold;
        c.pad = pc;
    }
    return c;
}

int CurveEval(const FanCurve& c, float tempC) {
    if (c.empty()) return 100;
    int t = (int)lround(tempC);
    if (t <= c.front().temp) return c.front().pct;
    if (t >= c.back().temp) return c.back().pct;
    for (size_t i = 1; i < c.size(); i++) {
        if (t <= c[i].temp) {
            const auto& a = c[i - 1]; const auto& b = c[i];
            return (int)lround(a.pct + (double)(b.pct - a.pct) * (t - a.temp) / (b.temp - a.temp));
        }
    }
    return c.back().pct;
}
