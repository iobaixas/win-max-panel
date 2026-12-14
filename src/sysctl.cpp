#include "sysctl.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wbemidl.h>
#include <powrprof.h>
#include <setupapi.h>
#include <devguid.h>
#include <cfgmgr32.h>
#include <tlhelp32.h>
#include <shlwapi.h>
#include <cwctype>
#include <algorithm>
#include <cmath>

// =================== Volume ===================
static IAudioEndpointVolume* OpenVolume() {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioEndpointVolume* vol = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) {
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
            dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&vol);
            dev->Release();
        }
        en->Release();
    }
    return vol;
}
int GetVolumePercent() {
    IAudioEndpointVolume* v = OpenVolume();
    if (!v) return -1;
    float f = 0; BOOL mute = FALSE;
    v->GetMasterVolumeLevelScalar(&f);
    v->GetMute(&mute);
    v->Release();
    return mute ? 0 : (int)lround(f * 100);
}
void SetVolumePercent(int p) {
    IAudioEndpointVolume* v = OpenVolume();
    if (!v) return;
    p = std::clamp(p, 0, 100);
    v->SetMute(p == 0, nullptr);
    v->SetMasterVolumeLevelScalar(p / 100.0f, nullptr);
    v->Release();
}

// =================== Brightness ===================
void BrightnessWorker::Start(HWND notify, UINT msg) {
    hwnd_ = notify; msg_ = msg;
    th_ = std::thread([this] { Run(); });
}
void BrightnessWorker::Stop() {
    { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}
void BrightnessWorker::RequestRead() {
    { std::lock_guard<std::mutex> l(mu_); readReq_ = true; }
    cv_.notify_all();
}
void BrightnessWorker::Set(int v) {
    { std::lock_guard<std::mutex> l(mu_); setReq_ = std::clamp(v, 0, 100); }
    cv_.notify_all();
}

static IWbemServices* WmiConnect() {
    IWbemLocator* loc = nullptr;
    IWbemServices* svc = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc))) return nullptr;
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    HRESULT hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
    SysFreeString(ns);
    loc->Release();
    if (FAILED(hr)) return nullptr;
    CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    return svc;
}

static IWbemClassObject* WmiFirst(IWbemServices* svc, const wchar_t* query) {
    IEnumWbemClassObject* en = nullptr;
    BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(query);
    HRESULT hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
    SysFreeString(lang); SysFreeString(q);
    if (FAILED(hr)) return nullptr;
    IWbemClassObject* obj = nullptr; ULONG n = 0;
    en->Next(2000, 1, &obj, &n);
    en->Release();
    return n ? obj : nullptr;
}

static int WmiGetBrightness(IWbemServices* svc) {
    IWbemClassObject* o = WmiFirst(svc, L"SELECT CurrentBrightness FROM WmiMonitorBrightness WHERE Active=TRUE");
    if (!o) return -1;
    VARIANT v; VariantInit(&v);
    int r = -1;
    if (SUCCEEDED(o->Get(L"CurrentBrightness", 0, &v, nullptr, nullptr))) {
        if (v.vt == VT_UI1) r = v.bVal; else if (v.vt == VT_I4) r = v.lVal;
    }
    VariantClear(&v);
    o->Release();
    return r;
}

static bool WmiSetBrightness(IWbemServices* svc, int b) {
    IWbemClassObject* inst = WmiFirst(svc, L"SELECT * FROM WmiMonitorBrightnessMethods WHERE Active=TRUE");
    if (!inst) return false;
    VARIANT path; VariantInit(&path);
    inst->Get(L"__PATH", 0, &path, nullptr, nullptr);
    inst->Release();
    bool ok = false;
    IWbemClassObject* cls = nullptr;
    BSTR cn = SysAllocString(L"WmiMonitorBrightnessMethods");
    if (SUCCEEDED(svc->GetObject(cn, 0, nullptr, &cls, nullptr))) {
        IWbemClassObject* inDef = nullptr;
        if (SUCCEEDED(cls->GetMethod(L"WmiSetBrightness", 0, &inDef, nullptr)) && inDef) {
            IWbemClassObject* in = nullptr;
            if (SUCCEEDED(inDef->SpawnInstance(0, &in))) {
                VARIANT t; VariantInit(&t); t.vt = VT_I4; t.lVal = 0;
                VARIANT br; VariantInit(&br); br.vt = VT_UI1; br.bVal = (BYTE)b;
                in->Put(L"Timeout", 0, &t, 0);
                in->Put(L"Brightness", 0, &br, 0);
                BSTR mn = SysAllocString(L"WmiSetBrightness");
                ok = SUCCEEDED(svc->ExecMethod(path.bstrVal, mn, 0, nullptr, in, nullptr, nullptr));
                SysFreeString(mn);
                in->Release();
            }
            inDef->Release();
        }
        cls->Release();
    }
    SysFreeString(cn);
    VariantClear(&path);
    return ok;
}

void BrightnessWorker::Run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWbemServices* svc = nullptr;
    for (;;) {
        bool read; int set;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [&] { return stop_ || readReq_ || setReq_ >= 0; });
            if (stop_) break;
            read = readReq_; set = setReq_;
            readReq_ = false; setReq_ = -1;
        }
        if (!svc) svc = WmiConnect();
        if (!svc) { PostMessageW(hwnd_, msg_, (WPARAM)-1, 0); continue; }
        if (set >= 0 && !WmiSetBrightness(svc, set)) { svc->Release(); svc = nullptr; }
        if (read && svc) PostMessageW(hwnd_, msg_, (WPARAM)WmiGetBrightness(svc), 0);
    }
    if (svc) svc->Release();
    CoUninitialize();
}

// =================== Refresh rate ===================
std::wstring TargetDisplay(HWND panel) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < np; i++) {
                auto tech = paths[i].targetInfo.outputTechnology;
                if (tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL ||
                    tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED ||
                    tech == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED) {
                    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
                    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                    sn.header.size = sizeof(sn);
                    sn.header.adapterId = paths[i].sourceInfo.adapterId;
                    sn.header.id = paths[i].sourceInfo.id;
                    if (DisplayConfigGetDeviceInfo(&sn.header) == ERROR_SUCCESS) return sn.viewGdiDeviceName;
                }
            }
        }
    }
    MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(panel, MONITOR_DEFAULTTOPRIMARY), &mi)) return mi.szDevice;
    return L"";
}

std::vector<int> DisplayRates(const std::wstring& dev, int& current) {
    std::vector<int> rates;
    current = 0;
    DEVMODEW cur{}; cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &cur)) return rates;
    current = (int)cur.dmDisplayFrequency;
    DEVMODEW dm{}; dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(dev.c_str(), i, &dm); i++) {
        if (dm.dmPelsWidth == cur.dmPelsWidth && dm.dmPelsHeight == cur.dmPelsHeight &&
            dm.dmBitsPerPel == cur.dmBitsPerPel && dm.dmDisplayFrequency > 1) {
            int hz = (int)dm.dmDisplayFrequency;
            if (std::find(rates.begin(), rates.end(), hz) == rates.end()) rates.push_back(hz);
        }
    }
    std::sort(rates.begin(), rates.end());
    return rates;
}

bool SetDisplayRate(const std::wstring& dev, int hz) {
    DEVMODEW dm{}; dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) return false;
    dm.dmDisplayFrequency = hz;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    LONG r = ChangeDisplaySettingsExW(dev.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY, nullptr);
    Log("Refresh rate %ls -> %d Hz: result %ld", dev.c_str(), hz, r);
    return r == DISP_CHANGE_SUCCESSFUL;
}

// =================== Power mode ===================
static const GUID kOverlayEfficiency  = { 0x961cc777, 0x2547, 0x4f9d, { 0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a } };
static const GUID kOverlayBetterBatt  = { 0x3af9b8d9, 0x7c97, 0x431d, { 0xad, 0x78, 0x34, 0xa8, 0xbf, 0xea, 0x43, 0x9f } };
static const GUID kOverlayPerformance = { 0xded574b5, 0x45a0, 0x4f42, { 0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38 } };
static const GUID kOverlayBalanced    = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

typedef DWORD(WINAPI* PFN_GetOverlay)(GUID*);
typedef DWORD(WINAPI* PFN_SetOverlay)(GUID);

static HMODULE PowrProf() {
    static HMODULE m = LoadLibraryW(L"powrprof.dll");
    return m;
}

int GetPowerMode() {
    auto f = (PFN_GetOverlay)GetProcAddress(PowrProf(), "PowerGetEffectiveOverlayScheme");
    if (!f) return -1;
    GUID g{};
    if (f(&g) != ERROR_SUCCESS) return -1;
    if (IsEqualGUID(g, kOverlayPerformance)) return PM_Performance;
    if (IsEqualGUID(g, kOverlayEfficiency) || IsEqualGUID(g, kOverlayBetterBatt)) return PM_Efficiency;
    return PM_Balanced;
}

bool SetPowerMode(int mode) {
    auto f = (PFN_SetOverlay)GetProcAddress(PowrProf(), "PowerSetActiveOverlayScheme");
    if (!f) return false;
    GUID g = mode == PM_Performance ? kOverlayPerformance : mode == PM_Efficiency ? kOverlayEfficiency : kOverlayBalanced;
    DWORD r = f(g);
    Log("Power mode -> %d: result %lu", mode, r);
    return r == ERROR_SUCCESS;
}

// =================== CPU limit ===================
static const GUID kProcSub    = { 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
static const GUID kFreqMax    = { 0x75b0ae3f, 0xbce0, 0x45a7, { 0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x00 } };
static const GUID kFreqMax1   = { 0x75b0ae3f, 0xbce0, 0x45a7, { 0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x01 } };

static std::wstring GuidStr(const GUID& g) {
    wchar_t b[64]; StringFromGUID2(g, b, 64); return b;
}

void RestoreCpuLimitIfDirty() {
    if (!RegGetDword(L"CpuDirty", 0)) return;
    GUID scheme{};
    std::wstring s = RegGetString(L"CpuScheme", L"");
    if (s.empty() || FAILED(CLSIDFromString(s.c_str(), &scheme))) { RegSetDword(L"CpuDirty", 0); return; }
    const GUID* ids[2] = { &kFreqMax, &kFreqMax1 };
    const wchar_t* names[2][2] = { { L"CpuAc0", L"CpuDc0" }, { L"CpuAc1", L"CpuDc1" } };
    for (int i = 0; i < 2; i++) {
        PowerWriteACValueIndex(nullptr, &scheme, &kProcSub, ids[i], RegGetDword(names[i][0], 0));
        PowerWriteDCValueIndex(nullptr, &scheme, &kProcSub, ids[i], RegGetDword(names[i][1], 0));
    }
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) == ERROR_SUCCESS) {
        if (IsEqualGUID(*active, scheme)) PowerSetActiveScheme(nullptr, active);
        LocalFree(active);
    }
    RegSetDword(L"CpuDirty", 0);
    Log("CPU limit: original power plan values restored");
}

bool ApplyCpuLimit(int mhz) {
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS) return false;
    GUID scheme = *active;
    LocalFree(active);

    // If we changed another plan before, put that one back first.
    if (RegGetDword(L"CpuDirty", 0) && (mhz == 0 || RegGetString(L"CpuScheme", L"") != GuidStr(scheme)))
        RestoreCpuLimitIfDirty();
    if (mhz == 0) return true;

    const GUID* ids[2] = { &kFreqMax, &kFreqMax1 };
    if (!RegGetDword(L"CpuDirty", 0)) {
        const wchar_t* names[2][2] = { { L"CpuAc0", L"CpuDc0" }, { L"CpuAc1", L"CpuDc1" } };
        for (int i = 0; i < 2; i++) {
            DWORD ac = 0, dc = 0;
            PowerReadACValueIndex(nullptr, &scheme, &kProcSub, ids[i], &ac);
            PowerReadDCValueIndex(nullptr, &scheme, &kProcSub, ids[i], &dc);
            RegSetDword(names[i][0], ac);
            RegSetDword(names[i][1], dc);
        }
        RegSetString(L"CpuScheme", GuidStr(scheme));
        RegSetDword(L"CpuDirty", 1);
    }
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        ok &= PowerWriteACValueIndex(nullptr, &scheme, &kProcSub, ids[i], mhz) == ERROR_SUCCESS;
        ok &= PowerWriteDCValueIndex(nullptr, &scheme, &kProcSub, ids[i], mhz) == ERROR_SUCCESS;
    }
    PowerSetActiveScheme(nullptr, &scheme);
    Log("CPU limit %d MHz on %ls: %s", mhz, GuidStr(scheme).c_str(), ok ? "ok" : "partly failed");
    return ok;
}

// =================== Autostart ===================
static bool RunHidden(const std::wstring& cmd, DWORD& exitCode) {
    STARTUPINFOW si{ sizeof(si) }; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    if (!CreateProcessW(nullptr, &c[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 15000);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}

bool AutostartEnabled() {
    DWORD code = 1;
    return RunHidden(L"schtasks.exe /Query /TN \"WinMaxPanel\"", code) && code == 0;
}

bool SetAutostart(bool on) {
    DWORD code = 1;
    if (!on) return RunHidden(L"schtasks.exe /Delete /TN \"WinMaxPanel\" /F", code) && code == 0;
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    // XML so the task also starts on battery and never times out.
    std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"<Triggers><LogonTrigger><Enabled>true</Enabled></LogonTrigger></Triggers>\r\n"
        L"<Principals><Principal id=\"Author\"><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
        L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
        L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
        L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority><AllowHardTerminate>true</AllowHardTerminate></Settings>\r\n"
        L"<Actions Context=\"Author\"><Exec><Command>\"" + std::wstring(exe) + L"\"</Command></Exec></Actions>\r\n"
        L"</Task>\r\n";
    std::wstring path = AppDataDir() + L"\\task.xml";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w; WORD bom = 0xFEFF;
    WriteFile(f, &bom, 2, &w, nullptr);
    WriteFile(f, xml.c_str(), (DWORD)(xml.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(f);
    bool ok = RunHidden(L"schtasks.exe /Create /TN \"WinMaxPanel\" /XML \"" + path + L"\" /F", code) && code == 0;
    DeleteFileW(path.c_str());
    Log("Autostart %s: %s", on ? "enable" : "disable", ok ? "ok" : "failed");
    return ok;
}

// =================== Conflicts ===================
bool GpdToolRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (!_wcsicmp(pe.szExeFile, L"GPDToolService.exe") || !_wcsicmp(pe.szExeFile, L"GPDTool.exe")) { found = true; break; }
    }
    CloseHandle(snap);
    return found;
}
