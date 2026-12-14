#include "gamepad.h"
#include <xinput.h>
#include <chrono>

using namespace std::chrono;

void Gamepad::Start(HWND hwnd, UINT msg) {
    hwnd_ = hwnd; msg_ = msg;
    th_ = std::thread([this] { Run(); });
}
void Gamepad::Stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
}

struct Repeat {
    bool held = false;
    steady_clock::time_point next{};
    // true when the command should fire (first press, then auto-repeat)
    bool Update(bool down, steady_clock::time_point now, int firstMs = 400, int repeatMs = 120) {
        if (!down) { held = false; return false; }
        if (!held) { held = true; next = now + milliseconds(firstMs); return true; }
        if (now >= next) { next = now + milliseconds(repeatMs); return true; }
        return false;
    }
};

void Gamepad::Run() {
    int slot = -1;
    auto lastScan = steady_clock::now() - seconds(10);
    steady_clock::time_point comboStart{};
    bool comboDown = false, comboFired = false;
    WORD prevButtons = 0;
    Repeat up, down, left, right, rsUp, rsDown;
    bool rsLeftHeld = false, rsRightHeld = false;

    while (!stop_) {
        auto now = steady_clock::now();
        bool active = active_;
        if (slot < 0) {
            if (now - lastScan >= seconds(3)) {
                lastScan = now;
                for (DWORD i = 0; i < XUSER_MAX_COUNT; i++) {
                    XINPUT_STATE s{};
                    if (XInputGetState(i, &s) == ERROR_SUCCESS) { slot = (int)i; Log("Controller found in slot %d", slot); break; }
                }
            }
            Sleep(100);
            continue;
        }
        XINPUT_STATE s{};
        if (XInputGetState(slot, &s) != ERROR_SUCCESS) { slot = -1; Log("Controller disconnected"); continue; }
        const XINPUT_GAMEPAD& g = s.Gamepad;
        WORD b = g.wButtons;

        // Open/close combo
        WORD cm = comboButtons_; bool clt = comboLt_, crt = comboRt_;
        bool combo = (cm || clt || crt) && (b & cm) == cm &&
                     (!clt || g.bLeftTrigger > 128) && (!crt || g.bRightTrigger > 128);
        if (combo) {
            if (!comboDown) { comboDown = true; comboStart = now; comboFired = false; }
            else if (!comboFired && now - comboStart >= milliseconds(comboHold_.load())) {
                comboFired = true;
                PostMessageW(hwnd_, msg_, PAD_TOGGLE, 0);
            }
        } else comboDown = false;

        if (active && !combo) {
            const float t = 0.5f * 32767;
            bool lu = g.sThumbLY > t, ld = g.sThumbLY < -t, ll = g.sThumbLX < -t, lr = g.sThumbLX > t;
            if (up.Update((b & XINPUT_GAMEPAD_DPAD_UP) || lu, now)) PostMessageW(hwnd_, msg_, PAD_UP, 0);
            if (down.Update((b & XINPUT_GAMEPAD_DPAD_DOWN) || ld, now)) PostMessageW(hwnd_, msg_, PAD_DOWN, 0);
            if (left.Update((b & XINPUT_GAMEPAD_DPAD_LEFT) || ll, now, 400, 80)) PostMessageW(hwnd_, msg_, PAD_LEFT, 0);
            if (right.Update((b & XINPUT_GAMEPAD_DPAD_RIGHT) || lr, now, 400, 80)) PostMessageW(hwnd_, msg_, PAD_RIGHT, 0);
            if ((b & XINPUT_GAMEPAD_A) && !(prevButtons & XINPUT_GAMEPAD_A)) PostMessageW(hwnd_, msg_, PAD_A, 0);
            if ((b & XINPUT_GAMEPAD_B) && !(prevButtons & XINPUT_GAMEPAD_B)) PostMessageW(hwnd_, msg_, PAD_B, 0);
            const float rt = 0.6f * 32767;
            bool rl = g.sThumbRX < -rt, rr = g.sThumbRX > rt;
            if (rl && !rsLeftHeld) PostMessageW(hwnd_, msg_, PAD_RS_LEFT, 0);
            if (rr && !rsRightHeld) PostMessageW(hwnd_, msg_, PAD_RS_RIGHT, 0);
            rsLeftHeld = rl; rsRightHeld = rr;
            if (rsUp.Update(g.sThumbRY > rt, now, 300, 100)) PostMessageW(hwnd_, msg_, PAD_RS_UP, 0);
            if (rsDown.Update(g.sThumbRY < -rt, now, 300, 100)) PostMessageW(hwnd_, msg_, PAD_RS_DOWN, 0);
        } else {
            // Not navigating: reset so a held stick does not fire when the panel opens.
            up = down = left = right = rsUp = rsDown = Repeat{};
            rsLeftHeld = g.sThumbRX < -0.6f * 32767; rsRightHeld = g.sThumbRX > 0.6f * 32767;
        }
        prevButtons = b;
        Sleep(active ? 16 : 50);
    }
}
