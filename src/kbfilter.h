#pragma once
#include "common.h"
#include <thread>
#include <atomic>

// Keyboard lock: while locked, key presses from every physical keyboard are dropped. Keys sent by
// software (on-screen keyboard, other tools) still pass; mouse, touch and controller are untouched.
//
// Why all keyboards: Windows will not disable the Win Max 2 keyboard (internal PS/2, ACPI\MSFT0001),
// and a low-level hook is called before Windows says which keyboard a key came from, so the hook
// cannot single out the built-in one. The hook exists only while locked; if the app dies, Windows
// removes it, so the keyboard can never stay locked.
class KeyboardFilter {
public:
    ~KeyboardFilter() { Unlock(); }
    bool Lock();       // false if the hook could not be installed
    void Unlock();
    bool Locked() const { return running_; }
    // While the panel is open, Esc passes so it can close the panel.
    static void SetEscapePasses(bool on);

private:
    void Run();
    std::thread th_;
    std::atomic<bool> running_{ false };
    std::atomic<DWORD> threadId_{ 0 };
    HANDLE ready_ = nullptr;
    bool hookOk_ = false;
};
