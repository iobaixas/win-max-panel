#pragma once
#include "common.h"
#include <vector>
#include <thread>
#include <mutex>
#include <condition_variable>

// ---- Volume (default playback device) ----
int  GetVolumePercent();          // -1 if unavailable
void SetVolumePercent(int v);

// ---- Brightness (WMI, built-in panel), on its own thread because WMI can be slow ----
class BrightnessWorker {
public:
    void Start(HWND notify, UINT msg);   // posts msg with wParam = brightness (or -1)
    void Stop();
    void RequestRead();
    void Set(int v);
private:
    void Run();
    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false, readReq_ = false;
    int setReq_ = -1;
    HWND hwnd_ = nullptr; UINT msg_ = 0;
};

// ---- Display refresh rate ----
std::wstring TargetDisplay(HWND panel);  // built-in panel if active, else the panel's monitor
std::vector<int> DisplayRates(const std::wstring& dev, int& current);
bool SetDisplayRate(const std::wstring& dev, int hz);

// ---- Windows power mode (Settings > Power > Power mode) ----
enum PowerMode { PM_Efficiency = 0, PM_Balanced = 1, PM_Performance = 2 };
int  GetPowerMode();               // -1 if unavailable
bool SetPowerMode(int mode);

// ---- CPU max frequency (power plan setting, restored on exit) ----
bool ApplyCpuLimit(int mhz);       // 0 = no limit (restores the original values)
void RestoreCpuLimitIfDirty();

// ---- Built-in keyboard lock (disables the GPD keyboard device) ----

// ---- Autostart (Task Scheduler, highest privileges, works on battery) ----
bool AutostartEnabled();
bool SetAutostart(bool on);

// ---- Conflicting software ----
bool GpdToolRunning();
