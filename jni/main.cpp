#include <mod/amlmod.h>
#include <stdint.h>
#include <stdlib.h>

MYMOD(local.bettergangs, BetterGangs, 1.0, user)

static void* g_lib = nullptr;
#define SYM(var, name) *(uintptr_t*)(&var) = aml->GetSym(g_lib, name)

typedef uint8_t (*IsAlive_t)(void* ped);
typedef void    (*ClearWeapons_t)(void* ped);
typedef int     (*GiveWeapon_t)(void* ped, int weaponType, uint32_t ammo, bool likeUnused);
typedef void    (*SetCurWeapon_t)(void* ped, int weaponType);
typedef void    (*SetWeapSkill_t)(void* ped, int weaponType, int8_t skill);
typedef void    (*RequestModel_t)(int model, int flags);
typedef void    (*LoadModels_t)(bool onlyPriority);
typedef void*   (*TaskNew_t)(unsigned size);
typedef void*   (*KillPedCtor_t)(void* self, void* target, int time, uint32_t f1, uint32_t f2, uint32_t f3, int unk);
typedef void    (*SetTask_t)(void* taskMgr, void* task, int priority, bool force);
typedef void*   (*FindTask_t)(void* taskMgr, int taskType);

static IsAlive_t      PedIsAlive;
static ClearWeapons_t PedClearWeapons;
static GiveWeapon_t   PedGiveWeapon;
static SetCurWeapon_t PedSetCurrentWeapon;
static SetWeapSkill_t PedSetWeaponSkill;
static RequestModel_t StreamRequestModel;
static LoadModels_t   StreamLoadAll;
static TaskNew_t      TaskNew;
static KillPedCtor_t  KillPedCtor;
static SetTask_t      TaskMgrSetTask;
static FindTask_t     TaskMgrFindActive;
static uint8_t**      g_pedPool = nullptr;

static bool g_modelsLoaded = false;
static bool g_armourToggle = false;
static bool g_dual9mmToggle = false;

static bool IsGangPed(void* ped)
{
    if(!ped) return false;
    int t = *(int*)((uint8_t*)ped + 0x59C);
    return (t >= 7 && t <= 14);
}

static void EnsureWeaponModels()
{
    if(g_modelsLoaded || !StreamRequestModel || !StreamLoadAll) return;
    static const int MODELS[] = { 346, 347, 348, 349, 350, 351, 352, 353, 355, 356, 357, 372 };
    for(unsigned i = 0; i < sizeof(MODELS) / sizeof(MODELS[0]); ++i)
        StreamRequestModel(MODELS[i], 2);
    StreamLoadAll(false);
    g_modelsLoaded = true;
}

static void GetGangConfig(int pedType, int* outWeap, uint8_t* outStyle)
{
    static const int BALLAS[]  = { 25, 33, 23 }; // Shotgun, Country Rifle, Silenced 9mm
    static const int GROVE[]   = { 29, 27, 22 }; // MP5, Combat Shotgun, 9mm
    static const int VAGOS[]   = { 30, 26, 28 }; // AK-47, Sawnoff, Micro SMG
    static const int RIFA[]    = { 32, 33, 24 }; // TEC-9, Country Rifle, Desert Eagle
    static const int DANANG[]  = { 29, 25, 22 }; // MP5, Shotgun, 9mm
    static const int MAFIA[]   = { 30, 27, 24 }; // AK-47, Combat Shotgun, Desert Eagle
    static const int TRIADS[]  = { 31, 28, 23 }; // M4, Micro SMG, Silenced 9mm
    static const int AZTECAS[] = { 24, 31 };     // Desert Eagle, M4

    switch(pedType)
    {
        case 7:  *outStyle = 7; *outWeap = BALLAS[rand() % 3];  break; // Ballas: Kickboxing
        case 8:  *outStyle = 5; *outWeap = GROVE[rand() % 3];   break; // Grove: Boxing
        case 9:  *outStyle = 6; *outWeap = VAGOS[rand() % 3];   break; // Vagos: Karate
        case 10: *outStyle = 6; *outWeap = RIFA[rand() % 3];    break; // Rifa: Karate
        case 11: *outStyle = 7; *outWeap = DANANG[rand() % 3];  break; // Da Nang: Kickboxing
        case 12: *outStyle = 5; *outWeap = MAFIA[rand() % 3];   break; // Mafia: Boxing
        case 13: *outStyle = 6; *outWeap = TRIADS[rand() % 3];  break; // Triads: Karate
        case 14: *outStyle = 5; *outWeap = AZTECAS[rand() % 2]; break; // Aztecas: Boxing
        default: *outStyle = 4; *outWeap = 0;                   break;
    }
}

static void GetPos(void* ent, float* out)
{
    uint8_t* e = (uint8_t*)ent;
    uint8_t* m = *(uint8_t**)(e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)(e + 4);
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static void AlertNearbyGang(void* victim, void* aggressor, int gangType)
{
    uint8_t* pool = g_pedPool ? *g_pedPool : nullptr;
    if(!pool || !TaskNew || !KillPedCtor || !TaskMgrSetTask) return;

    uint8_t* objects = *(uint8_t**)(pool + 0);
    uint8_t* flags   = *(uint8_t**)(pool + 4);
    int size         = *(int*)(pool + 8);
    if(!objects || !flags || size <= 0) return;
    if(size > 140) size = 140;

    float vp[3];
    GetPos(victim, vp);
    const float maxD2 = 45.0f * 45.0f;

    for(int i = 0; i < size; ++i)
    {
        if(flags[i] & 0x80) continue;
        uint8_t* ally = objects + (size_t)i * 0x7CC;
        if(ally == victim || ally == aggressor) continue;
        if(*(int*)(ally + 0x59C) != gangType) continue;
        if(*(void**)(ally + 0x590)) continue; // ignora quem esta dentro de carro
        if(!PedIsAlive(ally)) continue;

        float ap[3];
        GetPos(ally, ap);
        float dx = ap[0] - vp[0], dy = ap[1] - vp[1], dz = ap[2] - vp[2];
        if(dx * dx + dy * dy + dz * dz > maxD2) continue;

        uint8_t* intel = *(uint8_t**)(ally + 0x440);
        if(!intel) continue;
        void* taskMgr = intel + 4;
        if(TaskMgrFindActive && TaskMgrFindActive(taskMgr, 1000)) continue;

        void* task = TaskNew(0x90);
        if(!task) continue;
        KillPedCtor(task, aggressor, 0, 0, 0, 0, -1);
        TaskMgrSetTask(taskMgr, task, 3, false);
    }
}

DECL_HOOKv(CPed_ProcessControl, void* self)
{
    CPed_ProcessControl(self);

    if(!IsGangPed(self) || !PedIsAlive(self)) return;
    uint8_t* p = (uint8_t*)self;

    if(*(float*)(p + 0x548) != 250.0f)
    {
        EnsureWeaponModels();

        *(float*)(p + 0x548) = 250.0f; // m_fMaxHealth
        *(float*)(p + 0x544) = 250.0f; // m_fHealth

        g_armourToggle = !g_armourToggle;
        *(float*)(p + 0x54C) = g_armourToggle ? 150.0f : 0.0f; // m_fArmour

        *(uint8_t*)(p + 0x71E) = 100; // m_nWeaponAccuracy

        int pedType = *(int*)(p + 0x59C);
        int weap = 0;
        uint8_t style = 4;
        GetGangConfig(pedType, &weap, &style);
        *(uint8_t*)(p + 0x71C) = style; // m_nFightingStyle

        if(weap > 0)
        {
            PedClearWeapons(self);
            PedGiveWeapon(self, weap, 9999, true);
            PedSetCurrentWeapon(self, weap);

            if(pedType == 8 && weap == 22)
            {
                g_dual9mmToggle = !g_dual9mmToggle;
                PedSetWeaponSkill(self, 22, g_dual9mmToggle ? 2 : 1);
            }
            else
            {
                PedSetWeaponSkill(self, weap, 2);
            }
        }
    }
}

DECL_HOOKv(ComputeDamageResponse, void* self, void* victim, void* dmgResp, bool bUnk)
{
    ComputeDamageResponse(self, victim, dmgResp, bUnk);

    if(!IsGangPed(victim)) return;
    void* attacker = *(void**)((uint8_t*)self + 0x00);
    if(!attacker) return;

    uint8_t etype = *(uint8_t*)((uint8_t*)attacker + 0x3A) & 7;
    if(etype == 2) // CVehicle -> pega motorista (atropelamento)
    {
        attacker = *(void**)((uint8_t*)attacker + 0x464);
        if(!attacker) return;
        etype = *(uint8_t*)((uint8_t*)attacker + 0x3A) & 7;
    }

    if(etype != 3 || attacker == victim || !PedIsAlive(attacker)) return;
    int vType = *(int*)((uint8_t*)victim + 0x59C);
    if(*(int*)((uint8_t*)attacker + 0x59C) == vType) return;

    AlertNearbyGang(victim, attacker, vType);
}

DECL_HOOKp(HitResponse_CreateFirstSubTask, void* self, void* ped)
{
    if(IsGangPed(ped) && PedIsAlive(ped)) return nullptr;
    return HitResponse_CreateFirstSubTask(self, ped);
}

DECL_HOOKp(HandSignalComplex_CreateFirst, void* self, void* ped)
{
    if(IsGangPed(ped)) return nullptr;
    return HandSignalComplex_CreateFirst(self, ped);
}

DECL_HOOKb(HandSignalSimple_ProcessPed, void* self, void* ped)
{
    if(IsGangPed(ped)) return true;
    return HandSignalSimple_ProcessPed(self, ped);
}

DECL_HOOKb(DoHandSignal_ProcessPed, void* self, void* ped)
{
    if(IsGangPed(ped)) return true;
    return DoHandSignal_ProcessPed(self, ped);
}

DECL_HOOKv(ComputeHandSignalResponse, void* grp, void* p1, void* p2)
{
    if(IsGangPed(p1) || IsGangPed(p2)) return;
    ComputeHandSignalResponse(grp, p1, p2);
}

extern "C" void OnModLoad()
{
    g_lib = aml->GetLibHandle("libGTASA.so");
    if(!g_lib) return;

    SYM(PedIsAlive,          "_ZNK4CPed7IsAliveEv");
    SYM(PedClearWeapons,     "_ZN4CPed12ClearWeaponsEv");
    SYM(PedGiveWeapon,       "_ZN4CPed10GiveWeaponE11eWeaponTypejb");
    SYM(PedSetCurrentWeapon, "_ZN4CPed16SetCurrentWeaponEi");
    SYM(PedSetWeaponSkill,   "_ZN4CPed14SetWeaponSkillE11eWeaponTypea");
    SYM(StreamRequestModel,  "_ZN10CStreaming12RequestModelEii");
    SYM(StreamLoadAll,       "_ZN10CStreaming22LoadAllRequestedModelsEb");
    SYM(TaskNew,             "_ZN5CTasknwEj");
    SYM(KillPedCtor,         "_ZN25CTaskComplexKillPedOnFootC1EP4CPedijjji");
    SYM(TaskMgrSetTask,      "_ZN12CTaskManager7SetTaskEP5CTaskib");
    SYM(TaskMgrFindActive,   "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SYM(g_pedPool,           "_ZN6CPools11ms_pPedPoolE");

    HOOK(CPed_ProcessControl,            aml->GetSym(g_lib, "_ZN4CPed14ProcessControlEv"));
    HOOK(ComputeDamageResponse,          aml->GetSym(g_lib, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb"));
    HOOK(HitResponse_CreateFirstSubTask, aml->GetSym(g_lib, "_ZN23CTaskComplexHitResponse18CreateFirstSubTaskEP4CPed"));
    HOOK(HandSignalComplex_CreateFirst,  aml->GetSym(g_lib, "_ZN30CTaskComplexPlayHandSignalAnim18CreateFirstSubTaskEP4CPed"));
    HOOK(HandSignalSimple_ProcessPed,    aml->GetSym(g_lib, "_ZN29CTaskSimplePlayHandSignalAnim10ProcessPedEP4CPed"));
    HOOK(DoHandSignal_ProcessPed,        aml->GetSym(g_lib, "_ZN23CTaskSimpleDoHandSignal10ProcessPedEP4CPed"));
    HOOK(ComputeHandSignalResponse,      aml->GetSym(g_lib, "_ZN18CGroupEventHandler25ComputeHandSignalResponseEP9CPedGroupP4CPedS3_"));
}
