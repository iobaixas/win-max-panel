#include "controller.h"
#include <algorithm>

using namespace std::chrono;

void Controller::Start(int tdpW, FanMode fan) {
    tdpW_ = tdpW;
    fan_ = fan;
    th_ = std::thread([this] { Run(); });
}

void Controller::Stop() {
    { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}

void Controller::SetTdp(int w) {
    { std::lock_guard<std::mutex> l(mu_); tdpW_ = w; tdpDirty_ = true; }
    cv_.notify_all();
}
void Controller::SetFan(FanMode m) {
    { std::lock_guard<std::mutex> l(mu_); fan_ = m; fanDirty_ = true; }
    cv_.notify_all();
}
void Controller::SetPanelVisible(bool v) {
    { std::lock_guard<std::mutex> l(mu_); visible_ = v; }
    cv_.notify_all();
}
void Controller::OnPowerEvent() {
    { std::lock_guard<std::mutex> l(mu_); powerEvent_ = true; }
    cv_.notify_all();
}
void Controller::OnSuspend() {
    { std::lock_guard<std::mutex> l(mu_); suspended_ = true; }
    cv_.notify_all();
}
void Controller::OnResume() {
    { std::lock_guard<std::mutex> l(mu_); suspended_ = false; resumed_ = true; }
    cv_.notify_all();
}
Readings Controller::Get() {
    std::lock_guard<std::mutex> l(mu_);
    return rd_;
}
void Controller::EmergencyFanAuto() {
    // Called from the crash handler: no locking, best effort.
    hw_.FanAuto();
}

// Fan curves copied from GPDTool for the Win Max 2 2025 (model G1619-05), 30..100 C.
// Curves come from config.ini; the defaults are GPDTool's (Quiet 30:10 80:60 100:100, Balance 30:20 90:80 100:100).
int Controller::CurveTarget(FanMode m, float temp) {
    std::lock_guard<std::mutex> l(mu_);
    if (m == FanMode::Quiet) return CurveEval(quiet_, temp);
    if (m == FanMode::Balance) return CurveEval(balance_, temp);
    return 0;
}

void Controller::SetCurves(const FanCurve& quiet, const FanCurve& balance) {
    std::lock_guard<std::mutex> l(mu_);
    quiet_ = quiet; balance_ = balance;   // picked up at the next 1 s evaluation
}

void Controller::Run() {
    bool hwOk = hw_.Init();
    {
        std::lock_guard<std::mutex> l(mu_);
        rd_.hwOk = hwOk; rd_.smuOk = hw_.SmuOk(); rd_.ecOk = hw_.EcOk();
    }
    Log("Hardware init: smu=%d ec=%d", hw_.SmuOk(), hw_.EcOk());
    hw_.FanInitRegisters();

    auto now = clock::now();
    auto nextTdp = now, followupTdp = clock::time_point::max();
    auto nextEval = now, nextRamp = now, nextRead = now, nextAssert = now;
    auto quietUntil = now;
    FanMode activeFan = FanMode::Builtin;   // what the hardware is currently set to
    bool fanManual = false;
    int targetPct = 0, curPct = -1;
    bool lowerPending = false;
    clock::time_point lowerSince{};
    int tempFails = 0;
    float lastTemp = 65.0f;
    int appliedTdp = -1;
    bool wasSuspended = false;
    bool resumeInit = false;
    auto fanCheckAt = clock::time_point::max();

    for (;;) {
        int tdpW; FanMode fan; bool visible, suspended, resumed, powerEvent, tdpDirty, fanDirty;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (stop_) break;
            tdpW = tdpW_; fan = fan_; visible = visible_; suspended = suspended_;
            resumed = resumed_; powerEvent = powerEvent_; tdpDirty = tdpDirty_; fanDirty = fanDirty_;
            resumed_ = powerEvent_ = tdpDirty_ = fanDirty_ = false;
        }
        now = clock::now();

        if (suspended) {
            if (!wasSuspended) {
                // Going to sleep: hand the fan back to the EC and stay off the hardware.
                if (fanManual) { hw_.FanAuto(); fanManual = false; }
                activeFan = FanMode::Builtin; curPct = -1;
                wasSuspended = true;
                Log("Suspend: fan returned to builtin, hardware access paused");
            }
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait_for(l, seconds(5));
            continue;
        }
        if (resumed || wasSuspended) {
            wasSuspended = false;
            quietUntil = now + seconds(5);
            nextTdp = quietUntil;
            followupTdp = quietUntil + seconds(5);
            fanDirty = true;
            resumeInit = true;
            Log("Resume: re-applying settings after 5 s");
        }
        if (tdpDirty) nextTdp = now;
        if (powerEvent) { nextTdp = std::min(nextTdp, now + milliseconds(500)); followupTdp = now + seconds(3); }

        if (now >= quietUntil) {
            if (resumeInit) { hw_.FanInitRegisters(); resumeInit = false; }
            // ---- TDP: re-apply every 15 s and shortly after power events ----
            if (now >= nextTdp || now >= followupTdp) {
                bool ok = hw_.SetTdpW(tdpW);
                if (tdpW != appliedTdp) {
                    // Read the limits back from the chip once per change, so the log shows they took effect.
                    PmData pm;
                    if (hw_.ReadPm(pm) && pm.ok)
                        Log("TDP set to %d W: %s; chip reports STAPM %.1f, fast %.1f, slow %.1f W", tdpW, ok ? "ok" : "failed", pm.stapmLimit, pm.fastLimit, pm.slowLimit);
                    else Log("TDP set to %d W: %s", tdpW, ok ? "ok" : "failed");
                    appliedTdp = tdpW;
                }
                { std::lock_guard<std::mutex> l(mu_); rd_.lastTdpOk = ok; }
                nextTdp = now + seconds(15);
                if (now >= followupTdp) {
                    followupTdp = clock::time_point::max();
                    PmData pm;
                    if (hw_.ReadPm(pm) && pm.ok)
                        Log("Power event: TDP %d W re-applied; chip reports STAPM %.1f, fast %.1f, slow %.1f W", tdpW, pm.stapmLimit, pm.fastLimit, pm.slowLimit);
                }
            }

            // ---- Fan mode change ----
            if (fanDirty || fan != activeFan) {
                if (fan == FanMode::Builtin) {
                    if (fanManual || fanDirty) hw_.FanAuto();
                    fanManual = false; curPct = -1;
                    Log("Fan: builtin (EC automatic)");
                } else {
                    float t;
                    if (hw_.ReadTempC(t)) { lastTemp = t; tempFails = 0; }
                    targetPct = CurveTarget(fan, lastTemp);
                    curPct = targetPct;                 // start at the curve value, then follow it
                    fanManual = hw_.FanDuty(curPct);
                    lowerPending = false;
                    nextEval = now + seconds(1); nextRamp = now + milliseconds(200); nextAssert = now + seconds(5);
                    Log("Fan: %s curve, %.0f C -> %d%%%s", fan == FanMode::Quiet ? "Quiet" : "Balance", lastTemp, curPct, fanManual ? "" : " (EC write failed)");
                }
                activeFan = fan;
                fanCheckAt = now + seconds(5);
                { std::lock_guard<std::mutex> l(mu_); rd_.fanFailsafe = false; }
            }

            // ---- Fan curve ----
            if (activeFan != FanMode::Builtin) {
                if (now >= nextEval) {
                    float t;
                    if (hw_.ReadTempC(t)) {
                        lastTemp = t;
                        if (tempFails >= 3) Log("Fan: temperature readable again, resuming curve");
                        tempFails = 0;
                        int tgt = CurveTarget(activeFan, t);
                        if (tgt > targetPct) { targetPct = tgt; lowerPending = false; }
                        else if (tgt < targetPct) {
                            // Only slow down after the lower target held for 3 seconds.
                            if (!lowerPending) { lowerPending = true; lowerSince = now; }
                            else if (now - lowerSince >= seconds(3)) { targetPct = tgt; lowerPending = false; }
                        } else lowerPending = false;
                        { std::lock_guard<std::mutex> l(mu_); rd_.fanFailsafe = false; }
                    } else if (++tempFails == 3) {
                        Log("Fan: temperature unreadable 3 times, handing fan back to builtin");
                        hw_.FanAuto(); fanManual = false; curPct = -1;
                        std::lock_guard<std::mutex> l(mu_); rd_.fanFailsafe = true;
                    }
                    nextEval = now + seconds(1);
                }
                if (tempFails < 3 && now >= nextRamp) {
                    if (curPct < 0) curPct = targetPct;
                    int diff = std::abs(targetPct - curPct);
                    int step = diff > 15 ? 5 : (diff > 5 ? 2 : 1);
                    int newPct = curPct;
                    if (curPct < targetPct) newPct = std::min(curPct + step, targetPct);
                    else if (curPct > targetPct) newPct = std::max(curPct - step, targetPct);
                    if (newPct != curPct || !fanManual || now >= nextAssert) {
                        // Writing periodically also re-asserts manual mode if the EC reset it.
                        fanManual = hw_.FanDuty(newPct);
                        nextAssert = now + seconds(5);
                    }
                    curPct = newPct;
                    nextRamp = now + milliseconds(200);
                }
            }

            // ---- One log line 5 s after a fan mode change, to confirm the EC followed ----
            if (now >= fanCheckAt) {
                fanCheckAt = clock::time_point::max();
                int rpm = -1; uint8_t man = 0, pwm = 0; float t = 0;
                hw_.ReadFanRpm(rpm); hw_.ReadEc(0x0275, man); hw_.ReadEc(0x1809, pwm); hw_.ReadTempC(t);
                Log("Fan check: %.1f C, app duty %d%%, EC manual=%u duty=%u/184, %d rpm", t, curPct, man, pwm, rpm);
            }

            // ---- Live readings while the panel is open ----
            if (visible && now >= nextRead) {
                Readings r;
                {
                    std::lock_guard<std::mutex> l(mu_);
                    r = rd_;
                }
                float t;
                r.haveTemp = hw_.ReadTempC(t);
                if (r.haveTemp) r.tempC = t;
                int rpm;
                r.haveRpm = hw_.ReadFanRpm(rpm);
                if (r.haveRpm) r.rpm = rpm;
                PmData pm;
                r.havePm = hw_.ReadPm(pm) && pm.ok;
                if (r.havePm) {
                    r.powerW = pm.fastValue > 0 ? pm.fastValue : pm.stapmValue;
                    r.tdpLimitW = pm.stapmLimit;
                    if (!r.haveTemp && pm.tctl > 1) { r.haveTemp = true; r.tempC = pm.tctl; }
                }
                r.fanPercent = activeFan == FanMode::Builtin ? -1 : curPct;
                {
                    std::lock_guard<std::mutex> l(mu_);
                    bool fs = rd_.fanFailsafe, tok = rd_.lastTdpOk;
                    rd_ = r; rd_.fanFailsafe = fs; rd_.lastTdpOk = tok;
                }
                nextRead = now + seconds(1);
            }
        }

        // ---- Sleep until the next deadline ----
        auto wake = nextTdp;
        if (followupTdp < wake) wake = followupTdp;
        if (fanCheckAt < wake) wake = fanCheckAt;
        if (activeFan != FanMode::Builtin) { wake = std::min(wake, nextEval); if (tempFails < 3) wake = std::min(wake, nextRamp); }
        if (visible) wake = std::min(wake, nextRead);
        if (quietUntil > now) wake = std::max(wake, quietUntil);
        std::unique_lock<std::mutex> l(mu_);
        if (!stop_ && !tdpDirty_ && !fanDirty_ && !powerEvent_ && !resumed_ && (visible_ == visible) && (suspended_ == suspended))
            cv_.wait_until(l, wake);
    }

    // Shutdown: never leave the fan in manual mode.
    if (fanManual || activeFan != FanMode::Builtin) {
        hw_.FanAuto();
        Log("Exit: fan returned to builtin");
    }
}
