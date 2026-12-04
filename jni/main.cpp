#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>

MYMODCFG(local.gangdefense, GangDefense, 1.0, user)

#define DEFEND_RADIUS     45.0f
#define REACT_COOLDOWN_MS 3000
#define IGNORE_SAME_GANG  1
#define MAX_TRACKED       32

typedef uint8_t (*Bool1_t)(void*);
typedef int     (*GetRef_t)(void*);
typedef void*   (*FindTask_t)(void*, int);
typedef void*   (*TaskNew_t)(unsigned);
typedef void*   (*KillPed_t)(void*, void*, int, uint32_t, uint32_t, uint32_t, int);
typedef void    (*AddTask_t)(void*, void*, bool);

static Bool1_t IsAlive;
static GetRef_t GetPedRef;
static FindTask_t FindActiveTask;
static TaskNew_t TaskNew;
static KillPed_t KillPedC;
static AddTask_t AddTask;
static uint32_t* g_timeMs = nullptr;
static uint8_t **g_pedPool = nullptr, **g_vehPool = nullptr;

struct Cd { int ref; uint32_t ms; };
static Cd g_cd[MAX_TRACKED];

static void GetPos(void* e, float* o) {
    uint8_t* m = *(uint8_t**)((uint8_t*)e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)((uint8_t*)e + 4);
    o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
}
static inline int PedType(void* p) { return *(int*)((uint8_t*)p + 0x59C); }
static inline bool IsGang(int pt) { return pt >= 7 && pt <= 16; }
static inline void* Drv(uint8_t* v) { return *(void**)(v + 0x464); }

static bool IsPoolPtr(void* ptr, uint8_t** poolPtr, size_t stride, int maxSz) {
    if(!ptr || !poolPtr || !*poolPtr) return false;
    uint8_t *pp = *poolPtr, *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
    if(!obj || !flg || sz <= 0) return false; if(sz > maxSz) sz = maxSz;
    uintptr_t p = (uintptr_t)ptr, b = (uintptr_t)obj;
    if(p < b || p >= b + (uintptr_t)sz * stride || (p - b) % stride != 0) return false;
    return !(flg[(p - b) / stride] & 0x80);
}

static Cd* GetCd(int ref) {
    Cd* old = &g_cd[0];
    for(int i = 0; i < MAX_TRACKED; ++i) {
        if(g_cd[i].ref == ref) return &g_cd[i];
        if(!g_cd[i].ref) { g_cd[i] = {ref, 0}; return &g_cd[i]; }
        if(g_cd[i].ms < old->ms) old = &g_cd[i];
    }
    *old = {ref, 0}; return old;
}

DECL_HOOKv(ComputeDamageResponse, void* self, void* victim, void* dmgResp, bool speak)
{
    ComputeDamageResponse(self, victim, dmgResp, speak);
    if(!self || !IsPoolPtr(victim, g_pedPool, 0x7CC, 140) || !IsAlive(victim)) return;

    int vGang = PedType(victim);
    if(!IsGang(vGang)) return;

    void* atk = *(void**)self;
    if(!atk) return;
    if(!IsPoolPtr(atk, g_pedPool, 0x7CC, 140)) {
        if(!IsPoolPtr(atk, g_vehPool, 0xA2C, 110)) return;
        atk = Drv((uint8_t*)atk);
        if(!IsPoolPtr(atk, g_pedPool, 0x7CC, 140)) return;
    }
    if(atk == victim || !IsAlive(atk)) return;

#if IGNORE_SAME_GANG
    if(PedType(atk) == vGang) return;
#endif

    uint32_t now = *g_timeMs;
    float vPos[3]; GetPos(victim, vPos);
    uint8_t *pp = *g_pedPool, *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
    if(sz > 140) sz = 140;

    for(int i = 0; i < sz; ++i) {
        if(flg[i] & 0x80) continue;
        uint8_t* ally = obj + (size_t)i * 0x7CC;
        if(ally == victim || ally == atk || !IsAlive(ally) || PedType(ally) != vGang) continue;

        float aPos[3]; GetPos(ally, aPos);
        float dx = aPos[0]-vPos[0], dy = aPos[1]-vPos[1], dz = aPos[2]-vPos[2];
        if(dx*dx + dy*dy + dz*dz > DEFEND_RADIUS * DEFEND_RADIUS) continue;

        uint8_t* in = *(uint8_t**)(ally + 0x440);
        if(!in) continue;
        uint8_t* kt = (uint8_t*)FindActiveTask(in + 4, 1000);
        if(kt && *(void**)(kt + 0x10) == atk) continue;

        Cd* cd = GetCd(GetPedRef(ally));
        if(cd->ms && now - cd->ms < REACT_COOLDOWN_MS) continue;

        void* t = TaskNew(0x90);
        if(t) { KillPedC(t, atk, -1, 0, 0, 0, 1); AddTask(in, t, false); cd->ms = now; }
    }
}

#define SYM(v, t, n) if(!(v = (t)aml->GetSym(h, n))) return
extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so"); if(!h) return;
    SYM(IsAlive, Bool1_t, "_ZNK4CPed7IsAliveEv");
    SYM(GetPedRef, GetRef_t, "_ZN6CPools9GetPedRefEP4CPed");
    SYM(FindActiveTask, FindTask_t, "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SYM(TaskNew, TaskNew_t, "_ZN5CTasknwEj");
    SYM(KillPedC, KillPed_t, "_ZN25CTaskComplexKillPedOnFootC1EP4CPedijjji");
    SYM(AddTask, AddTask_t, "_ZN16CPedIntelligence26AddTaskPrimaryMaybeInGroupEP5CTaskb");
    SYM(g_timeMs, uint32_t*, "_ZN6CTimer22m_snTimeInMillisecondsE");
    SYM(g_pedPool, uint8_t**, "_ZN6CPools11ms_pPedPoolE");
    SYM(g_vehPool, uint8_t**, "_ZN6CPools15ms_pVehiclePoolE");

    HOOKSYM(ComputeDamageResponse, h, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb");
    }
