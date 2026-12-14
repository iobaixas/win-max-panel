#include "common.h"
#include <shlobj.h>
#include <aclapi.h>
#include <cstdio>
#include <cstdarg>
#include <mutex>

static std::mutex g_logMu;
static FILE* g_log = nullptr;
static const wchar_t* kRegKey = L"Software\\WinMaxPanel";

std::wstring AppDataDir() {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) { r = p; CoTaskMemFree(p); }
    r += L"\\WinMaxPanel";
    CreateDirectoryW(r.c_str(), nullptr);
    return r;
}

void LogInit() {
    std::wstring f = AppDataDir() + L"\\log.txt";
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > 1000000)) {
        std::wstring o = f + L".old";
        MoveFileExW(f.c_str(), o.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    g_log = _wfopen(f.c_str(), L"a");
}

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> l(g_logMu);
    if (!g_log) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(g_log, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

DWORD RegGetDword(const wchar_t* name, DWORD def) {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS) return v;
    return def;
}
void RegSetDword(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_DWORD, &v, sizeof(v));
}
bool RegHasValue(const wchar_t* name) {
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}
void RegDeleteVal(const wchar_t* name) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegKey, name);
}
std::wstring RegGetString(const wchar_t* name, const std::wstring& def) {
    wchar_t buf[512]; DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS) return buf;
    return def;
}
void RegSetString(const wchar_t* name, const std::wstring& v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

GlobalMutex::GlobalMutex(const wchar_t* name) {
    // Other tools create these mutexes too; open theirs if it already exists.
    h_ = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, name);
    if (!h_) {
        // Allow every user to share it, so a non-elevated tool can also synchronise.
        SECURITY_DESCRIPTOR sd;
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        SetSecurityDescriptorDacl(&sd, TRUE, nullptr, FALSE);
        SECURITY_ATTRIBUTES sa{ sizeof(sa), &sd, FALSE };
        h_ = CreateMutexW(&sa, FALSE, name);
    }
    if (!h_) Log("Could not create mutex %ls (error %lu)", name, GetLastError());
}
GlobalMutex::~GlobalMutex() { if (h_) CloseHandle(h_); }
bool GlobalMutex::Lock(DWORD ms) {
    if (!h_) return true; // no mutex available: proceed unsynchronised
    DWORD r = WaitForSingleObject(h_, ms);
    return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
}
void GlobalMutex::Unlock() { if (h_) ReleaseMutex(h_); }
