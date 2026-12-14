#include "kbfilter.h"

namespace {
HHOOK g_hook = nullptr;
unsigned g_blocked = 0;
std::atomic<bool> g_passEsc{ false };

LRESULT CALLBACK HookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto& k = *(KBDLLHOOKSTRUCT*)lp;
        bool escForPanel = k.vkCode == VK_ESCAPE && g_passEsc;
        if (!(k.flags & LLKHF_INJECTED) && !escForPanel) { g_blocked++; return 1; }   // physical key: drop it
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}
} // namespace

void KeyboardFilter::SetEscapePasses(bool on) { g_passEsc = on; }

bool KeyboardFilter::Lock() {
    if (running_) return true;
    ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    hookOk_ = false;
    running_ = true;
    th_ = std::thread([this] { Run(); });
    WaitForSingleObject(ready_, 3000);
    CloseHandle(ready_); ready_ = nullptr;
    if (!hookOk_) { Unlock(); return false; }
    return true;
}

void KeyboardFilter::Unlock() {
    if (!th_.joinable()) { running_ = false; return; }
    DWORD tid = threadId_;
    if (tid) PostThreadMessageW(tid, WM_QUIT, 0, 0);
    th_.join();
    running_ = false;
}

// The hook runs on its own thread with its own message loop, so painting or hardware work on the
// UI thread can never delay key handling (Windows drops a hook that answers too slowly).
void KeyboardFilter::Run() {
    MSG m;
    PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);   // create the message queue before reporting ready
    threadId_ = GetCurrentThreadId();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    g_blocked = 0;
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, GetModuleHandleW(nullptr), 0);
    hookOk_ = g_hook != nullptr;
    if (hookOk_) Log("Keyboard locked: physical keyboards blocked");
    else Log("Keyboard lock failed: could not install the hook (error %lu)", GetLastError());
    SetEvent(ready_);

    if (hookOk_) {
        while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
        UnhookWindowsHookEx(g_hook);
        g_hook = nullptr;
        Log("Keyboard unlocked: %u key events blocked", g_blocked);
    }
    threadId_ = 0;
}
