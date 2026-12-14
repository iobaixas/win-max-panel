#include "hw.h"
#include <cmath>
#include <cstring>

// ---- SMU (Strix Point) ----
// MP1 mailbox, as used by RyzenAdj for FAM_STRIXPOINT.
static const uint32_t MP1_MSG = 0x3B10928;
static const uint32_t MP1_RSP = 0x3B10978;
static const uint32_t MP1_ARG = 0x3B10998;
// RyzenAdj message ids (values in mW)
static const uint32_t MSG_STAPM = 0x14;
static const uint32_t MSG_FAST  = 0x15;
static const uint32_t MSG_SLOW  = 0x16;
static const uint32_t PSMU_STAPM = 0x31;   // RyzenAdj fallback
// Temperature (Tctl), SMN register used by LibreHardwareMonitor for Zen
static const uint32_t THM_TCON_CUR_TMP = 0x59800;

// ---- EC (Linux gpd-fan, Win Max 2) ----
static const uint16_t EC_ADDR_PORT = 0x4E;
static const uint16_t EC_DATA_PORT = 0x4F;
static const uint16_t EC_MANUAL    = 0x0275;
static const uint16_t EC_RPM       = 0x0218;
static const uint16_t EC_PWM       = 0x1809;
static const int      EC_PWM_MAX   = 184;

static bool LoadRes(int id, const void*& p, size_t& n) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    if (!g) return false;
    p = LockResource(g);
    n = SizeofResource(nullptr, r);
    return p && n;
}

static double NowMs() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return c.QuadPart * 1000.0 / f.QuadPart;
}

bool Hardware::Init() {
    std::wstring err;
    if (!PawnLibLoad(err)) { Log("PawnIO: %ls", err.c_str()); return false; }
    const void* p; size_t n;

    if (LoadRes(IDR_RYZENSMU, p, n) && smu_.Open(p, n, err)) {
        smuOk_ = true;
        ULONG64 cn = 0, ver = 0;
        smu_.Exec("ioctl_get_code_name", nullptr, 0, &cn, 1);
        smu_.Exec("ioctl_get_smu_version", nullptr, 0, &ver, 1);
        Log("RyzenSMU loaded: code name %llu, SMU version 0x%llX", cn, ver);
    } else Log("RyzenSMU module failed: %ls", err.c_str());

    if (LoadRes(IDR_AMDFAM17, p, n) && fam_.Open(p, n, err)) famOk_ = true;
    else Log("AMDFamily17 module failed: %ls", err.c_str());

    if (LoadRes(IDR_LPCIO, p, n) && lpc_.Open(p, n, err)) {
        ULONG64 slot = 1; // slot 1 = ports 0x4E/0x4F
        HRESULT hr = lpc_.Exec("ioctl_select_slot", &slot, 1, nullptr, 0);
        if (SUCCEEDED(hr)) {
            uint8_t m = 0;
            if (EcRead(EC_MANUAL, m)) { ecOk_ = true; Log("EC ok, manual-control register = %u", m); }
            else Log("EC read failed");
        } else Log("LpcIO select slot failed 0x%08lX", (unsigned long)hr);
    } else Log("LpcIO module failed: %ls", err.c_str());

    return smuOk_ || ecOk_;
}

bool Hardware::SmnRead(uint32_t addr, uint32_t& v) {
    ULONG64 in = addr, out = 0;
    if (FAILED(smu_.Exec("ioctl_read_smu_register", &in, 1, &out, 1))) return false;
    v = (uint32_t)out;
    return true;
}
bool Hardware::SmnWrite(uint32_t addr, uint32_t v) {
    ULONG64 in[2] = { addr, v };
    return SUCCEEDED(smu_.Exec("ioctl_write_smu_register", in, 2, nullptr, 0));
}

bool Hardware::Mp1Send(uint32_t msg, uint32_t arg, uint32_t& rsp) {
    rsp = 0;
    MutexGuard g(pci_, 200);
    if (!g.ok) { Log("SMU: PCI mutex busy"); return false; }
    // Wait until the mailbox is idle (response register non-zero).
    double t0 = NowMs();
    uint32_t r = 0;
    do { if (!SmnRead(MP1_RSP, r)) return false; } while (r == 0 && NowMs() - t0 < 50);
    if (!SmnWrite(MP1_RSP, 0)) return false;
    if (!SmnWrite(MP1_ARG, arg)) return false;
    for (int i = 1; i < 6; i++) SmnWrite(MP1_ARG + 4 * i, 0);
    if (!SmnWrite(MP1_MSG, msg)) return false;
    t0 = NowMs();
    do { if (!SmnRead(MP1_RSP, r)) return false; } while (r == 0 && NowMs() - t0 < 100);
    rsp = r;
    return r == 1;
}

bool Hardware::PsmuSend(uint32_t msg, uint32_t arg) {
    MutexGuard g(pci_, 200);
    if (!g.ok) return false;
    ULONG64 in[7] = { msg, arg, 0, 0, 0, 0, 0 }, out[6] = {};
    return SUCCEEDED(smu_.Exec("ioctl_send_smu_command", in, 7, out, 6));
}

bool Hardware::SetTdpW(int watts) {
    if (!smuOk_) return false;
    uint32_t mw = (uint32_t)watts * 1000;
    uint32_t r1 = 0, r2 = 0, r3 = 0;
    bool ok1 = false, ok2 = false, ok3 = false;
    if (!mp1Broken_) {
        ok1 = Mp1Send(MSG_STAPM, mw, r1);
        ok2 = Mp1Send(MSG_FAST, mw, r2);
        ok3 = Mp1Send(MSG_SLOW, mw, r3);
        if (!ok1 && !ok2 && !ok3 && r1 == 0 && r2 == 0 && r3 == 0) {
            Log("SMU: MP1 mailbox not reachable, falling back to PSMU (STAPM only)");
            mp1Broken_ = true;
        }
    }
    if (!ok1) ok1 = PsmuSend(PSMU_STAPM, mw);
    if (!(ok1 && ok2 && ok3))
        Log("SetTdp %dW: stapm=%d(rsp %u) fast=%d(rsp %u) slow=%d(rsp %u)", watts, ok1, r1, ok2, r2, ok3, r3);
    return ok1;
}

bool Hardware::ReadTempC(float& t) {
    uint32_t v = 0;
    bool ok = false;
    if (famOk_) {
        MutexGuard g(pci_, 200);
        ULONG64 in = THM_TCON_CUR_TMP, out = 0;
        if (g.ok && SUCCEEDED(fam_.Exec("ioctl_read_smn", &in, 1, &out, 1))) { v = (uint32_t)out; ok = true; }
    }
    if (!ok && smuOk_) {
        MutexGuard g(pci_, 200);
        ok = g.ok && SmnRead(THM_TCON_CUR_TMP, v);
    }
    if (!ok) return false;
    float c = (v >> 21) * 0.125f;
    if (v & 0x80000) c -= 49.0f;
    if (c < 1.0f || c > 125.0f) return false;
    t = c;
    return true;
}

bool Hardware::ReadPm(PmData& d) {
    d = PmData{};
    if (!smuOk_ || pmFailed_) return false;
    MutexGuard g(pci_, 200);
    if (!g.ok) return false;
    if (!pmResolved_) {
        ULONG64 out[2] = {};
        HRESULT hr = smu_.Exec("ioctl_resolve_pm_table", nullptr, 0, out, 2);
        if (FAILED(hr)) { Log("PM table resolve failed 0x%08lX", (unsigned long)hr); pmFailed_ = true; return false; }
        pmVersion_ = (uint32_t)out[0];
        pmResolved_ = true;
        Log("PM table version 0x%06X", pmVersion_);
    }
    if (FAILED(smu_.Exec("ioctl_update_pm_table", nullptr, 0, nullptr, 0))) return false;
    ULONG64 q[10] = {};
    if (FAILED(smu_.Exec("ioctl_read_pm_table", nullptr, 0, q, 10))) return false;
    float f[20];
    memcpy(f, q, sizeof(f));
    d.version = pmVersion_;
    switch (pmVersion_) {
    case 0x5D0008: case 0x5D0009: case 0x5D000B: case 0x650005:
        d.stapmLimit = f[0]; d.stapmValue = f[1];
        d.fastLimit = f[2];  d.fastValue = f[3];
        d.slowLimit = f[4];  d.slowValue = f[5];
        d.tctl = f[0x44 / 4];
        d.ok = true;
        break;
    default:
        // Unknown layout: only the first six values are stable across Ryzen mobile tables.
        d.stapmLimit = f[0]; d.stapmValue = f[1];
        d.fastLimit = f[2];  d.fastValue = f[3];
        d.slowLimit = f[4];  d.slowValue = f[5];
        d.ok = true;
        break;
    }
    return true;
}

// ---- EC ----
bool Hardware::Outb(uint16_t port, uint8_t v) {
    ULONG64 in[2] = { port, v };
    return SUCCEEDED(lpc_.Exec("ioctl_pio_outb", in, 2, nullptr, 0));
}
bool Hardware::Inb(uint16_t port, uint8_t& v) {
    ULONG64 in = port, out = 0;
    if (FAILED(lpc_.Exec("ioctl_pio_inb", &in, 1, &out, 1))) return false;
    v = (uint8_t)out;
    return true;
}
bool Hardware::EcAddr(uint16_t off) {
    return Outb(EC_ADDR_PORT, 0x2E) && Outb(EC_DATA_PORT, 0x11) &&
           Outb(EC_ADDR_PORT, 0x2F) && Outb(EC_DATA_PORT, (uint8_t)(off >> 8)) &&
           Outb(EC_ADDR_PORT, 0x2E) && Outb(EC_DATA_PORT, 0x10) &&
           Outb(EC_ADDR_PORT, 0x2F) && Outb(EC_DATA_PORT, (uint8_t)(off & 0xFF)) &&
           Outb(EC_ADDR_PORT, 0x2E) && Outb(EC_DATA_PORT, 0x12) &&
           Outb(EC_ADDR_PORT, 0x2F);
}
bool Hardware::EcRead(uint16_t off, uint8_t& v) {
    MutexGuard g(isa_, 200);
    if (!g.ok) return false;
    return EcAddr(off) && Inb(EC_DATA_PORT, v);
}
bool Hardware::EcWrite(uint16_t off, uint8_t v) {
    MutexGuard g(isa_, 200);
    if (!g.ok) return false;
    return EcAddr(off) && Outb(EC_DATA_PORT, v);
}

// Same setup GPDTool ("fan.initialize-registers") and the Linux driver do: 0x1841..0x1843 = 0xB8.
bool Hardware::FanInitRegisters() {
    if (!ecOk_) return false;
    bool ok = true;
    for (uint16_t r = 0x1841; r <= 0x1843; r++) {
        uint8_t v = 0;
        if (!EcRead(r, v)) { ok = false; continue; }
        if (v != 0xB8) { ok &= EcWrite(r, 0xB8); Log("EC 0x%04X was 0x%02X, set to 0xB8", r, v); }
    }
    return ok;
}

bool Hardware::FanAuto() {
    if (!ecOk_) return false;
    return EcWrite(EC_MANUAL, 0);
}

bool Hardware::FanDuty(int percent) {
    if (!ecOk_) return false;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    uint8_t v = (uint8_t)(1 + lround(percent * (EC_PWM_MAX - 1) / 100.0));
    return EcWrite(EC_PWM, v) && EcWrite(EC_MANUAL, 1);
}

bool Hardware::ReadFanRpm(int& rpm) {
    if (!ecOk_) return false;
    uint8_t hi = 0, lo = 0;
    if (!EcRead(EC_RPM, hi) || !EcRead(EC_RPM + 1, lo)) return false;
    rpm = (hi << 8) | lo;
    return true;
}
