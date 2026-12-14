#pragma once
#include "common.h"
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <condition_variable>

// Which input devices to turn off while the lid is closed ([LidClosed] in config.ini).
struct LidConfig {
    bool enabled = true;
    // Device instance paths, or their start: "HID\GXTP7385&COL01" matches "HID\GXTP7385&COL01\4&...".
    std::vector<std::wstring> devices;
};

struct DetectedDevice { std::wstring path, kind; };

enum class LidState { Unknown, Open, Closed };

struct LidStatus {
    LidState state = LidState::Unknown;
    int devicesOff = 0;                   // devices this app has turned off right now
    bool lastOk = true;
};

// Turns the configured devices off while the lid is closed and back on when it opens.
// Device changes run on their own thread: each one takes up to a second.
class LidGuard {
public:
    void Start(HWND notify, UINT msg);    // posts msg to notify after each change, for repainting
    void Stop();                          // turns back on everything this app turned off
    void SetConfig(const LidConfig& c);
    void OnLid(bool closed);              // from GUID_LIDSWITCH_STATE_CHANGE
    void Recheck();                       // re-apply (devices re-appeared, after resume)
    LidStatus Status();

    // At startup: turn back on devices a previous run left off (crash). Synchronous.
    static void RestoreLeftovers();
    // For --selftest: the devices the config matches, one per line.
    static std::wstring Describe(const LidConfig& c);
    // Built-in touch screen, pen and touch pad, as short paths (without the last, location part).
    // Used to fill Devices= the first time.
    static std::vector<DetectedDevice> DetectTouchDevices();

private:
    void Run();
    void Apply(bool shouldBeOff, const LidConfig& c);

    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false, dirty_ = false;
    LidConfig cfg_;
    LidStatus st_;
    HWND notify_ = nullptr;
    UINT msg_ = 0;
};
