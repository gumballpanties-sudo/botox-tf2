#include "killfeed.h"
#include "killfeed_custom.h"         // KillfeedCustom_OnEvent
#include "../visuals/skins.h"
#include "../visuals/hats.h"       // Hats_OnGameEvent: spawn / resupply snapshot
#include "../misc/game_events.h"   // hit marker/sound, death particles, score popup -- piggyback, no new hook
#include "../misc/names.h"          // custom names: on-kill cycle trigger
#include "../lua/lua.h"             // lua game events
#include "../../hooks/crashlog.h"   // CrashSpan: stutter probe on the game-event fan-out

// Server events (player_death etc.) reach CHudBaseDeathNotice through slot 8, which in TF2 x64
// engine.dll is FireEventClientSide (CGameEventManager vtable: 6 CreateEvent, 7 FireEvent,
// 8 FireEventClientSide, 9 DuplicateEvent, 10 FreeEvent). Return false = swallow entry.
FireEvent_t o_FireEvent = nullptr;

// The manager owns a fired event and frees it on every path; swallowing one without calling the
// original leaked it. FreeEvent (slot 10) is what the engine would have done.
__declspec(noinline) static bool DropEvent(void* mgr, void* pEvent)
{
    __try {
        using FreeEvent_t = void(__fastcall*)(void*, void*);
        ((FreeEvent_t)(*(void***)mgr)[10])(mgr, pEvent);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

// own function for the same C2712 reason as _impl below
__declspec(noinline) static void EventNameSafe(void* pEvent, char* out, size_t n)
{
    out[0] = '?'; out[1] = '\0';
    __try { if (const char* s = pEvent ? IGameEventVtbl::GetName(pEvent) : nullptr) strncpy_s(out, n, s, _TRUNCATE); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// body in _impl: uses __try, so the MiscHookGuard cannot live here (C2712)
static bool __fastcall h_FireEvent_impl(void* thisptr, void* pEvent, bool bDontBroadcast)
{
    if (pEvent && g_selfKillfeedOnly && !g_eject)
    {
        __try
        {
            const char* name = IGameEventVtbl::GetName(pEvent);
            if (name)
            {
                const int localIdx = GetLocalPlayerIndex();
                if (localIdx >= 1)
                {
                    auto uid2idx = [](int uid) -> int {
                        return (uid > 0) ? GetPlayerForUserID(uid) : 0;
                    };

                    // kill notices
                    if (strcmp(name, "player_death")     == 0 ||
                        strcmp(name, "fish_notice")      == 0 ||
                        strcmp(name, "fish_notice__arm") == 0 ||
                        strcmp(name, "slap_notice")      == 0)
                    {
                        int attackerIdx = uid2idx(IGameEventVtbl::GetInt(pEvent, "attacker", 0));
                        int victimIdx   = uid2idx(IGameEventVtbl::GetInt(pEvent, "userid",   0));
                        int assisterIdx = uid2idx(IGameEventVtbl::GetInt(pEvent, "assister", 0));
                        bool involved = (attackerIdx == localIdx) ||
                                        (victimIdx   == localIdx) ||
                                        (assisterIdx == localIdx && assisterIdx > 0);
                        if (!involved)
                            return DropEvent(thisptr, pEvent);
                    }
                    // building destroyed
                    else if (strcmp(name, "object_destroyed") == 0)
                    {
                        int attackerIdx = uid2idx(IGameEventVtbl::GetInt(pEvent, "attacker", 0));
                        int ownerIdx    = uid2idx(IGameEventVtbl::GetInt(pEvent, "userid",   0));
                        if (attackerIdx != localIdx && ownerIdx != localIdx)
                            return DropEvent(thisptr, pEvent);
                    }
                }
            }
        }
        __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    return o_FireEvent(thisptr, pEvent, bDontBroadcast);
}

bool __fastcall h_FireEvent(void* thisptr, void* pEvent, bool bDontBroadcast)
{
    MiscHookGuard _g;
    CrashSpan _s("ev/fire");   // skins/hats/names/killfeed/lua handlers + the engine's listeners
    LARGE_INTEGER t0{}, t1{}, t2{}; QueryPerformanceCounter(&t0);
    {
    CrashSpan _o("ev/ours");   // our handlers only: ev/fire minus this = the engine's listeners
    // Skinchanger's player_death work: exorcism ghosts + the reskin's killfeed icon. Runs
    // before the filter below and regardless of it -- neither has anything to do with
    // whether the notice is shown.
    Skins_OnGameEvent(pEvent);
    Hats_OnGameEvent(pEvent);   // spawn / resupply: the hat changer takes its loadout snapshot
    GameEvents_Dispatch(pEvent);
    Names_OnGameEvent(pEvent);   // custom names: on-kill cycle
    void KillfeedCsgo_OnEvent(void*); KillfeedCsgo_OnEvent(pEvent);   // csgo killfeed (aim/visuals/killfeed_csgo.cpp); after Skins: reskin icon
    KillfeedCustom_OnEvent(pEvent);   // custom killfeed (killfeed_custom.cpp); after Skins: reskin icon
    if (pEvent && !g_eject) g_lua.on_event(pEvent);   // lua game_event + named event callbacks
    }
    // name copied BEFORE the original: the engine's FireEvent frees the event on its way out
    char name[48]; EventNameSafe(pEvent, name, sizeof(name));
    QueryPerformanceCounter(&t1);
    const bool ret = h_FireEvent_impl(thisptr, pEvent, bDontBroadcast);
    QueryPerformanceCounter(&t2);
    // a slow event gets its name: crash.log only says ev/fire, this says which one (2.7 s seen 12-04)
    static LARGE_INTEGER f{}; if (!f.QuadPart) QueryPerformanceFrequency(&f);
    const double oursMs = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
    const double engMs  = double(t2.QuadPart - t1.QuadPart) * 1000.0 / double(f.QuadPart);
    static int s_slowNotes = 0;   // CrashLog_Note wants the caller to rate-limit
    if (oursMs + engMs >= 20.0 && s_slowNotes++ < 200)
        CrashLog_Note("slow event '%s': ours %.1f ms, engine %.1f ms", name, oursMs, engMs);
    return ret;
}
