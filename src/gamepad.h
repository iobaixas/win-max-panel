#pragma once
#include "common.h"
#include <thread>
#include <atomic>
#include <string>
#include <xinput.h>

// Buttons held together to open/close the panel ([Controller] OpenPanel / HoldMs in config.ini).
struct PadCombo {
    WORD buttons = XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START;
    bool lt = false, rt = false;          // triggers count as pressed past halfway
    int holdMs = 500;
    std::wstring text = L"View+Menu";
};

enum PadCmd { PAD_TOGGLE, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_A, PAD_B, PAD_RS_LEFT, PAD_RS_RIGHT, PAD_RS_UP, PAD_RS_DOWN };

// Polls only the connected controller (XInput is slow on empty slots), 20 Hz hidden, 60 Hz when the panel is open.
// Holding the configured combo (default View + Menu, half a second) opens or closes the panel.
class Gamepad {
public:
    void Start(HWND hwnd, UINT msg);
    void Stop();
    void SetActive(bool a) { active_ = a; }
    void SetCombo(const PadCombo& c) { comboButtons_ = c.buttons; comboLt_ = c.lt; comboRt_ = c.rt; comboHold_ = c.holdMs; }
private:
    void Run();
    std::thread th_;
    std::atomic<bool> stop_{ false }, active_{ false };
    std::atomic<WORD> comboButtons_{ XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START };
    std::atomic<bool> comboLt_{ false }, comboRt_{ false };
    std::atomic<int> comboHold_{ 500 };
    HWND hwnd_ = nullptr; UINT msg_ = 0;
};
