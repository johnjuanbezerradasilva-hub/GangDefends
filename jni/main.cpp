#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdint.h>

MYMODCFG(local.gangdefense, GangDefense, 1.0, user)

#define DEFEND_RADIUS     45.0f
#define CAR_SEARCH_RADIUS 45.0f
#define ENGAGE_DIST       16.0f
#define REACT_COOLDOWN_MS 3500
#define IGNORE_SAME_GANG  1
#define MAX_PURSUERS      10

struct CVector { float x, y, z; };
typedef uint8_t (*Bool1_t)(void*);
typedef int     (*GetRef_t)(void*);
typedef void*   (*GetEnt_t)(int);
typedef void*   (*FindTask_t)(void*, int);
typedef void*   (*TaskNew_t)(unsigned);
typedef void*   (*KillPed_t)(void*, void*, int, uint32_t, uint32_t, uint32_t, int);
typedef void*   (*EnterDrv_t)(void*, void*);
typedef void*   (*EnterPas_t)(void*, void*, int, bool);
typedef void*   (*LeaveCar_t)(void*, void*, int, int, bool, bool);
typedef void*   (*DrivePt_t)(void*, void*, const CVector*, float, int, int, float, int);
typedef void*   (*DriveBy_t)(void*, void*, const float*, float, int8_t, int8_t, bool);
typedef void    (*AddTask_t)(void*, void*, bool);
typedef void    (*SetTask_t)(void*, void*, int, bool);

static Bool1_t IsAlive; static GetRef_t GetPedRef, GetVehRef; static GetEnt_t GetPedH, GetVehH;
static FindTask_t FindActiveTask; static TaskNew_t TaskNew;
static KillPed_t KillPedC; static EnterDrv_t EnterDrvC; static EnterPas_t EnterPasC;
static LeaveCar_t LeaveCarC; static DrivePt_t DrivePtC; static DriveBy_t DriveByC;
static AddTask_t AddTask; static SetTask_t SetTask;
static uint32_t *g_timeMs = nullptr, g_vtAuto = 0;
static uint8_t **g_pedPool = nullptr, **g_vehPool = nullptr;

static void* g_lastPlayer = nullptr;
static uint32_t g_lastScan = 0, g_prevT = 0;

struct Pursuer {
    int allyRef, targetRef, carRef, seat; // seat: -1=driver, 0..2=passenger
    uint32_t orderMs, dbyMs, endMs;
    bool dismounted;
};
static Pursuer g_purs[MAX_PURSUERS];

static void GetPos(void* e, CVector* o) {
    uint8_t* m = *(uint8_t**)((uint8_t*)e + 0x14);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)((uint8_t*)e + 4);
    o->x = p[0]; o->y = p[1]; o->z = p[2];
}
static inline int PedType(void* p) { return *(int*)((uint8_t*)p + 0x59C); }
static inline bool IsGang(int pt) { return pt >= 7 && pt <= 16; }
static inline void* Drv(uint8_t* v) { return *(void**)(v + 0x464); }
static inline void* Pas(uint8_t* v, int i) { return *(void**)(v + 0x468 + 4*i); }
static inline uint8_t* Veh(void* p) { return *(uint8_t**)((uint8_t*)p + 0x590); }
static inline uint8_t* Intel(void* p) { return *(uint8_t**)((uint8_t*)p + 0x440); }
static void GivePrimary(void* p, void* t) { uint8_t* in = Intel(p); if(in && t) SetTask(in + 4, t, 3, false); }

static bool IsPoolPtr(void* ptr, uint8_t** poolPtr, size_t stride, int maxSz) {
    if(!ptr || !poolPtr || !*poolPtr) return false;
    uint8_t *pp = *poolPtr, *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
    if(!obj || !flg || sz <= 0) return false; if(sz > maxSz) sz = maxSz;
    uintptr_t p = (uintptr_t)ptr, b = (uintptr_t)obj;
    if(p < b || p >= b + (uintptr_t)sz * stride || (p - b) % stride != 0) return false;
    return !(flg[(p - b) / stride] & 0x80);
}

static bool IsCarReservedAsDriver(int vRef) {
    for(int i = 0; i < MAX_PURSUERS; ++i)
        if(g_purs[i].allyRef && g_purs[i].carRef == vRef && g_purs[i].seat == -1) return true;
    return false;
}

static int FindFreeSeatInPursuitCar(int vRef, uint8_t* v) {
    for(int s = 0; s < 3; ++s) {
        if(Pas(v, s)) continue;
        bool res = false;
        for(int i = 0; i < MAX_PURSUERS; ++i)
            if(g_purs[i].allyRef && g_purs[i].carRef == vRef && g_purs[i].seat == s) { res = true; break; }
        if(!res) return s;
    }
    return -1;
}

static uint8_t* FindCarToSteal(const CVector& pos, void* exclCar) {
    uint8_t* vp = g_vehPool ? *g_vehPool : nullptr; if(!vp) return nullptr;
    uint8_t *obj = *(uint8_t**)vp, *flg = *(uint8_t**)(vp + 4); int sz = *(int*)(vp + 8);
    if(!obj || !flg || sz <= 0) return nullptr; if(sz > 110) sz = 110;
    uint8_t* best = nullptr; float bd2 = CAR_SEARCH_RADIUS * CAR_SEARCH_RADIUS;
    for(int i = 0; i < sz; ++i) {
        if(flg[i] & 0x80) continue;
        uint8_t* v = obj + (size_t)i * 0xA2C;
        if(v == exclCar || *(uint32_t*)v != g_vtAuto) continue;
        if(IsCarReservedAsDriver(GetVehRef(v))) continue;
        void* d = Drv(v);
        if(d && (d == g_lastPlayer || IsGang(PedType(d)))) continue;
        CVector q; GetPos(v, &q);
        float dx = q.x-pos.x, dy = q.y-pos.y, dz = q.z-pos.z, d2 = dx*dx+dy*dy+dz*dz;
        if(d2 < bd2) { bd2 = d2; best = v; }
    }
    return best;
}

static bool RegisterPursuer(int aRef, int tRef, int cRef, int seat, uint32_t now) {
    for(int i = 0; i < MAX_PURSUERS; ++i) if(g_purs[i].allyRef == aRef) {
        if(now - g_purs[i].orderMs < REACT_COOLDOWN_MS) return false;
        g_purs[i] = {aRef, tRef, cRef, seat, now, 0, now + 40000, false}; return true;
    }
    for(int i = 0; i < MAX_PURSUERS; ++i) if(!g_purs[i].allyRef) {
        g_purs[i] = {aRef, tRef, cRef, seat, now, 0, now + 40000, false}; return true;
    }
    return false;
}

static void AlertGang(void* victim, void* attacker, bool needCars, void* stolenCar) {
    if(!g_pedPool || !*g_pedPool || !attacker || attacker == victim || !IsAlive(attacker)) return;
    int vGang = PedType(victim);
    if(!IsGang(vGang)) return;
#if IGNORE_SAME_GANG
    if(PedType(attacker) == vGang) return;
#endif
    uint8_t *pp = *g_pedPool, *obj = *(uint8_t**)pp, *flg = *(uint8_t**)(pp + 4); int sz = *(int*)(pp + 8);
    if(!obj || !flg || sz <= 0) return; if(sz > 140) sz = 140;

    uint32_t now = *g_timeMs;
    CVector vPos; GetPos(victim, &vPos);
    int atkRef = GetPedRef(attacker);
    int mainCarRef = 0; uint8_t* mainCar = nullptr;

    for(int i = 0; i < sz; ++i) {
        if(flg[i] & 0x80) continue;
        uint8_t* ally = obj + (size_t)i * 0x7CC;
        if(ally == victim || ally == attacker || ally == g_lastPlayer || !IsAlive(ally)) continue;
        if(PedType(ally) != vGang) continue;

        CVector aPos; GetPos(ally, &aPos);
        float dx = aPos.x-vPos.x, dy = aPos.y-vPos.y, dz = aPos.z-vPos.z;
        if(dx*dx + dy*dy + dz*dz > DEFEND_RADIUS * DEFEND_RADIUS) continue;

        if(needCars && !Veh(ally)) {
            int aRef = GetPedRef(ally);
            // Tenta entrar de passageiro no carro ja pego por um parceiro
            if(mainCar) {
                int s = FindFreeSeatInPursuitCar(mainCarRef, mainCar);
                if(s >= 0 && RegisterPursuer(aRef, atkRef, mainCarRef, s, now)) {
                    void* t = TaskNew(0x80);
                    if(t) { EnterPasC(t, mainCar, s, false); GivePrimary(ally, t); }
                    continue;
                }
            }
            // Senao procura outro carro livre para dirigir
            uint8_t* car = FindCarToSteal(aPos, stolenCar);
            if(car) {
                int cRef = GetVehRef(car);
                if(RegisterPursuer(aRef, atkRef, cRef, -1, now)) {
                    void* t = TaskNew(0x80);
                    if(t) { EnterDrvC(t, car); GivePrimary(ally, t); }
                    if(!mainCar) { mainCar = car; mainCarRef = cRef; }
                    continue;
                }
            }
        }
        uint8_t* in = Intel(ally);
        void* kt = TaskNew(0x90);
        if(in && kt) { KillPedC(kt, attacker, -1, 0, 0, 0, 1); AddTask(in, kt, false); }
    }
}

DECL_HOOKv(ComputeDamageResponse, void* self, void* victim, void* dmgResp, bool speak)
{
    ComputeDamageResponse(self, victim, dmgResp, speak);
    if(!self || !g_lastPlayer || !IsPoolPtr(victim, g_pedPool, 0x7CC, 140) || !IsAlive(victim)) return;
    if(!IsGang(PedType(victim))) return;
    void* atk = *(void**)self; if(!atk) return;

    if(IsPoolPtr(atk, g_pedPool, 0x7CC, 140)) {
        AlertGang(victim, atk, Veh(atk) != nullptr, Veh(atk));
    } else if(IsPoolPtr(atk, g_vehPool, 0xA2C, 110)) {
        void* drv = Drv((uint8_t*)atk);
        if(drv && IsPoolPtr(drv, g_pedPool, 0x7CC, 140)) AlertGang(victim, drv, true, atk);
    }
}

DECL_HOOK(void*, EnterCar_CreateFirstSubTask, void* self, void* ped)
{
    if(g_lastPlayer && ped && IsPoolPtr(ped, g_pedPool, 0x7CC, 140)) {
        uint8_t* v = *(uint8_t**)((uint8_t*)self + 0x0C);
        if(v && IsPoolPtr(v, g_vehPool, 0xA2C, 110)) {
            void* drv = Drv(v);
            if(drv && drv != ped && IsPoolPtr(drv, g_pedPool, 0x7CC, 140) && IsGang(PedType(drv))) {
                AlertGang(drv, ped, true, v);
            }
        }
    }
    return EnterCar_CreateFirstSubTask(self, ped);
}

DECL_HOOKv(PlayerPed_ProcessControl, void* self)
{
    PlayerPed_ProcessControl(self);
    uint32_t now = *g_timeMs;
    if(self != g_lastPlayer || now < g_prevT) {
        g_lastPlayer = self; g_prevT = now; g_lastScan = now;
        for(int i = 0; i < MAX_PURSUERS; ++i) g_purs[i].allyRef = 0;
        return;
    }
    g_prevT = now;
    if(now - g_lastScan < 500) return;
    g_lastScan = now;

    for(int i = 0; i < MAX_PURSUERS; ++i) {
        Pursuer& pr = g_purs[i];
        if(!pr.allyRef) continue;
        void* ally = GetPedH(pr.allyRef);
        void* tgt = GetPedH(pr.targetRef);
        if(!ally || !IsAlive(ally) || !tgt || !IsAlive(tgt) || now >= pr.endMs) {
            pr.allyRef = 0; continue;
        }
        uint8_t* av = Veh(ally);
        uint8_t* car = (uint8_t*)GetVehH(pr.carRef);

        if(av && !pr.dismounted) {
            CVector aPos, tPos; GetPos(av, &aPos); GetPos(tgt, &tPos);
            float dx = tPos.x-aPos.x, dy = tPos.y-aPos.y;
            if(dx*dx + dy*dy <= ENGAGE_DIST * ENGAGE_DIST) {
                pr.dismounted = true;
                void* lt = TaskNew(0x80); if(lt) { LeaveCarC(lt, av, 0, 0, true, false); GivePrimary(ally, lt); }
            } else if(pr.seat == -1 && Drv(av) == ally && now - pr.orderMs >= 1600) {
                pr.orderMs = now;
                void* dt = TaskNew(0x90); if(dt) { DrivePtC(dt, av, &tPos, 34.0f, 0, 0, 8.0f, 2); GivePrimary(ally, dt); }
            } else if(pr.seat >= 0 && Drv(av) != ally && now - pr.dbyMs >= 3200) {
                pr.dbyMs = now;
                void* db = TaskNew(0x80);
                if(db) { DriveByC(db, tgt, nullptr, 100.0f, 90, 4, pr.seat != 1); GivePrimary(ally, db); }
            }
        } else if(!av && pr.dismounted) {
            uint8_t* in = Intel(ally);
            if(in && !FindActiveTask(in + 4, 1000)) {
                void* kt = TaskNew(0x90); if(kt) { KillPedC(kt, tgt, -1, 0, 0, 0, 1); SetTask(in + 4, kt, 3, false); }
            }
        } else if(!av && car && Drv(car) && Drv(car) != ally && pr.seat == -1) {
            pr.allyRef = 0; // carro ja foi tomado por outro, libera slot
        }
    }
}

#define SYM(v, t, n) if(!(v = (t)aml->GetSym(h, n))) return
extern "C" void OnModLoad()
{
    void* h = aml->GetLibHandle("libGTASA.so"); if(!h) return;
    SYM(IsAlive, Bool1_t, "_ZNK4CPed7IsAliveEv");
    SYM(GetPedRef, GetRef_t, "_ZN6CPools9GetPedRefEP4CPed");
    SYM(GetVehRef, GetRef_t, "_ZN6CPools13GetVehicleRefEP8CVehicle");
    SYM(GetPedH, GetEnt_t, "_ZN6CPools6GetPedEi");
    SYM(GetVehH, GetEnt_t, "_ZN6CPools10GetVehicleEi");
    SYM(FindActiveTask, FindTask_t, "_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    SYM(TaskNew, TaskNew_t, "_ZN5CTasknwEj");
    SYM(KillPedC, KillPed_t, "_ZN25CTaskComplexKillPedOnFootC1EP4CPedijjji");
    SYM(EnterDrvC, EnterDrv_t, "_ZN28CTaskComplexEnterCarAsDriverC1EP8CVehicle");
    SYM(EnterPasC, EnterPas_t, "_ZN31CTaskComplexEnterCarAsPassengerC1EP8CVehicleib");
    SYM(LeaveCarC, LeaveCar_t, "_ZN20CTaskComplexLeaveCarC1EP8CVehicleiibb");
    SYM(DrivePtC, DrivePt_t, "_ZN24CTaskComplexDriveToPointC1EP8CVehicleRK7CVectorfiifi");
    SYM(DriveByC, DriveBy_t, "_ZN22CTaskSimpleGangDriveByC1EP7CEntityPK7CVectorfaab");
    SYM(AddTask, AddTask_t, "_ZN16CPedIntelligence26AddTaskPrimaryMaybeInGroupEP5CTaskb");
    SYM(SetTask, SetTask_t, "_ZN12CTaskManager7SetTaskEP5CTaskib");
    SYM(g_timeMs, uint32_t*, "_ZN6CTimer22m_snTimeInMillisecondsE");
    SYM(g_pedPool, uint8_t**, "_ZN6CPools11ms_pPedPoolE");
    SYM(g_vehPool, uint8_t**, "_ZN6CPools15ms_pVehiclePoolE");
    uint32_t vt = (uint32_t)aml->GetSym(h, "_ZTV11CAutomobile");
    if(!vt) return; g_vtAuto = vt + 8;

    HOOKSYM(ComputeDamageResponse, h, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb");
    HOOKSYM(EnterCar_CreateFirstSubTask, h, "_ZN20CTaskComplexEnterCar18CreateFirstSubTaskEP4CPed");
    HOOKSYM(PlayerPed_ProcessControl, h, "_ZN10CPlayerPed14ProcessControlEv");
    }
