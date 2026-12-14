#include "lid.h"
#include <setupapi.h>
#include <devguid.h>
#include <cfgmgr32.h>
#include <algorithm>
#include <set>

// Devices are matched on the HID usage Windows puts in their hardware IDs (Digitizer page 0x0D).
static const wchar_t* kTouchScreen = L"HID_DEVICE_UP:000D_U:0004";
static const wchar_t* kPen         = L"HID_DEVICE_UP:000D_U:0002";
static const wchar_t* kTouchPad    = L"HID_DEVICE_UP:000D_U:0005";

// Devices this app turned off, kept in the registry so a crash never leaves them off.
static const wchar_t* kRegList = L"LidDisabled";

static std::set<std::wstring> LoadList() {
    std::set<std::wstring> s;
    std::wstring v = RegGetString(kRegList, L"");
    size_t p = 0;
    while (p < v.size()) {
        size_t e = v.find(L'|', p);
        if (e == std::wstring::npos) e = v.size();
        if (e > p) s.insert(v.substr(p, e - p));
        p = e + 1;
    }
    return s;
}
static void SaveList(const std::set<std::wstring>& s) {
    if (s.empty()) { RegDeleteVal(kRegList); return; }
    std::wstring v;
    for (auto& x : s) { if (!v.empty()) v += L'|'; v += x; }
    RegSetString(kRegList, v);
}

static bool IEquals(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }
static bool IStarts(const std::wstring& s, const std::wstring& pre) {
    return s.size() >= pre.size() && _wcsnicmp(s.c_str(), pre.c_str(), pre.size()) == 0;
}

struct Dev {
    std::wstring id, kind;
    bool builtIn = false, disabled = false;
};

static bool IsDisabled(DEVINST inst) {
    ULONG st = 0, prob = 0;
    if (CM_Get_DevNode_Status(&st, &prob, inst, 0) != CR_SUCCESS) return false;
    return (st & DN_HAS_PROBLEM) && prob == CM_PROB_DISABLED;
}

// Built in = the HID collection's parent is an ACPI device (I2C touch controllers), not USB/Bluetooth.
static bool IsBuiltIn(DEVINST inst) {
    DEVINST parent;
    if (CM_Get_Parent(&parent, inst, 0) != CR_SUCCESS) return false;
    wchar_t id[MAX_DEVICE_ID_LEN];
    if (CM_Get_Device_IDW(parent, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return false;
    return IStarts(id, L"ACPI\\");
}

static std::vector<std::wstring> HwIds(HDEVINFO set, SP_DEVINFO_DATA& d) {
    std::vector<std::wstring> out;
    wchar_t buf[4096] = {};
    if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, nullptr, (BYTE*)buf, sizeof(buf) - 4, nullptr)) return out;
    for (wchar_t* p = buf; *p; p += wcslen(p) + 1) out.push_back(p);
    return out;
}

// Touch screen / pen / touch pad by the HID usage in the hardware IDs, or empty.
static std::wstring TouchKind(const std::vector<std::wstring>& hw) {
    for (auto& h : hw) {
        if (IEquals(h, kTouchScreen)) return L"touch screen";
        if (IEquals(h, kPen)) return L"pen";
        if (IEquals(h, kTouchPad)) return L"touch pad";
    }
    return L"";
}

// An entry matches the full path, or a path that continues with "\" after it.
static bool Configured(const LidConfig& c, const std::wstring& id) {
    for (auto& e : c.devices) {
        if (e.empty()) continue;
        if (IEquals(id, e)) return true;
        std::wstring pre = e.back() == L'\\' ? e : e + L"\\";
        if (IStarts(id, pre)) return true;
    }
    return false;
}

static std::wstring ShortPath(const std::wstring& id) {
    size_t p = id.rfind(L'\\');
    return p != std::wstring::npos && p > 0 && id.find(L'\\') != p ? id.substr(0, p) : id;
}

// Calls fn(set, data, dev) for every present HID-class device (and, for `extra`, any class).
template <class F> static void ForEachDevice(F fn) {
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return;
    SP_DEVINFO_DATA d{ sizeof(d) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); i++) {
        wchar_t id[MAX_DEVICE_ID_LEN];
        if (!SetupDiGetDeviceInstanceIdW(set, &d, id, MAX_DEVICE_ID_LEN, nullptr)) continue;
        if (!IStarts(id, L"HID\\") && !IStarts(id, L"USB\\") && !IStarts(id, L"BTH")) continue;
        Dev dev; dev.id = id; dev.builtIn = IsBuiltIn(d.DevInst); dev.disabled = IsDisabled(d.DevInst);
        if (!fn(set, d, dev)) break;
    }
    SetupDiDestroyDeviceInfoList(set);
}

static bool SetState(HDEVINFO set, SP_DEVINFO_DATA& d, bool enable) {
    SP_PROPCHANGE_PARAMS p{};
    p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    p.StateChange = enable ? DICS_ENABLE : DICS_DISABLE;
    p.Scope = DICS_FLAG_GLOBAL;
    return SetupDiSetClassInstallParamsW(set, &d, &p.ClassInstallHeader, sizeof(p)) &&
           SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &d);
}

// Turns back on every device in the saved list. Devices that are gone are dropped from it.
static bool EnableSaved(std::set<std::wstring>& list) {
    if (list.empty()) return true;
    bool ok = true;
    std::set<std::wstring> seen;
    ForEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& d, Dev& dev) {
        auto it = std::find_if(list.begin(), list.end(), [&](const std::wstring& x) { return IEquals(x, dev.id); });
        if (it == list.end()) return true;
        seen.insert(*it);
        if (!dev.disabled || SetState(set, d, true)) {
            Log("Lid: turned on %ls", dev.id.c_str());
            list.erase(it);
        } else { Log("Lid: could not turn on %ls (error %lu)", dev.id.c_str(), GetLastError()); ok = false; }
        return true;
    });
    for (auto it = list.begin(); it != list.end();) {          // unplugged meanwhile: nothing to restore
        if (!seen.count(*it)) { Log("Lid: %ls is gone, dropping it", it->c_str()); it = list.erase(it); }
        else ++it;
    }
    return ok;
}

void LidGuard::RestoreLeftovers() {
    auto list = LoadList();
    if (list.empty()) return;
    Log("Lid: %zu device(s) left off by a previous run, turning them back on", list.size());
    EnableSaved(list);
    SaveList(list);
}

std::wstring LidGuard::Describe(const LidConfig& c) {
    std::wstring out;
    ForEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& d, Dev& dev) {
        if (!Configured(c, dev.id)) return true;
        std::wstring k = TouchKind(HwIds(set, d));
        out += L"  " + (k.empty() ? std::wstring(L"device") : k) + (dev.disabled ? L" [off]" : L"") + L": " + dev.id + L"\n";
        return true;
    });
    return out.empty() ? L"  (no matching devices)\n" : out;
}

std::vector<DetectedDevice> LidGuard::DetectTouchDevices() {
    std::vector<DetectedDevice> out;
    ForEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& d, Dev& dev) {
        if (!dev.builtIn) return true;
        std::wstring k = TouchKind(HwIds(set, d));
        if (!k.empty()) out.push_back({ ShortPath(dev.id), k });
        return true;
    });
    std::sort(out.begin(), out.end(), [](const DetectedDevice& a, const DetectedDevice& b) { return a.path < b.path; });
    return out;
}

void LidGuard::Start(HWND notify, UINT msg) {
    notify_ = notify; msg_ = msg;
    th_ = std::thread([this] { Run(); });
}

void LidGuard::Stop() {
    if (!th_.joinable()) return;            // never started (preview mode)
    { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    auto list = LoadList();
    if (!list.empty()) { Log("Lid: exiting, turning devices back on"); EnableSaved(list); SaveList(list); }
}

void LidGuard::SetConfig(const LidConfig& c) {
    { std::lock_guard<std::mutex> l(mu_); cfg_ = c; dirty_ = true; }
    cv_.notify_all();
}

void LidGuard::OnLid(bool closed) {
    {
        std::lock_guard<std::mutex> l(mu_);
        LidState s = closed ? LidState::Closed : LidState::Open;
        bool changed = s != st_.state;
        if (changed) Log("Lid %s", closed ? "closed" : "open");
        st_.state = s;
        // The 60 s re-check lands here too: with the lid open and nothing to restore there is no work.
        if (changed || closed || st_.devicesOff > 0 || !st_.lastOk) dirty_ = true;
        else if (notify_) PostMessageW(notify_, msg_, 0, 0);
    }
    cv_.notify_all();
}

void LidGuard::Recheck() {
    { std::lock_guard<std::mutex> l(mu_); dirty_ = true; }
    cv_.notify_all();
}

LidStatus LidGuard::Status() { std::lock_guard<std::mutex> l(mu_); return st_; }

void LidGuard::Run() {
    for (;;) {
        LidConfig c; bool closed;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return stop_ || dirty_; });
            if (stop_) return;
            dirty_ = false;
            c = cfg_;
            closed = st_.state == LidState::Closed;
        }
        Apply(closed && c.enabled, c);
        if (notify_) PostMessageW(notify_, msg_, 0, 0);
    }
}

void LidGuard::Apply(bool shouldBeOff, const LidConfig& c) {
    auto list = LoadList();
    bool ok = true;
    if (shouldBeOff) {
        ForEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& d, Dev& dev) {
            if (!Configured(c, dev.id)) return true;
            bool ours = std::any_of(list.begin(), list.end(), [&](const std::wstring& x) { return IEquals(x, dev.id); });
            if (dev.disabled) return true;            // already off (ours, or by the user: leave it alone)
            if (SetState(set, d, false)) {
                if (!ours) list.insert(dev.id);
                Log("Lid: turned off %ls", dev.id.c_str());
            } else { Log("Lid: could not turn off %ls (error %lu)", dev.id.c_str(), GetLastError()); ok = false; }
            SaveList(list);                            // after each one, in case of a crash mid-way
            return true;
        });
        // Devices no longer configured (settings changed while closed) go back on.
        std::set<std::wstring> stale;
        ForEachDevice([&](HDEVINFO set, SP_DEVINFO_DATA& d, Dev& dev) {
            for (auto& x : list)
                if (IEquals(x, dev.id) && !Configured(c, dev.id)) stale.insert(x);
            return true;
        });
        if (!stale.empty()) {
            std::set<std::wstring> failed = stale;
            ok &= EnableSaved(failed);                 // leaves only the ones it could not turn on
            for (auto& x : stale) if (!failed.count(x)) list.erase(x);
        }
    } else {
        ok = EnableSaved(list);
    }
    SaveList(list);
    std::lock_guard<std::mutex> l(mu_);
    st_.devicesOff = (int)list.size();
    st_.lastOk = ok;
}
