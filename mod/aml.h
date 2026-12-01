#pragma once
#include <stdint.h>
#include <stddef.h>

#define AML_VER 10200

struct ModInfo {
    const char* guid;
    const char* name;
    const char* version;
    const char* author;
};

#define MYMOD(guid, name, version, author) \
    extern "C" __attribute__((visibility("default"))) ModInfo __modinfo = { guid, name, version, author };

class IAML {
public:
    virtual const char* GetCurrentGame() = 0;
    virtual const char* GetConfigPath() = 0;
    virtual const char* GetDataPath() = 0;
    virtual const char* GetAndroidDataPath() = 0;
    virtual uintptr_t GetLib(const char* szLib) = 0;
    virtual uintptr_t GetSym(void* handle, const char* szSym) = 0;
    virtual uintptr_t GetSym(uintptr_t libAddr, const char* szSym) = 0;
    virtual void Hook(void* handle, void* fnAddress, void** orgFnAddr = nullptr) = 0;
    virtual void HookPLT(void* handle, void* fnAddress, void** orgFnAddr = nullptr) = 0;
    virtual int Unprot(uintptr_t handle, size_t len = 4096) = 0;
    virtual void Write(uintptr_t dest, uintptr_t src, size_t size) = 0;
    virtual void Read(uintptr_t src, uintptr_t dest, size_t size) = 0;
    virtual int PlaceNOP(uintptr_t addr, size_t count = 1) = 0;
    virtual int PlaceJMP(uintptr_t addr, uintptr_t dest) = 0;
    virtual int PlaceRET(uintptr_t addr) = 0;
    virtual void* GetInterface(const char* szInterface) = 0;
    virtual void RegisterInterface(const char* szInterface, void* pInterface) = 0;
};

extern IAML* aml;
