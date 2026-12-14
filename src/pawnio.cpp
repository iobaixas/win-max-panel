#include "pawnio.h"

typedef HRESULT(__stdcall* PFN_open)(PHANDLE);
typedef HRESULT(__stdcall* PFN_load)(HANDLE, const UCHAR*, SIZE_T);
typedef HRESULT(__stdcall* PFN_exec)(HANDLE, PCSTR, const ULONG64*, SIZE_T, PULONG64, SIZE_T, PSIZE_T);
typedef HRESULT(__stdcall* PFN_close)(HANDLE);

static PFN_open  p_open;
static PFN_load  p_load;
static PFN_exec  p_exec;
static PFN_close p_close;

static std::wstring HrText(HRESULT hr) {
    wchar_t b[32]; swprintf(b, 32, L"0x%08lX", (unsigned long)hr); return b;
}

bool PawnLibLoad(std::wstring& err) {
    if (p_exec) return true;
    wchar_t path[MAX_PATH]; DWORD sz = sizeof(path);
    std::wstring dir;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PawnIO",
                     L"InstallLocation", RRF_RT_REG_SZ, nullptr, path, &sz) == ERROR_SUCCESS && path[0]) {
        dir = path;
    } else {
        ExpandEnvironmentStringsW(L"%ProgramFiles%\\PawnIO", path, MAX_PATH);
        dir = path;
    }
    if (!dir.empty() && dir.back() != L'\\') dir += L'\\';
    HMODULE m = LoadLibraryExW((dir + L"PawnIOLib.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { err = L"PawnIOLib.dll not found in " + dir + L" (is PawnIO installed?)"; return false; }
    p_open  = (PFN_open)GetProcAddress(m, "pawnio_open");
    p_load  = (PFN_load)GetProcAddress(m, "pawnio_load");
    p_exec  = (PFN_exec)GetProcAddress(m, "pawnio_execute");
    p_close = (PFN_close)GetProcAddress(m, "pawnio_close");
    if (!p_open || !p_load || !p_exec || !p_close) { err = L"PawnIOLib.dll is missing exports"; p_exec = nullptr; return false; }
    return true;
}

bool PawnModule::Open(const void* blob, size_t size, std::wstring& err) {
    Close();
    if (!p_exec && !PawnLibLoad(err)) return false;
    HANDLE h = nullptr;
    HRESULT hr = p_open(&h);
    if (FAILED(hr) || !h) { err = L"pawnio_open failed " + HrText(hr); return false; }
    hr = p_load(h, (const UCHAR*)blob, size);
    if (FAILED(hr)) { err = L"pawnio_load failed " + HrText(hr); p_close(h); return false; }
    h_ = h;
    return true;
}

HRESULT PawnModule::Exec(const char* fn, const ULONG64* in, size_t inN, ULONG64* out, size_t outN, size_t* returned) {
    if (!h_) return E_HANDLE;
    ULONG64 dummy = 0;
    SIZE_T ret = 0;
    HRESULT hr = p_exec(h_, fn, in ? in : &dummy, in ? inN : 0, out ? out : &dummy, out ? outN : 0, &ret);
    if (returned) *returned = ret;
    return hr;
}

void PawnModule::Close() {
    if (h_) { p_close(h_); h_ = nullptr; }
}
