#include <mod/aml.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <ctime>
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

// Ponteiros de funcoes da libGTASA.so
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

// Estado do alvo monitorado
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
        void* ped = reinterpret_cast<void*>(pool->m_pObjects + (i * PED_STRUCT_SIZE));
        if (ped == candidate) {
            return ReadFloat(ped, OFFSET_PED_HEALTH) > 0.0f;
        }
    }
    return false;
}

void UpdateAttackTracking() {
    if (!ms_pPedPool || !(*ms_pPedPool)) return;
    void* playerPed = fnFindPlayerPed ? fnFindPlayerPed(0) : nullptr;
    if (!playerPed) return;

    CPool* pool = *ms_pPedPool;
    double now = GetNowMs();

    for (int i = 0; i < pool->m_nSize; ++i) {
        if (!IsSlotOccupied(pool, i)) continue;
        void* ped = reinterpret_cast<void*>(pool->m_pObjects + (i * PED_STRUCT_SIZE));
        if (!ped || ped == playerPed) continue;

        float hp = ReadFloat(ped, OFFSET_PED_HEALTH);
        float arm = ReadFloat(ped, OFFSET_PED_ARMOUR);
        void* lastDamager = ReadPtr(ped, OFFSET_LAST_DAMAGER);

        bool hitByPlayer = (lastDamager == playerPed);

        // Detecta queda de vida ou armadura causada pelo jogador (mesmo se lastDamager variar)
        bool tookDamageWhileTracked = false;
        if (ped == g_TrackedNpc && (hp < g_LastKnownHealth - 0.01f || arm < g_LastKnownArmour - 0.01f)) {
            tookDamageWhileTracked = true;
        }

        if ((hitByPlayer || tookDamageWhileTracked) && hp > 0.0f) {
            g_TrackedNpc = ped;
            g_LastKnownHealth = hp;
            g_LastKnownArmour = arm;
            g_ExpireTimeMs = now + DISPLAY_DURATION_MS;
        }
    }

    // Atualiza vida/armadura do alvo atual enquanto estiver ativo
    if (g_TrackedNpc && now < g_ExpireTimeMs) {
        if (IsValidNpcInPool(g_TrackedNpc)) {
            g_LastKnownHealth = ReadFloat(g_TrackedNpc, OFFSET_PED_HEALTH);
            g_LastKnownArmour = ReadFloat(g_TrackedNpc, OFFSET_PED_ARMOUR);
        } else {
            g_TrackedNpc = nullptr;
        }
    } else if (now >= g_ExpireTimeMs) {
        g_TrackedNpc = nullptr;
    }
}

void GetHostilityInfo(void* npc, char* outLabel, size_t outSize, CRGBA& outColor, int& outPercent) {
    int pedType = ReadInt(npc, OFFSET_PED_TYPE);
    int pedState = ReadInt(npc, OFFSET_PED_STATE);
    void* lastDamager = ReadPtr(npc, OFFSET_LAST_DAMAGER);
    void* playerPed = fnFindPlayerPed ? fnFindPlayerPed(0) : nullptr;

    // Estados tipicos de combate/hostilidade no CPed
    bool isAttacking = (lastDamager == playerPed) || (pedState == 50) || (pedState == 51) || (pedState == 52);

    if (isAttacking) {
        outPercent = 100;
        outColor = { 235, 55, 55, 255 };
        snprintf(outLabel, outSize, "HOSTILIDADE: HOSTIL (100%%)");
    } else if (pedType == 6) { // Policial
        outPercent = 75;
        outColor = { 70, 140, 255, 255 };
        snprintf(outLabel, outSize, "HOSTILIDADE: ALERTA (75%%)");
    } else if (pedType >= 7 && pedType <= 16) { // Gangues
        outPercent = 85;
        outColor = { 245, 165, 35, 255 };
        snprintf(outLabel, outSize, "HOSTILIDADE: RIVAL (85%%)");
    } else {
        outPercent = 40;
        outColor = { 255, 220, 70, 255 };
        snprintf(outLabel, outSize, "HOSTILIDADE: REAGINDO (40%%)");
    }
}

void DrawHudBars() {
    double now = GetNowMs();
    if (!g_TrackedNpc || now >= g_ExpireTimeMs || !IsValidNpcInPool(g_TrackedNpc)) {
        g_TrackedNpc = nullptr;
        return;
    }

    if (!fnDrawRect) return;

    float hp = std::max(0.0f, ReadFloat(g_TrackedNpc, OFFSET_PED_HEALTH));
    float arm = std::max(0.0f, ReadFloat(g_TrackedNpc, OFFSET_PED_ARMOUR));

    float hpRatio = std::clamp(hp / 100.0f, 0.0f, 1.0f);
    float armRatio = std::clamp(arm / 100.0f, 0.0f, 1.0f);

    char hostLabel[64];
    CRGBA hostColor;
    int hostPercent = 0;
    GetHostilityInfo(g_TrackedNpc, hostLabel, sizeof(hostLabel), hostColor, hostPercent);
    float hostRatio = std::clamp(hostPercent / 100.0f, 0.0f, 1.0f);

    int secondsLeft = std::max(0, (int)std::ceil((g_ExpireTimeMs - now) / 1000.0));

    // Posicao do painel no canto superior direito (coordenadas 640x480 padrao da HUD do GTA SA)
    float boxLeft = 435.0f;
    float boxRight = 615.0f;
    float boxTop = 75.0f;
    float boxBottom = 148.0f;

    // Fundo escuro
    fnDrawRect({ boxLeft, boxBottom, boxRight, boxTop }, { 15, 15, 20, 190 });

    // 1. Barra de Hostilidade (topo)
    float hTop = boxTop + 8.0f;
    float hBot = hTop + 8.0f;
    fnDrawRect({ boxLeft + 8.0f, hBot, boxRight - 8.0f, hTop }, { 55, 55, 65, 220 });
    fnDrawRect({ boxLeft + 8.0f, hBot, boxLeft + 8.0f + ((boxRight - boxLeft - 16.0f) * hostRatio), hTop }, hostColor);

    // 2. Barra de Vida (meio)
    float hpTop = hBot + 10.0f;
    float hpBot = hpTop + 9.0f;
    CRGBA hpColor = (hpRatio > 0.35f) ? CRGBA{ 60, 215, 95, 255 } : CRGBA{ 230, 60, 60, 255 };
    fnDrawRect({ boxLeft + 8.0f, hpBot, boxRight - 8.0f, hpTop }, { 55, 55, 65, 220 });
    fnDrawRect({ boxLeft + 8.0f, hpBot, boxLeft + 8.0f + ((boxRight - boxLeft - 16.0f) * hpRatio), hpTop }, hpColor);

    // 3. Barra de Armadura (baixo)
    float aTop = hpBot + 10.0f;
    float aBot = aTop + 8.0f;
    fnDrawRect({ boxLeft + 8.0f, aBot, boxRight - 8.0f, aTop }, { 55, 55, 65, 220 });
    if (armRatio > 0.0f) {
        fnDrawRect({ boxLeft + 8.0f, aBot, boxLeft + 8.0f + ((boxRight - boxLeft - 16.0f) * armRatio), aTop }, { 70, 195, 255, 255 });
    }

    // Textos informativos caso simbolos do CFont estejam disponiveis
    if (fnFontSetScale && fnFontSetColor && fnFontPrintString) {
        if (fnFontSetFontStyle) fnFontSetFontStyle(1);
        if (fnFontSetEdge) fnFontSetEdge(1);
        fnFontSetScale(0.32f, 0.72f);
        fnFontSetColor({ 255, 255, 255, 255 });

        char infoBuf[96];
        snprintf(infoBuf, sizeof(infoBuf), "VIDA %.0f  ARM %.0f  [%ds]", hp, arm, secondsLeft);
        fnFontPrintString(boxLeft + 8.0f, boxBottom + 4.0f, infoBuf);

        fnFontSetColor(hostColor);
        fnFontPrintString(boxLeft + 8.0f, boxTop - 12.0f, hostLabel);
    }
}

void Hook_CGame_Process() {
    orig_CGame_Process();
    UpdateAttackTracking();
}

void Hook_Render2dStuff() {
    orig_Render2dStuff();
    DrawHudBars();
}

extern "C" __attribute__((visibility("default"))) void OnModLoad() {
    uintptr_t libAddr = aml->GetLib("libGTASA.so");
    hGTASA = dlopen("libGTASA.so", RTLD_LAZY);
    if (!libAddr || !hGTASA) return;

    ms_pPedPool = reinterpret_cast<CPool**>(aml->GetSym(hGTASA, "_ZN6CPools11ms_pPedPoolE"));
    fnFindPlayerPed = reinterpret_cast<FindPlayerPed_t>(aml->GetSym(hGTASA, "_Z13FindPlayerPedi"));

    fnDrawRect = reinterpret_cast<DrawRect_t>(aml->GetSym(hGTASA, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA"));
    fnFontSetScale = reinterpret_cast<CFont_SetScale_t>(aml->GetSym(hGTASA, "_ZN5CFont8SetScaleEff"));
    fnFontSetColor = reinterpret_cast<CFont_SetColor_t>(aml->GetSym(hGTASA, "_ZN5CFont8SetColorE5CRGBA"));
    fnFontSetFontStyle = reinterpret_cast<CFont_SetFontStyle_t>(aml->GetSym(hGTASA, "_ZN5CFont12SetFontStyleEh"));
    fnFontSetEdge = reinterpret_cast<CFont_SetEdge_t>(aml->GetSym(hGTASA, "_ZN5CFont7SetEdgeEa"));
    fnFontPrintString = reinterpret_cast<CFont_PrintString_t>(aml->GetSym(hGTASA, "_ZN5CFont11PrintStringEffPKc"));

    void* symGameProcess = reinterpret_cast<void*>(aml->GetSym(hGTASA, "_ZN5CGame7ProcessEv"));
    if (symGameProcess) {
        aml->Hook(symGameProcess, (void*)Hook_CGame_Process, (void**)&orig_CGame_Process);
    }

    void* symRender2d = reinterpret_cast<void*>(aml->GetSym(hGTASA, "_Z13Render2dStuffv"));
    if (!symRender2d) {
        symRender2d = reinterpret_cast<void*>(aml->GetSym(hGTASA, "_ZN4CHud4DrawEv"));
    }
    if (symRender2d) {
        aml->Hook(symRender2d, (void*)Hook_Render2dStuff, (void**)&orig_Render2dStuff);
    }
}
