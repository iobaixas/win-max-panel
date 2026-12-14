#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <cstdint>

// Resource ids (kept in sync with res/app.rc)
#define IDR_LPCIO     101
#define IDR_AMDFAM17  102
#define IDR_RYZENSMU  103

void LogInit();
void Log(const char* fmt, ...);
std::wstring AppDataDir();

// Settings live in HKCU\Software\WinMaxPanel
DWORD RegGetDword(const wchar_t* name, DWORD def);
void RegSetDword(const wchar_t* name, DWORD v);
bool RegHasValue(const wchar_t* name);
void RegDeleteVal(const wchar_t* name);
std::wstring RegGetString(const wchar_t* name, const std::wstring& def);
void RegSetString(const wchar_t* name, const std::wstring& v);

// Simple named mutex shared with other hardware tools (LibreHardwareMonitor convention).
class GlobalMutex {
public:
    explicit GlobalMutex(const wchar_t* name);
    ~GlobalMutex();
    bool Lock(DWORD ms);
    void Unlock();
private:
    HANDLE h_ = nullptr;
};

struct MutexGuard {
    GlobalMutex& m; bool ok;
    MutexGuard(GlobalMutex& mm, DWORD ms) : m(mm), ok(mm.Lock(ms)) {}
    ~MutexGuard() { if (ok) m.Unlock(); }
};
