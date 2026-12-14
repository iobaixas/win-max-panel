#pragma once
#include "common.h"
#include "pawnio.h"

struct PmData {
    bool ok = false;
    uint32_t version = 0;
    float stapmLimit = 0, stapmValue = 0;
    float fastLimit = 0, fastValue = 0;
    float slowLimit = 0, slowValue = 0;
    float tctl = 0;
};

// Direct hardware access for the GPD Win Max 2 (2025, Ryzen AI 9 HX 370).
// Not thread safe: use from one thread only (the Controller worker).
class Hardware {
public:
    bool Init();
    bool SmuOk() const { return smuOk_; }
    bool EcOk() const { return ecOk_; }

    // TDP: sets STAPM, fast and slow limits to the same value.
    bool SetTdpW(int watts);
    bool ReadTempC(float& t);
    bool ReadPm(PmData& d);

    // Fan (EC at 0x4E/0x4F, registers from the Linux gpd-fan driver)
    bool FanInitRegisters();
    bool FanAuto();
    bool FanDuty(int percent);   // also enables manual mode
    bool ReadFanRpm(int& rpm);
    bool ReadEc(uint16_t off, uint8_t& v) { return EcRead(off, v); }

private:
    bool SmnRead(uint32_t addr, uint32_t& v);
    bool SmnWrite(uint32_t addr, uint32_t v);
    bool Mp1Send(uint32_t msg, uint32_t arg, uint32_t& rsp);
    bool PsmuSend(uint32_t msg, uint32_t arg);
    bool Outb(uint16_t port, uint8_t v);
    bool Inb(uint16_t port, uint8_t& v);
    bool EcAddr(uint16_t off);
    bool EcRead(uint16_t off, uint8_t& v);
    bool EcWrite(uint16_t off, uint8_t v);

    PawnModule smu_, lpc_, fam_;
    bool smuOk_ = false, ecOk_ = false, famOk_ = false;
    bool pmResolved_ = false, pmFailed_ = false;
    uint32_t pmVersion_ = 0;
    bool mp1Broken_ = false;
    GlobalMutex pci_{ L"Global\\Access_PCI" };
    GlobalMutex isa_{ L"Global\\Access_ISABUS.HTP.Method" };
};
