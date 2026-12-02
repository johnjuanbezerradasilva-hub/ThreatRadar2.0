#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>

MYMODCFG(local.threatradar, ThreatRadar, 1.1, user)

// ===================== AJUSTES (edite aqui) =====================
// ETAPA 1 = so detecta as ameacas e mostra "AMEACAS: N" quando o numero muda
// ETAPA 2 = + mostra o icone vermelho de cada ameaca no minimapa
#define STAGE         2
#define RADIUS        100.0f
#define SCAN_MS       250
#define MAX_THREATS   12
#define BLIP_COLOUR   0        // 0 = vermelho
#define BLIP_SIZE     3        // tamanho do ponto no minimapa (tente 2, 3, 4 ou 5)
#define SHOW_MESSAGE  0
// ================================================================

#define TASK_KILL_PED_ON_FOOT          1000
#define TASK_KILL_PED_ON_FOOT_STEALTH  1028

typedef void*   (*GetPedRef_t)(void*);
typedef int     (*GetPedRefI_t)(void*);
typedef uint8_t (*IsAlive_t)(void* ped);
typedef void*   (*FindActiveTask_t)(void* taskMgr, int type);
typedef int     (*SetEntityBlip_t)(int type, int handle, unsigned colour, int display, char* name);
typedef void    (*ClearBlipForEntity_t)(int type, int handle);
typedef void    (*ChangeBlipScale_t)(int blip, int scale);
typedef void    (*Help_t)(const char*, uint16_t*, bool, bool, bool, unsigned);

static GetPedRefI_t         GetPedRef;
static IsAlive_t            IsAlive;
static FindActiveTask_t     FindActiveTaskByType;
static SetEntityBlip_t      SetEntityBlip;
static ClearBlipForEntity_t ClearBlipForEntity;
static ChangeBlipScale_t    ChangeBlipScale;
static Help_t               SetHelpMessage;
static uint32_t*            g_timeMs  = nullptr;
static uint8_t**            g_pedPool = nullptr;

static int      g_blipped[MAX_THREATS];
static int      g_nBlipped   = 0;
static uint32_t g_lastScan   = 0;
static void*    g_lastPlayer = nullptr;
static int      g_lastCount  = -1;
static char     g_blipName[8] = "THREAT";

static void Say(const char* txt)
{
    uint16_t wide[64];
    int i = 0;
    for(; txt[i] && i < 63; ++i) wide[i] = (uint16_t)(uint8_t)txt[i];
    wide[i] = 0;
    SetHelpMessage("THRRD", wide, true, false, false, 2000);
}

static void GetPos(void* ent, float* out)
{
    uint8_t* e = (uint8_t*)ent;
    uint8_t* m = *(uint8_t**)(e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)(e + 4);
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static bool WantsToKill(uint8_t* ped, void* player)
{
    uint8_t* intel = *(uint8_t**)(ped + 0x440);
    if(!intel) return false;
    void* taskMgr = intel + 4;
    static const int types[2] = { TASK_KILL_PED_ON_FOOT, TASK_KILL_PED_ON_FOOT_STEALTH };
    for(int t = 0; t < 2; ++t)
    {
        uint8_t* task = (uint8_t*)FindActiveTaskByType(taskMgr, types[t]);
        if(task && *(void**)(task + 0x10) == player) return true;
    }
    return false;
}

DECL_HOOKv(PlayerPed_ProcessControl, void* self)
{
    PlayerPed_ProcessControl(self);

    uint32_t now = *g_timeMs;
    if(self != g_lastPlayer || now < g_lastScan)
    {
        g_nBlipped = 0; g_lastCount = -1; g_lastScan = now; g_lastPlayer = self;
        return;
    }
    if(now - g_lastScan < SCAN_MS) return;
    g_lastScan = now;

    uint8_t* pool = g_pedPool ? *g_pedPool : nullptr;
    if(!pool) return;
    uint8_t* objects = *(uint8_t**)(pool + 0);
    uint8_t* flags   = *(uint8_t**)(pool + 4);
    int size         = *(int*)(pool + 8);
    if(!objects || !flags || size <= 0) return;
    if(size > 140) size = 140;

    float me[3];
    GetPos(self, me);

    int threats[MAX_THREATS]; int nThreats = 0;
    for(int i = 0; i < size && nThreats < MAX_THREATS; ++i)
    {
        if(flags[i] & 0x80) continue;
        uint8_t* ped = objects + (size_t)i * 0x7CC;
        if(ped == (uint8_t*)self) continue;
        if(!IsAlive(ped)) continue;
        float p[3]; GetPos(ped, p);
        float dx = p[0] - me[0], dy = p[1] - me[1];
        if(dx * dx + dy * dy > RADIUS * RADIUS) continue;
        if(!WantsToKill(ped, self)) continue;
        threats[nThreats++] = GetPedRef(ped);
    }

#if SHOW_MESSAGE
    if(nThreats != g_lastCount)
    {
        char msg[48];
        snprintf(msg, sizeof(msg), "AMEACAS: %d", nThreats);
        Say(msg);
    }
#endif
    g_lastCount = nThreats;

#if STAGE >= 2
    for(int b = 0; b < g_nBlipped; )
    {
        bool still = false;
        for(int t = 0; t < nThreats; ++t) if(threats[t] == g_blipped[b]) still = true;
        if(!still)
        {
            ClearBlipForEntity(2, g_blipped[b]);
            g_blipped[b] = g_blipped[--g_nBlipped];
        }
        else ++b;
    }
    for(int t = 0; t < nThreats; ++t)
    {
        bool has = false;
        for(int b = 0; b < g_nBlipped; ++b) if(g_blipped[b] == threats[t]) has = true;
        if(has || g_nBlipped >= MAX_THREATS) continue;
        int blip = SetEntityBlip(2, threats[t], BLIP_COLOUR, 2, g_blipName);
        if(blip != -1) ChangeBlipScale(blip, BLIP_SIZE);
        g_blipped[g_nBlipped++] = threats[t];
    }
#endif
}

extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so");
    if(!h) return;

    GetPedRef     = (GetPedRefI_t)aml->GetSym(h, "_ZN6CPools9GetPedRefEP4CPed");
    IsAlive       = (IsAlive_t)aml->GetSym(h, "_ZNK4CPed7IsAliveEv");
    FindActiveTaskByType = (FindActiveTask_t)aml->GetSym(h, "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SetHelpMessage = (Help_t)aml->GetSym(h, "_ZN4CHud14SetHelpMessageEPKcPtbbbj");
    g_timeMs      = (uint32_t*)aml->GetSym(h, "_ZN6CTimer22m_snTimeInMillisecondsE");
    g_pedPool     = (uint8_t**)aml->GetSym(h, "_ZN6CPools11ms_pPedPoolE");
    void* pc      = (void*)aml->GetSym(h, "_ZN10CPlayerPed14ProcessControlEv");
#if STAGE >= 2
    SetEntityBlip      = (SetEntityBlip_t)aml->GetSym(h, "_ZN6CRadar13SetEntityBlipE9eBlipTypeij12eBlipDisplayPc");
    ClearBlipForEntity = (ClearBlipForEntity_t)aml->GetSym(h, "_ZN6CRadar18ClearBlipForEntityE9eBlipTypei");
    ChangeBlipScale    = (ChangeBlipScale_t)aml->GetSym(h, "_ZN6CRadar15ChangeBlipScaleEii");
    if(!SetEntityBlip || !ClearBlipForEntity || !ChangeBlipScale) return;
#endif
    if(!GetPedRef || !IsAlive || !FindActiveTaskByType || !SetHelpMessage || !g_timeMs || !g_pedPool || !pc) return;

    HOOKSYM(PlayerPed_ProcessControl, h, "_ZN10CPlayerPed14ProcessControlEv");
}
