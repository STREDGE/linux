// Операция «Засада» — см. raid.h. Подмога колонны — обычные экипажи рации (wanted.cpp: едут за Артёмом, сами бьют
// тех, кто целится в него или в полицию); на время операции они не уезжают по таймеру (wanted::RaidHold).
#include "raid.h"

#include <math.h>
#include <stdio.h>
#include <algorithm>
#include <string>
#include <vector>

#include <swat/sgame.h>

#include "base.h"
#include "game.h"
#include "intro.h"
#include "log.h"
#include "ui.h"
#include "wanted.h"

using namespace swat;

namespace raid
{
namespace
{
    constexpr unsigned kRadio = 0x9AD08A;          // цвет рации (как у подмоги)
    constexpr int kGangType = 7;                   // все банды одним типом педа — друг друга не стреляют, «объединились»
    constexpr int kEnforcer = 427;

    // Точки в районах банд Лос-Сантоса (снап к ближайшему узлу дороги — высота берётся из него)
    struct Spot { const char* where; float x, y, z; };
    const Spot kSpots[] = {
        { "в Гантоне, у тупика Гроув-стрит",      2486.0f, -1667.0f, 13.3f },
        { "в Айдлвуде, у заправки",                1941.0f, -1772.0f, 13.4f },
        { "в Джефферсоне, у мотеля",               2220.0f, -1155.0f, 25.8f },
        { "в Глен-парке",                          1968.0f, -1199.0f, 25.0f },
        { "в Эль-Короне",                          1830.0f, -2030.0f, 13.4f },
        { "в Уиллоуфилде, у железной дороги",      2500.0f, -2000.0f, 13.5f },
        { "в Плайя-дель-Севиль",                   2760.0f, -1950.0f, 13.5f },
        { "в Ист-Бич",                             2770.0f, -1500.0f, 20.0f },
        { "в Лос-Флоресе",                         2650.0f, -1290.0f, 48.0f },
        { "в Литтл-Мексико",                       1770.0f, -1890.0f, 13.5f },
    };
    const int kGangModels[] = { 102, 103, 104, 108, 109, 114, 115 };   // Ballas, Vagos, Aztecas — вместе
    const int kGangCars[] = { 412, 567, 492 };                          // Voodoo, Savanna, Greenwood
    constexpr int kBossModel = 113;                                    // «Хозяин» — в костюме
    const int kGuns[] = { 30, 32, 28, 25, 22, 30, 24 };                 // АК, Tec-9, Узи, дробовик, пистолет, АК, «Дигл»

    enum Stage { S_IDLE, S_GATHER, S_ARRIVE, S_FIGHT, S_FINALE };
    struct Gang { int ref = 0, car = 0, wave = 0, target = 0, seat = -1; bool boss = false, mounted = false; uint32_t taskAt = 0, born = 0; };
    struct State
    {
        Stage st = S_IDLE;
        V3 at; std::string where;
        int blip = 0, bossRef = 0, bossBlip = 0;
        int joined = 0, wave = 0, kills = 0, peak = 0;
        uint32_t startAt = 0, nextJoin = 0, arriveAt = 0, waveAt = 0, finaleAt = 0, farSince = 0, scanAt = 0;
        bool ambushSaid = false, reinforce = false, bossDown = false;
    } g;
    std::vector<Gang> g_gang;
    std::vector<int> g_gangCars;
    uint32_t g_inCarSince = 0, g_rollAt = 0, g_cooldownUntil = 0;

    uint32_t Now() { return NowMs(); }
    bool Ago(uint32_t t, uint32_t ms) { uint32_t n = Now(); return n < t || n - t >= ms; }
    void Radio(const std::string& who, const std::string& text, float sec = 4.5f) { ui::Subtitle(who, text, sec, kRadio); LOG("ЗАСАДА", "%s: %s", who.c_str(), text.c_str()); }
    bool Loaded(const std::vector<int>& m) { bool all = true; for(int x : m) if(!Is(0x0248, { Ai(x) })) { Do(0x0247, { Ai(x) }); all = false; } return all; }
    std::vector<int> AllModels()
    {
        std::vector<int> m(std::begin(kGangModels), std::end(kGangModels));
        m.insert(m.end(), std::begin(kGangCars), std::end(kGangCars));
        m.push_back(kBossModel);
        return m;
    }
    const char* Side(const V3& from, const V3& to)
    {   // откуда пришли (градусы игры: 0 — север, против часовой)
        float h = fmodf(Heading(from, to) + 360.0f, 360.0f);
        return h < 45 || h >= 315 ? "с севера" : h < 135 ? "с запада" : h < 225 ? "с юга" : "с востока";
    }
    int Alive(int wave = -1) { int n = 0; for(auto& x : g_gang) if(wave < 0 || x.wave == wave) n++; return n; }

    // место для бандита: узел тротуара у точки, по возможности не на глазах, на загруженной земле
    bool SpotNear(const V3& c, float rMin, float rMax, float dir, float spread, V3& out)
    {
        for(int i = 0; i < 10; ++i)
        {
            V3 probe = Add(c, Mul(Dir(dir + Rnd(-spread, spread)), Rnd(rMin, rMax)));
            V3 n;
            if(!ClosestPedNode(probe, n)) { n = probe; n.z = GroundZ(probe.x, probe.y, c.z + 10); }
            float d = Dist2(n, c);
            if(d < rMin * 0.6f || d > rMax * 1.6f || fabsf(n.z - c.z) > 8) continue;
            if(i < 7 && OnScreen(Add(n, Mk(0, 0, 1)), 1.2f)) continue;
            if(!base::GroundSolid(n.x, n.y, n.z)) continue;
            out = n; return true;
        }
        return false;
    }
    // ближайший «враг» для бандита: Артём или полицейский у точки
    int NearestFoe(const V3& from)
    {
        uintptr_t pl = Player();
        int best = pl && PedAlive(pl) ? PlayerRef() : 0; float bd = best ? Dist(Pos(pl), from) : 1e9f;
        ForEachPed([&](uintptr_t p) {
            if(!PedAlive(p) || p == pl || !IsCopType(PedType(p))) return;
            float d = Dist(Pos(p), from);
            if(d < bd && d < 120) { bd = d; best = Ref(p); }
        });
        return best;
    }
    void Arm(int ref, int gun, bool boss)
    {
        GiveWeapon(ref, gun, 400);
        Do(0x02E2, { Ai(ref), Ai(boss ? 70 : 45) });                                       // SET_CHAR_ACCURACY
        Do(0x077A, { Ai(ref), Ai(4), Ai(0) });                                               // SET_CHAR_RELATIONSHIP: ненавидит игрока
        Do(0x077A, { Ai(ref), Ai(4), Ai(6) });                                               // …и полицию
        if(boss)
        {
            Do(0x0223, { Ai(ref), Ai(400) });                                                // SET_CHAR_HEALTH
            Do(0x035F, { Ai(ref), Ai(100) });                                                // ADD_ARMOUR_TO_CHAR
            Do(0x0446, { Ai(ref), Ai(0) });                                                  // SET_CHAR_SUFFERS_CRITICAL_HITS 0 — не с одного выстрела в голову
        }
    }
    int SpawnFoot(const V3& at, int wave, bool boss)
    {
        int model = boss ? kBossModel : kGangModels[RndI(0, (int)(sizeof(kGangModels) / sizeof(kGangModels[0])) - 1)];
        int ref = OutI(0x009A, { Ai(kGangType), Ai(model), Af(at.x), Af(at.y), Af(at.z + 0.6f), Aoi() });   // CREATE_CHAR
        if(ref <= 0) return 0;
        Arm(ref, boss ? 31 : kGuns[RndI(0, (int)(sizeof(kGuns) / sizeof(kGuns[0])) - 1)], boss);
        Gang x; x.ref = ref; x.wave = wave; x.boss = boss; x.born = Now();
        g_gang.push_back(x);
        return ref;
    }
    // волна пеших: несколько групп с разных сторон
    int FootWave(int wave, int groups, int perGroup)
    {
        V3 pp = Pos(Player());
        float base = Heading(g.at, pp) + 180.0f;                                              // начинаем «за спиной» точки
        int made = 0;
        for(int k = 0; k < groups; ++k)
        {
            V3 c;
            if(!SpotNear(g.at, 28, 55, base + k * (360.0f / groups), 35, c)) continue;
            for(int i = 0; i < perGroup; ++i)
            {
                V3 p = Add(c, Mk(Rnd(-2.5f, 2.5f), Rnd(-2.5f, 2.5f), 0));
                p.z = GroundZ(p.x, p.y, c.z + 2);
                if(fabsf(p.z - c.z) > 2) p = c;
                if(SpawnFoot(p, wave, false)) made++;
            }
        }
        return made;
    }
    // волна машин: подъезжают к точке, пассажиры стреляют из окон, у точки все выходят
    int CarWave(int wave, int cars)
    {
        int made = 0;
        const char* from = nullptr;
        for(int k = 0; k < cars; ++k)
        {
            V3 at; float h = 0; bool ok = false;
            for(int i = 0; i < 10 && !ok; ++i)
            {
                V3 probe = Add(g.at, Mul(Dir(Rnd(0, 360)), Rnd(130, 210)));
                if(!NthCarNode(probe, 1, at, h)) continue;
                if(OnScreen(Add(at, Mk(0, 0, 1)), 3) || !base::GroundSolid(at.x, at.y, at.z)) continue;
                ok = true;
            }
            if(!ok) continue;
            int model = kGangCars[RndI(0, (int)(sizeof(kGangCars) / sizeof(kGangCars[0])) - 1)];
            int car = OutI(0x00A5, { Ai(model), Af(at.x), Af(at.y), Af(at.z + 0.5f), Aoi() });   // CREATE_CAR
            if(car <= 0) continue;
            float toT = Heading(at, g.at);
            Do(0x0175, { Ai(car), Af(fabsf(AngDiff(h, toT)) < 90 ? h : h + 180) });
            g_gangCars.push_back(car);
            int seats = std::min(2, std::max(0, OutI(0x01EA, { Ai(car), Aoi() })));          // GET_MAXIMUM_NUMBER_OF_PASSENGERS
            for(int s = -1; s < seats; ++s)
            {
                int gm = kGangModels[RndI(0, (int)(sizeof(kGangModels) / sizeof(kGangModels[0])) - 1)];
                int ref = s < 0 ? OutI(0x0129, { Ai(car), Ai(kGangType), Ai(gm), Aoi() })                    // CREATE_CHAR_INSIDE_CAR
                                : OutI(0x01C8, { Ai(car), Ai(kGangType), Ai(gm), Ai(s), Aoi() });           // CREATE_CHAR_AS_PASSENGER
                if(ref <= 0) continue;
                Arm(ref, s < 0 ? 32 : (s == 0 ? 30 : 28), false);
                Gang x; x.ref = ref; x.car = car; x.wave = wave; x.seat = s; x.mounted = true; x.born = Now();
                g_gang.push_back(x); made++;
            }
            if(!from) from = Side(g.at, at);
        }
        if(made) Radio("Центр", std::string("К ним подмога — машины ") + (from ? from : "") + "! Держите их на подъезде!");
        return made;
    }
    void BossWave()
    {
        V3 pp = Pos(Player());
        V3 c;
        if(!SpotNear(g.at, 40, 60, Heading(g.at, pp) + 180.0f, 60, c) && !SpotNear(g.at, 30, 70, Rnd(0, 360), 180, c)) return;
        int boss = SpawnFoot(c, 3, true);
        for(int i = 0; i < 4; ++i)
        {
            V3 p = Add(c, Mk(Rnd(-3, 3), Rnd(-3, 3), 0)); p.z = GroundZ(p.x, p.y, c.z + 2); if(fabsf(p.z - c.z) > 2) p = c;
            SpawnFoot(p, 3, false);
        }
        if(boss)
        {
            g.bossRef = boss;
            g.bossBlip = OutI(0x0187, { Ai(boss), Aoi() });                                    // ADD_BLIP_FOR_CHAR
            if(g.bossBlip > 0) Do(0x0165, { Ai(g.bossBlip), Ai(0) });                         // красный
            ui::Title("ХОЗЯИН", 2.5f);
            Radio("Сержант", std::string("Это Хозяин — Вито Сальгадо! Он их всех и собрал. Идёт ") + Side(g.at, c) + " с охраной!");
            ui::Objective("Убей Хозяина — без него банды разбегутся", 6.0f);
        }
    }

    void Cleanup(bool keepGangFighting)
    {
        if(g.blip > 0) Do(0x0164, { Ai(g.blip) });                                            // REMOVE_BLIP
        if(g.bossBlip > 0) Do(0x0164, { Ai(g.bossBlip) });
        g.blip = g.bossBlip = 0;
        for(auto& x : g_gang) if(Is(0x056D, { Ai(x.ref) })) Do(0x01C2, { Ai(x.ref) });      // MARK_CHAR_AS_NO_LONGER_NEEDED
        for(int c : g_gangCars) if(Is(0x056E, { Ai(c) })) Do(0x01C3, { Ai(c) });            // MARK_CAR_AS_NO_LONGER_NEEDED
        (void)keepGangFighting;
        g_gang.clear(); g_gangCars.clear();
        for(int m : AllModels()) Do(0x0249, { Ai(m) });
        ui::Counter("", -1);
        wanted::RaidHold(false);
    }
    void Finish(bool ok, const char* why)
    {
        LOG("ЗАСАДА", "операция %s: %s (бандитов положено %d)", ok ? "завершена" : "провалена", why, g.kills);
        if(ok)
        {
            int pay = 1500 + std::min(40, g.kills) * 50;
            game::AddMoney(pay); base::AddEarned(pay); base::AddCall();
            ui::Result(true, "ОПЕРАЦИЯ «ЗАСАДА»", "+$" + std::to_string(pay) + ", бандитов положено: " + std::to_string(g.kills));
        }
        else ui::Result(false, "ОПЕРАЦИЯ «ЗАСАДА»", why);
        Cleanup(true);
        g = State();
        g_cooldownUntil = Now() + 7 * 60 * 1000;                                               // следующая — не раньше чем через 7 минут
    }

    bool Start()
    {
        V3 pp = Pos(Player());
        std::vector<int> idx;
        for(int i = 0; i < (int)(sizeof(kSpots) / sizeof(kSpots[0])); ++i)
        {
            float d = Dist2(Mk(kSpots[i].x, kSpots[i].y, kSpots[i].z), pp);
            if(d > 450 && d < 1500) idx.push_back(i);
        }
        if(idx.empty()) return false;
        const Spot& sp = kSpots[idx[RndI(0, (int)idx.size() - 1)]];
        V3 at; float h = 0;
        if(!NthCarNode(Mk(sp.x, sp.y, sp.z), 1, at, h)) at = Mk(sp.x, sp.y, sp.z);
        g = State();
        g.st = S_GATHER; g.at = at; g.where = sp.where; g.startAt = Now(); g.nextJoin = Now() + 9000;
        g.blip = OutI(0x018A, { Af(at.x), Af(at.y), Af(at.z), Aoi() });                       // ADD_BLIP_FOR_COORD
        wanted::RaidHold(true);
        Loaded(AllModels());                                                                   // заказать модели заранее
        Radio("Центр", std::string("Всем экипажам! Стрельба ") + sp.where + ": банды делят товар. Старший — S.W.A.T. Собираемся колонной.", 6.0f);
        ui::Objective("Веди колонну к точке на карте — экипажи пристраиваются по пути", 7.0f);
        LOG("ЗАСАДА", "старт: %s (%.0f, %.0f), до точки %.0f м", sp.where, at.x, at.y, Dist2(at, pp));
        return true;
    }

    // колонна: экипажи по одному пристраиваются позади Артёма
    void Gather()
    {
        static const int kinds[] = { 0, 2, 0, 1, 0 };
        static const char* lines[][2] = {
            { "Патруль 7-Адам", "Пристраиваюсь в хвост колонны." },
            { "FBI", "Два агента с вами, идём следом." },
            { "Патруль 3-Линкольн", "Я за вами, мигалки включены." },
            { "S.W.A.T.-2", "«Энфорсер» за тобой, Артём. Стволы готовы." },
            { "Патруль 9-Мэри", "Замыкаю колонну." },
        };
        if(g.joined >= 5 || Now() < g.nextJoin) return;
        uintptr_t pl = Player();
        uintptr_t pv = PedVehicle(pl);
        V3 pp = Pos(pl);
        V3 behind = pv ? Add(pp, Mul(Dir(EntHeading(pv) + 180), 60.0f)) : pp;                  // появляются позади
        if(wanted::RaidUnit(kinds[g.joined], behind.x, behind.y, behind.z))
        {
            Radio(lines[g.joined][0], lines[g.joined][1], 3.5f);
            g.joined++;
            g.nextJoin = Now() + (uint32_t)RndI(10000, 17000);
        }
        else g.nextJoin = Now() + 3000;
    }

    void GangFrame()
    {
        V3 pp = Pos(Player());
        for(auto it = g_gang.begin(); it != g_gang.end();)
        {
            Gang& x = *it;
            if(!Is(0x056D, { Ai(x.ref) }) || !RefAlive(x.ref))
            {
                if(x.boss) g.bossDown = true;
                g.kills++;
                if(Is(0x056D, { Ai(x.ref) })) Do(0x01C2, { Ai(x.ref) });
                it = g_gang.erase(it); continue;
            }
            uintptr_t p = Ped(x.ref);
            V3 me = Pos(p);
            if(x.mounted)
            {   // в машине: водитель — к точке; пассажиры — из окон; у точки или встали — все наружу
                uintptr_t v = PedVehicle(p);
                if(!v) { x.mounted = false; x.taskAt = 0; ++it; continue; }
                if(!Ago(x.taskAt, 3000)) { ++it; continue; }
                x.taskAt = Now();
                bool arrived = Dist2(me, g.at) < 24 || Dist2(me, pp) < 18 || (Speed(v) < 0.6f && Ago(x.born, 9000));
                if(arrived) { if(x.seat < 0) Do(0x068B, { Ai(VehRef(v)) }); x.mounted = false; ++it; continue; }   // TASK_EVERYONE_LEAVE_CAR
                if(x.seat < 0) Do(0x05D1, { Ai(x.ref), Ai(VehRef(v)), Af(g.at.x), Af(g.at.y), Af(g.at.z), Af(30.0f), Ai(0), Ai(-1), Ai(2) });   // TASK_CAR_DRIVE_TO_COORD
                else if(Dist(me, pp) < 70) Do(0x0713, { Ai(x.ref), Ai(PlayerRef()), Ai(-1), Af(0), Af(0), Af(0), Af(70.0f), Ai(4), Ai(x.seat == 0 ? 1 : 0), Ai(60) });   // TASK_DRIVE_BY
                ++it; continue;
            }
            if(PedVehicle(p)) { ++it; continue; }                                               // ещё вылезает
            bool lost = !x.target || !RefAlive(x.target) || Dist(RefPos(x.target), me) > 90;
            if(lost || Ago(x.taskAt, 9000))
            {
                int t = NearestFoe(me);
                if(t && (t != x.target || Ago(x.taskAt, 9000))) { Do(0x05E2, { Ai(x.ref), Ai(t) }); x.target = t; }   // TASK_KILL_CHAR_ON_FOOT
                x.taskAt = Now();
            }
            ++it;
        }
        g.peak = std::max(g.peak, (int)g_gang.size());
    }

    bool PlayerDown() { uintptr_t pl = Player(); return !pl || !PedAlive(pl); }
}

bool Active() { return g.st != S_IDLE; }

void Reset()
{   // после загрузки людей/машин операции уже нет (игра их не сохраняет) — только состояние
    g = State(); g_gang.clear(); g_gangCars.clear(); g_inCarSince = 0; g_rollAt = 0; g_cooldownUntil = 0;
}

void BeforeSave()
{
    if(g.blip > 0) Do(0x0164, { Ai(g.blip) });
    if(g.bossBlip > 0) Do(0x0164, { Ai(g.bossBlip) });
    g.blip = g.bossBlip = 0;
}
void AfterSave()
{
    if(g.st == S_IDLE) return;
    if(g.st != S_FINALE) g.blip = OutI(0x018A, { Af(g.at.x), Af(g.at.y), Af(g.at.z), Aoi() });
    if(g.bossRef && RefAlive(g.bossRef)) { g.bossBlip = OutI(0x0187, { Ai(g.bossRef), Aoi() }); if(g.bossBlip > 0) Do(0x0165, { Ai(g.bossBlip), Ai(0) }); }
}

void Frame()
{
    uintptr_t pl = Player();
    if(!pl) return;
    uint32_t now = Now();
    if(g.st == S_IDLE)
    {   // за рулём «Энфорсера» — время от времени вызов по рации
        uintptr_t v = PedVehicle(pl);
        bool inEnforcer = v && VehDriver(v) == pl && Model(v) == kEnforcer;
        if(!inEnforcer) { g_inCarSince = 0; return; }
        if(!g_inCarSince) { g_inCarSince = now; g_rollAt = now; return; }
        if(!Ago(g_inCarSince, 20000) || !Ago(g_rollAt, 20000) || now < g_cooldownUntil) return;
        g_rollAt = now;
        if(intro::Active() || base::AlarmOn() || wanted::CallActive()) return;
        if(RndI(0, 99) >= 35) return;
        Start();
        return;
    }
    V3 pp = Pos(pl);
    float d = Dist2(pp, g.at);
    if(PlayerDown()) { Finish(false, "Артём ранен — операцию сорвали"); return; }
    switch(g.st)
    {
        case S_GATHER:
        {
            Gather();
            if(Ago(g.startAt, 6 * 60 * 1000)) { Radio("Центр", "Отбой, экипажи возвращаются. Банды разошлись."); Finish(false, "колонна не доехала"); return; }
            if(d > 1700) { if(!g.farSince) g.farSince = now; else if(Ago(g.farSince, 40000)) { Radio("Центр", "Отбой — S.W.A.T. уехал с маршрута."); Finish(false, "ты уехал от точки"); return; } }
            else g.farSince = 0;
            if(d < 90 && Loaded(AllModels()))
            {
                g.st = S_ARRIVE; g.arriveAt = now;
                Radio("Центр", "Вы на месте. Доложите обстановку.", 3.5f);
            }
            break;
        }
        case S_ARRIVE:
        {
            Gather();
            if((d < 50 || Ago(g.arriveAt, 7000)) && !g.ambushSaid)
            {
                g.ambushSaid = true;
                if(g.blip > 0) { Do(0x0164, { Ai(g.blip) }); g.blip = 0; }
                int n = FootWave(1, 3, 3);
                if(!n) { g.arriveAt = now; g.ambushSaid = false; break; }                       // нет места рядом — чуть позже
                ui::Title("ЗАСАДА!", 2.5f);
                Radio("Сержант", "Засада! Нас ждали — тут все банды разом!");
                ui::Objective("Отбейся: банды со всех сторон", 6.0f);
                g.st = S_FIGHT; g.wave = 1; g.waveAt = now;
                LOG("ЗАСАДА", "засада: волна 1 — %d бандитов", n);
            }
            break;
        }
        case S_FIGHT:
        {
            if(!Ago(g.scanAt, 400)) break;
            g.scanAt = now;
            GangFrame();
            int alive = (int)g_gang.size();
            ui::Counter("Бандитов", alive);
            if(g.wave == 1 && (Alive(1) <= 3 || Ago(g.waveAt, 45000)))
            {
                g.wave = 2; g.waveAt = now;
                int n = CarWave(2, 2) + FootWave(2, 1, 3);
                LOG("ЗАСАДА", "волна 2 — %d бандитов", n);
                if(!g.reinforce) { g.reinforce = true; wanted::RaidUnit(1, pp.x, pp.y, pp.z); Radio("Центр", "Высылаем ещё S.W.A.T., держитесь!", 3.0f); }
            }
            else if(g.wave == 2 && (Alive(2) <= 2 || Ago(g.waveAt, 50000)))
            {
                g.wave = 3; g.waveAt = now;
                BossWave();
                LOG("ЗАСАДА", "волна 3 — Хозяин %s", g.bossRef ? "вышел" : "не нашлось места");
            }
            if(g.wave == 3 && (g.bossDown || (!g.bossRef && Ago(g.waveAt, 5000))))
            {   // главаря нет — остатки разбегаются: розыск 2 звезды (полиция и отряд ловят, можно задержать)
                g.st = S_FINALE; g.finaleAt = now;
                if(g.bossBlip > 0) { Do(0x0164, { Ai(g.bossBlip) }); g.bossBlip = 0; }
                Radio("Сержант", g.bossRef ? "Хозяин готов! Остальные бегут — берите кого успеете!" : "Они ломаются! Бегут — берите кого успеете!");
                for(auto& x : g_gang) wanted::SetStars(x.ref, 2, "засада: разбегается");
                g_gang.clear();                                                                    // дальше ими занимается розыск
                ui::Counter("", -1);
            }
            if(d > 260) { if(!g.farSince) g.farSince = now; else if(Ago(g.farSince, 25000)) { Finish(false, "ты ушёл с места боя"); return; } }
            else g.farSince = 0;
            break;
        }
        case S_FINALE:
            if(Ago(g.finaleAt, 9000))
            {
                Radio("Центр", "Операция завершена. Район чист — банды этот день запомнят. Отличная работа, S.W.A.T.", 6.0f);
                Finish(true, "победа");
            }
            break;
        default: break;
    }
}
}
