#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>

MYMODCFG(local.gangdefense, GangDefense, 1.0, user)

// ===================== AJUSTES (edite aqui) =====================
// COMO FUNCIONA: atacou um membro de qualquer gangue (Grove, Ballas, Vagos, etc.),
// todos os membros da mesma gangue por perto vao atacar o agressor (seja CJ ou NPC).
#define DEFEND_RADIUS     45.0f   // Distancia maxima para os aliados reagirem
#define REACT_COOLDOWN_MS 3000    // Tempo minimo entre novas ordens para o mesmo aliado
#define IGNORE_SAME_GANG  1       // 1 = ignora fogo amigo da mesma gangue, 0 = reage tambem
#define SHOW_HELP_MSG     0       // 1 = mostra aviso na tela quando a gangue reagir
// ================================================================

#define PED_TYPE_GANG1                 7
#define PED_TYPE_GANG10                16
#define PED_STRUCT_SIZE                0x7CC
#define TASK_COMPLEX_KILL_PED_ON_FOOT  1000
#define MAX_TRACKED                    32

typedef uint8_t (*IsAlive_t)(void* ped);
typedef int     (*GetPedRef_t)(void* ped);
typedef void*   (*FindActiveTask_t)(void* taskMgr, int type);
typedef void    (*Help_t)(const char*, uint16_t*, bool, bool, bool, unsigned);
typedef void*   (*TaskNew_t)(unsigned);
typedef void*   (*KillPedCtor_t)(void* self, void* target, int timeMs, uint32_t pedFlags, uint32_t delay, uint32_t chance, int a6);
typedef void    (*AddTask_t)(void* intelligence, void* task, bool);

static IsAlive_t        IsAlive = nullptr;
static GetPedRef_t      GetPedRef = nullptr;
static FindActiveTask_t FindActiveTaskByType = nullptr;
static Help_t           SetHelpMessage = nullptr;
static TaskNew_t        TaskNew = nullptr;
static KillPedCtor_t    KillPedOnFootCtor = nullptr;
static AddTask_t        AddTaskPrimaryMaybeInGroup = nullptr;
static uint32_t*        g_timeMs = nullptr;
static uint8_t**        g_pedPool = nullptr;

struct CooldownEntry {
    int handle;
    uint32_t ms;
};
static CooldownEntry g_cd[MAX_TRACKED];

static void Say(const char* txt)
{
#if SHOW_HELP_MSG
    if(!SetHelpMessage) return;
    uint16_t wide[96];
    int i = 0;
    for(; txt[i] && i < 95; ++i) wide[i] = (uint16_t)(uint8_t)txt[i];
    wide[i] = 0;
    SetHelpMessage("GDEF", wide, true, false, false, 2500);
#else
    (void)txt;
#endif
}

static inline int PedTypeOf(void* ped)
{
    return *(int*)((uint8_t*)ped + 0x59C); // confirmado em CPed::IsPlayer (v2.00)
}

static inline bool IsGangType(int pedType)
{
    return pedType >= PED_TYPE_GANG1 && pedType <= PED_TYPE_GANG10;
}

static void GetPos(void* ent, float* out)
{
    uint8_t* e = (uint8_t*)ent;
    uint8_t* m = *(uint8_t**)(e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)(e + 4);
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static bool IsValidPoolPed(void* ptr)
{
    if(!ptr || !g_pedPool || !*g_pedPool) return false;
    uint8_t* pool    = *g_pedPool;
    uint8_t* objects = *(uint8_t**)(pool + 0);
    uint8_t* flags   = *(uint8_t**)(pool + 4);
    int size         = *(int*)(pool + 8);
    if(!objects || !flags || size <= 0) return false;
    if(size > 140) size = 140;

    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)objects;
    uintptr_t end  = base + (uintptr_t)size * PED_STRUCT_SIZE;
    if(p < base || p >= end) return false;
    if((p - base) % PED_STRUCT_SIZE != 0) return false;

    int idx = (int)((p - base) / PED_STRUCT_SIZE);
    if(flags[idx] & 0x80) return false;
    return true;
}

static CooldownEntry* FindCooldown(int handle)
{
    CooldownEntry* oldest = &g_cd[0];
    for(int i = 0; i < MAX_TRACKED; ++i)
    {
        if(g_cd[i].handle == handle) return &g_cd[i];
        if(g_cd[i].handle == 0) { g_cd[i].handle = handle; g_cd[i].ms = 0; return &g_cd[i]; }
        if(g_cd[i].ms < oldest->ms) oldest = &g_cd[i];
    }
    oldest->handle = handle;
    oldest->ms = 0;
    return oldest;
}

static bool AlreadyAttacking(uint8_t* ped, void* target)
{
    uint8_t* intel = *(uint8_t**)(ped + 0x440);
    if(!intel) return false;
    void* taskMgr = intel + 4;
    uint8_t* task = (uint8_t*)FindActiveTaskByType(taskMgr, TASK_COMPLEX_KILL_PED_ON_FOOT);
    if(task && *(void**)(task + 0x10) == target) return true;
    return false;
}

static void OrderKillPed(void* ally, void* target)
{
    void* intel = *(void**)((uint8_t*)ally + 0x440);
    if(!intel) return;
    void* t = TaskNew(0x90);
    if(!t) return;
    KillPedOnFootCtor(t, target, -1, 0, 0, 0, 1);
    AddTaskPrimaryMaybeInGroup(intel, t, false);
}

DECL_HOOKv(ComputeDamageResponse, void* self, void* victim, void* damageResponse, bool speak)
{
    ComputeDamageResponse(self, victim, damageResponse, speak);

    if(!self || !IsValidPoolPed(victim) || !IsAlive(victim)) return;

    int victimGang = PedTypeOf(victim);
    if(!IsGangType(victimGang)) return;

    // m_pDamager fica no offset 0x00 de CPedDamageResponseCalculator (confirmado na v2.00)
    void* attacker = *(void**)self;
    if(!attacker || attacker == victim) return;

    // Se o dano veio de um ped valido, usa ele; se veio de veiculo, nao reage se nao achar ped
    if(!IsValidPoolPed(attacker)) return;
    if(!IsAlive(attacker)) return;

#if IGNORE_SAME_GANG
    if(PedTypeOf(attacker) == victimGang) return;
#endif

    uint32_t now = *g_timeMs;
    float vPos[3];
    GetPos(victim, vPos);

    uint8_t* pool    = *g_pedPool;
    uint8_t* objects = *(uint8_t**)(pool + 0);
    uint8_t* flags   = *(uint8_t**)(pool + 4);
    int size         = *(int*)(pool + 8);
    if(!objects || !flags || size <= 0) return;
    if(size > 140) size = 140;

    int alerted = 0;
    const float maxD2 = DEFEND_RADIUS * DEFEND_RADIUS;

    for(int i = 0; i < size; ++i)
    {
        if(flags[i] & 0x80) continue;
        uint8_t* ally = objects + (size_t)i * PED_STRUCT_SIZE;
        if(ally == victim || ally == attacker) continue;
        if(!IsAlive(ally)) continue;
        if(PedTypeOf(ally) != victimGang) continue;

        float aPos[3];
        GetPos(ally, aPos);
        float dx = aPos[0] - vPos[0];
        float dy = aPos[1] - vPos[1];
        float dz = aPos[2] - vPos[2];
        if(dx * dx + dy * dy + dz * dz > maxD2) continue;

        if(AlreadyAttacking(ally, attacker)) continue;

        CooldownEntry* cd = FindCooldown(GetPedRef(ally));
        if(cd->ms != 0 && (now - cd->ms) < REACT_COOLDOWN_MS) continue;

        OrderKillPed(ally, attacker);
        cd->ms = now;
        ++alerted;
    }

    if(alerted > 0)
    {
        Say("A gangue inteira veio defender!");
    }
}

extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so");
    if(!h) return;

    IsAlive                    = (IsAlive_t)aml->GetSym(h, "_ZNK4CPed7IsAliveEv");
    GetPedRef                  = (GetPedRef_t)aml->GetSym(h, "_ZN6CPools9GetPedRefEP4CPed");
    FindActiveTaskByType       = (FindActiveTask_t)aml->GetSym(h, "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SetHelpMessage             = (Help_t)aml->GetSym(h, "_ZN4CHud14SetHelpMessageEPKcPtbbbj");
    TaskNew                    = (TaskNew_t)aml->GetSym(h, "_ZN5CTasknwEj");
    KillPedOnFootCtor          = (KillPedCtor_t)aml->GetSym(h, "_ZN25CTaskComplexKillPedOnFootC1EP4CPedijjji");
    AddTaskPrimaryMaybeInGroup = (AddTask_t)aml->GetSym(h, "_ZN16CPedIntelligence26AddTaskPrimaryMaybeInGroupEP5CTaskb");
    g_timeMs                   = (uint32_t*)aml->GetSym(h, "_ZN6CTimer22m_snTimeInMillisecondsE");
    g_pedPool                  = (uint8_t**)aml->GetSym(h, "_ZN6CPools11ms_pPedPoolE");

    void* dmgFn = (void*)aml->GetSym(h, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb");

    if(!IsAlive || !GetPedRef || !FindActiveTaskByType || !TaskNew ||
       !KillPedOnFootCtor || !AddTaskPrimaryMaybeInGroup || !g_timeMs || !g_pedPool || !dmgFn)
    {
        return;
    }

    HOOKSYM(ComputeDamageResponse, h, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb");
}

