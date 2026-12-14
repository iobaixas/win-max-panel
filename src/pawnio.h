#pragma once
#include "common.h"

// Thin wrapper around PawnIOLib.dll (installed with the PawnIO driver).
bool PawnLibLoad(std::wstring& err);

class PawnModule {
public:
    ~PawnModule() { Close(); }
    bool Open(const void* blob, size_t size, std::wstring& err);
    HRESULT Exec(const char* fn, const ULONG64* in, size_t inN, ULONG64* out, size_t outN, size_t* returned = nullptr);
    void Close();
    bool IsOpen() const { return h_ != nullptr; }
private:
    HANDLE h_ = nullptr;
};
