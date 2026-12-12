#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>

MYMOD(local.gangenhancer, GangEnhancer, 1.0, user)

// Offsets verificados na libGTASA.so (ARMv7)
#define PED_STRIDE       0x7CC
#define OFF_HEALTH       0x544
#define OFF_MAX_HEALTH   0x548
#define OFF_PEDTYPE      0x59C
#define OFF_VEHICLE      0x590
#define OFF_SHOOT_RATE   0x71D
#define OFF_ACCURACY     0x71E
#define OFF_FIGHT_STYLE  0x735
#define OFF_FIGHT_EXTRA  0x736

#define GANG_HEALTH      250.0f
#define SCAN_INTERVAL_MS 400

// eFightingStyle
enum {
    STYLE_STANDARD  = 4,
    STYLE_BOXING    = 5,
    STYLE_KUNG_FU   = 6,
    STYLE_KNEE_HEAD = 7,
    STYLE_GRAB_KICK = 15,
    STYLE_ELBOWS    = 16
};

struct GangConfig {
    int     wepPrimary;
    int     wepSecondary;
    int     wepMelee;
    uint8_t fightStyle;
    uint8_t accuracy;
    uint8_t shootRate;
};

// Índice = ePedType - 7 (GANG1..GANG10)
static const GangConfig kGangs[10] = {
    { 32, 22, 1, STYLE_KNEE_HEAD, 85, 75 }, // 0: Ballas (Tec-9, Colt 45, Soco Inglês)
    { 29, 24, 5, STYLE_BOXING,    88, 80 }, // 1: Grove Street (MP5, Desert Eagle, Taco)
    { 28, 26, 4, STYLE_ELBOWS,    85, 75 }, // 2: Los Santos Vagos (Micro Uzi, Sawn-off, Faca)
    { 25, 23, 4, STYLE_KNEE_HEAD, 86, 75 }, // 3: San Fierro Rifa (Shotgun, Silenced, Faca)
    { 30, 32, 8, STYLE_KUNG_FU,   88, 80 }, // 4: Da Nang Boys (AK-47, Tec-9, Katana)
    { 31, 27, 2, STYLE_BOXING,    92, 85 }, // 5: Mafia (M4, Combat Shotgun, Taco de Golfe)
    { 30, 29, 8, STYLE_KUNG_FU,   92, 85 }, // 6: Triads (AK-47, MP5, Katana)
    { 24, 28, 7, STYLE_GRAB_KICK, 86, 78 }, // 7: Varrios Los Aztecas (Desert Eagle, Uzi, Taco Sinuca)
    { 29, 25, 6, STYLE_GRAB_KICK, 85, 75 }, // 8: Gang 9
    { 29, 25, 6, STYLE_GRAB_KICK, 85, 75 }  // 9: Gang 10
};

static const int kWeaponModels[] = {
    331, 333, 335, 336, 337, 338, 339,
    346, 347, 348, 349, 350, 351, 352, 353, 355, 356, 372
};

typedef void    (*ProcessControl_t)(void*);
typedef void    (*SetGangWeapons_t)(short gangID, int w1, int w2, int w3);
typedef void    (*GiveWeapon_t)(void* ped, int wep, uint32_t ammo, bool likeUnused);
typedef void    (*ClearWeapons_t)(void* ped);
typedef void    (*SetCurrentWeapon_t)(void* ped, int wep);
typedef void    (*SetWeaponSkill_t)(void* ped, int wep, int8_t skill);
typedef uint8_t (*IsAlive_t)(void* ped);
typedef void    (*RequestModel_t)(int modelId, int flags);
typedef void    (*LoadModels_t)(bool onlyPriority);

static ProcessControl_t   OrigProcessControl = nullptr;
static SetGangWeapons_t   SetGangWeapons     = nullptr;
static GiveWeapon_t       GiveWeapon         = nullptr;
static ClearWeapons_t     ClearWeapons       = nullptr;
static SetCurrentWeapon_t SetCurrentWeapon   = nullptr;
static SetWeaponSkill_t   SetWeaponSkill     = nullptr;
static IsAlive_t          IsAlive            = nullptr;
static RequestModel_t     RequestModel       = nullptr;
static LoadModels_t       LoadAllModels      = nullptr;

static uint8_t** g_pedPool  = nullptr;
static uint32_t* g_timeMs   = nullptr;
static uint32_t  g_lastScan = 0;
static bool      g_initDone = false;

static void InitGangDefaults() {
    if (g_initDone) return;
    g_initDone = true;

    if (RequestModel && LoadAllModels) {
        for (int i = 0; i < (int)(sizeof(kWeaponModels) / sizeof(kWeaponModels[0])); ++i) {
            RequestModel(kWeaponModels[i], 2);
        }
        LoadAllModels(false);
    }

    if (SetGangWeapons) {
        for (short g = 0; g < 10; ++g) {
            SetGangWeapons(g, kGangs[g].wepMelee, kGangs[g].wepPrimary, kGangs[g].wepSecondary);
        }
    }
}

static void UpgradeGangPed(uint8_t* ped, int idx) {
    const GangConfig& cfg = kGangs[idx];

    // Estilo de luta + combos desbloqueados + precisão/cadência
    *(uint8_t*)(ped + OFF_FIGHT_STYLE) = cfg.fightStyle;
    *(uint8_t*)(ped + OFF_FIGHT_EXTRA) = 0x3F;
    *(uint8_t*)(ped + OFF_ACCURACY)    = cfg.accuracy;
    *(uint8_t*)(ped + OFF_SHOOT_RATE)  = cfg.shootRate;

    // Aplica 250 HP e armas exclusivas apenas na primeira vez que o NPC é visto
    float maxHp = *(float*)(ped + OFF_MAX_HEALTH);
    if (maxHp != GANG_HEALTH) {
        *(float*)(ped + OFF_MAX_HEALTH) = GANG_HEALTH;
        *(float*)(ped + OFF_HEALTH)     = GANG_HEALTH;

        if (ClearWeapons && GiveWeapon && SetCurrentWeapon) {
            ClearWeapons(ped);
            GiveWeapon(ped, cfg.wepMelee, 1, true);
            GiveWeapon(ped, cfg.wepSecondary, 250, true);
            GiveWeapon(ped, cfg.wepPrimary, 500, true);

            if (SetWeaponSkill) {
                SetWeaponSkill(ped, cfg.wepPrimary, 2);   // Hitman
                SetWeaponSkill(ped, cfg.wepSecondary, 2); // Hitman
            }

            // Só equipa na mão se não estiver dentro de veículo
            if (*(void**)(ped + OFF_VEHICLE) == nullptr) {
                SetCurrentWeapon(ped, cfg.wepPrimary);
            }
        }
    }
}

static void Hook_PlayerProcessControl(void* playerPed) {
    OrigProcessControl(playerPed);
    if (!g_pedPool || !*g_pedPool || !g_timeMs) return;

    InitGangDefaults();

    uint32_t now = *g_timeMs;
    if (now - g_lastScan < SCAN_INTERVAL_MS) return;
    g_lastScan = now;

    uint8_t* pool  = *g_pedPool;
    uint8_t* objs  = *(uint8_t**)(pool + 0);
    uint8_t* flags = *(uint8_t**)(pool + 4);
    int      size  = *(int*)(pool + 8);
    if (!objs || !flags || size <= 0) return;

    for (int i = 0; i < size; ++i) {
        if (flags[i] & 0x80) continue;
        uint8_t* ped = objs + i * PED_STRIDE;
        if (ped == (uint8_t*)playerPed) continue;
        if (IsAlive && !IsAlive(ped)) continue;

        int pedType = *(int*)(ped + OFF_PEDTYPE);
        if (pedType >= 7 && pedType <= 16) {
            UpgradeGangPed(ped, pedType - 7);
        }
    }
}

extern "C" void OnModLoad() {
    void* hGTASA = (void*)aml->GetLib("libGTASA.so");
    if (!hGTASA) {
        logger->Error("GangEnhancer: libGTASA.so nao encontrada!");
        return;
    }

    SetGangWeapons   = (SetGangWeapons_t)aml->GetSym(hGTASA, "_ZN6CGangs14SetGangWeaponsEsiii");
    GiveWeapon       = (GiveWeapon_t)aml->GetSym(hGTASA, "_ZN4CPed10GiveWeaponE11eWeaponTypejb");
    ClearWeapons     = (ClearWeapons_t)aml->GetSym(hGTASA, "_ZN4CPed12ClearWeaponsEv");
    SetCurrentWeapon = (SetCurrentWeapon_t)aml->GetSym(hGTASA, "_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    SetWeaponSkill   = (SetWeaponSkill_t)aml->GetSym(hGTASA, "_ZN4CPed14SetWeaponSkillE11eWeaponTypea");
    IsAlive          = (IsAlive_t)aml->GetSym(hGTASA, "_ZNK4CPed7IsAliveEv");
    RequestModel     = (RequestModel_t)aml->GetSym(hGTASA, "_ZN10CStreaming12RequestModelEii");
    LoadAllModels    = (LoadModels_t)aml->GetSym(hGTASA, "_ZN10CStreaming22LoadAllRequestedModelsEb");

    g_pedPool = (uint8_t**)aml->GetSym(hGTASA, "_ZN6CPools11ms_pPedPoolE");
    g_timeMs  = (uint32_t*)aml->GetSym(hGTASA, "_ZN6CTimer22m_snTimeInMillisecondsE");

    uintptr_t procAddr = aml->GetSym(hGTASA, "_ZN10CPlayerPed14ProcessControlEv");
    if (procAddr) {
        aml->Hook((void*)procAddr, (void*)Hook_PlayerProcessControl, (void**)&OrigProcessControl);
    }

    logger->Info("GangEnhancer 1.0 carregado!");
}
