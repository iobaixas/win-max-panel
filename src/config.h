#pragma once
#include "common.h"
#include <vector>
#include "lid.h"
#include "gamepad.h"

struct CurvePoint { int temp, pct; };
using FanCurve = std::vector<CurvePoint>;

// User-editable settings in %LOCALAPPDATA%\WinMaxPanel\config.ini
struct Config {
    int tdp[4] = { 12, 18, 25, 35 };                              // Low, Medium, High, Full
    FanCurve quiet = { { 30, 10 }, { 80, 60 }, { 100, 100 } };    // GPDTool's curves for G1619-05
    FanCurve balance = { { 30, 20 }, { 90, 80 }, { 100, 100 } };
    LidConfig lid;
    PadCombo pad;
};

const int kMaxTdpW = 40;   // same maximum GPDTool allows; the file cannot go above it

std::wstring ConfigPath();
// Loads the file (writing the defaults first if it does not exist). Invalid entries keep their
// default and are described in `problems`.
Config LoadConfig(std::wstring& problems);
ULONGLONG ConfigStamp();   // last-write time, to reload only when the file changed
int CurveEval(const FanCurve& c, float tempC);
