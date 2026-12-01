#include <mod/aml.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cmath>
#include <algorithm>

MYMOD("com.john.npchudbars", "NPC HUD Bars", "1.0", "John")

IAML* aml = nullptr;
void* hGTASA = nullptr;

struct CPool {
    uint8_t* m_pObjects;
    uint8_t* m_byteMap;
    int m_nSize;
    int m_nFirstFree;
};

struct CRect {
    float left, bottom, right, top;
};

struct CRGBA {
    uint8_t r, g, b, a;
};

typedef void (*CGame_Process_t)();
CGame_Process_t orig_CGame_Process = nullptr;

typedef void (*Render2dStuff_t)();
Render2dStuff_t orig_Render2dStuff = nullptr;

typedef void* (*FindPlayerPed_t)(int playerId);
typedef void (*DrawRect_t)(const CRect& rect, const CRGBA& color);
typedef void (*CFont_SetScale_t)(float x, float y);
typedef void (*CFont_SetColor_t)(const CRGBA& color);
typedef void (*CFont_SetFontStyle_t)(int style);
typedef void (*CFont_SetEdge_t)(int edge);
typedef void (*CFont_PrintString_t)(float x, float y, const char* str);

CPool** ms_pPedPool = nullptr;
FindPlayerPed_t fnFindPlayerPed = nullptr;
DrawRect_t fnDrawRect = nullptr;
CFont_SetScale_t fnFontSetScale = nullptr;
CFont_SetColor_t fnFontSetColor = nullptr;
CFont_SetFontStyle_t fnFontSetFontStyle = nullptr;
CFont_SetEdge_t fnFontSetEdge = nullptr;
CFont_PrintString_t fnFontPrintString = nullptr;

#if defined(__aarch64__)
    constexpr uintptr_t OFFSET_PED_TYPE      = 0x7A0;
    constexpr uintptr_t OFFSET_PED_HEALTH    = 0x764;
    constexpr uintptr_t OFFSET_PED_ARMOUR    = 0x768;
    constexpr uintptr_t OFFSET_LAST_DAMAGER  = 0x998;
    constexpr uintptr_t OFFSET_PED_STATE     = 0x79C;
    constexpr int PED_STRUCT_SIZE            = 0xA90;
#else
    constexpr uintptr_t OFFSET_PED_TYPE      = 0x598;
    constexpr uintptr_t OFFSET_PED_HEALTH    = 0x540;
    constexpr uintptr_t OFFSET_PED_ARMOUR    = 0x544;
    constexpr uintptr_t OFFSET_LAST_DAMAGER  = 0x764;
    constexpr uintptr_t OFFSET_PED_STATE     = 0x594;
    constexpr int PED_STRUCT_SIZE            = 0x7C4;
#endif

static void* g_TrackedNpc = nullptr;
static float g_LastKnownHealth = 0.0f;
static float g_LastKnownArmour = 0.0f;
static double g_ExpireTimeMs = 0.0;
static constexpr double DISPLAY_DURATION_MS = 40000.0; // 40 segundos

inline double GetNowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

inline bool IsSlotOccupied(const CPool* pool, int index) {
    if (!pool || !pool->m_byteMap || index < 0 || index >= pool->m_nSize) return false;
    return (pool->m_byteMap[index] & 0x80) == 0;
}

inline float ReadFloat(void* ped, uintptr_t offset) {
    if (!ped) return 0.0f;
    return *reinterpret_cast<float*>((uintptr_t)ped + offset);
}

inline int ReadInt(void* ped, uintptr_t offset) {
    if (!ped) return 0;
    return *reinterpret_cast<int*>((uintptr_t)ped + offset);
}

inline void* ReadPtr(void* ped, uintptr_t offset) {
    if (!ped) return nullptr;
    return *reinterpret_cast<void**>((uintptr_t)ped + offset);
}

bool IsValidNpcInPool(void* candidate) {
    if (!candidate || !ms_pPedPool || !(*ms_pPedPool)) return false;
    void* playerPed = fnFindPlayerPed ? fnFindPlayerPed(0) : nullptr;
    if (candidate == playerPed) return false;

    CPool* pool = *ms_pPedPool;
    for (int i = 0; i < pool->m_nSize; ++i) {
        if (!IsSlotOccupied(pool, i)) continue;
        void* ped = reinterpret_cast<void
