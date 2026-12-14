#pragma once
#include "common.h"
#include "hw.h"
#include "config.h"
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>

enum class FanMode { Builtin = 0, Quiet = 1, Balance = 2 };

struct Readings {
    bool hwOk = false, smuOk = false, ecOk = false;
    bool haveTemp = false;  float tempC = 0;
    bool haveRpm = false;   int rpm = 0;
    bool havePm = false;    float powerW = 0, tdpLimitW = 0;
    bool fanFailsafe = false;   // curve stopped because temperature could not be read
    int fanPercent = -1;        // current app-driven duty, -1 when builtin
    bool lastTdpOk = true;
};

// Owns the hardware and runs on its own thread, so the UI never waits on hardware.
class Controller {
public:
    void Start(int tdpW, FanMode fan);
    void Stop();                      // hands the fan back to the EC
    void SetTdp(int watts);
    void SetFan(FanMode m);
    void SetCurves(const FanCurve& quiet, const FanCurve& balance);
    void SetPanelVisible(bool v);
    void OnPowerEvent();              // AC change, power mode/plan change: re-apply TDP soon
    void OnSuspend();
    void OnResume();
    Readings Get();
    void EmergencyFanAuto();          // best effort, from crash handler

private:
    void Run();
    int CurveTarget(FanMode m, float temp);

    using clock = std::chrono::steady_clock;
    std::thread th_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool visible_ = false;
    bool suspended_ = false;
    bool resumed_ = false;
    bool powerEvent_ = false;
    bool tdpDirty_ = true, fanDirty_ = true;
    int tdpW_ = 18;
    FanMode fan_ = FanMode::Builtin;
    FanCurve quiet_ = Config().quiet, balance_ = Config().balance;
    Readings rd_;
    Hardware hw_;
};
