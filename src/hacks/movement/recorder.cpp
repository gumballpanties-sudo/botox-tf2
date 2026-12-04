// Movement recorder = botox hacks/movement/movement_recorder.cpp 1:1 (see recorder.h for what
// was left out and why). Function names follow botox's so a side by side read lines up:
// capture_user_input / apply_playback / on_create_move / on_frame_stage / camera_lock / render_*.
#include "recorder.h"
#include "prediction.h"            // EntV3 / EntI, g_globalVars
#include "../aim/aim.h"            // Aim_ChatPrint
#include "../../render/render.h"   // W2S_Project
#include "../menu/menu.h"          // MenuPanelBegin: botox panel_chrome
#include "../../dependencies/imgui/imgui_internal.h"   // GetCurrentWindow: row panel text
#include <atomic>
#include <cfloat>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>

static constexpr int IN_JUMP      = 1 << 1;
static constexpr int IN_DUCK      = 1 << 2;
static constexpr int IN_FORWARD   = 1 << 3;
static constexpr int IN_BACK      = 1 << 4;
static constexpr int IN_MOVELEFT  = 1 << 9;
static constexpr int IN_MOVERIGHT = 1 << 10;
static constexpr int IN_SPEED     = 1 << 17;
static constexpr int kUserMoveMask = IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT | IN_JUMP | IN_DUCK;
static constexpr int MOVETYPE_NOCLIP_ = 8, MOVETYPE_LADDER_ = 9;   // MoveType_t

static constexpr float  k_startRadius     = 28.f;
static constexpr float  k_previewLineDist = 300.f;
static constexpr float  k_posCloseEps     = 0.1f;
static constexpr float  k_approachGiveUp  = 3.f;
static constexpr float  k_indicatorLerpK  = 6.f;
static constexpr float  k_clipMinSeconds  = 0.2f;
static constexpr size_t k_clipHistory     = 8;

// ---- engine -----------------------------------------------------------------------------
// IVEngineClient SetViewAngles 20 / GetViewAngles 19 (movement.cpp kEngine_*, file static
// there), GetLevelName 51 (psassist.inl EngineLevelName).
static void RecSetViewAngles(Vec3 ang)
{
    if (!g_engine) return;
    __try { ((void(__fastcall*)(void*, Vec3&))(*(void***)g_engine)[20])(g_engine, ang); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static Vec3 RecGetViewAngles()
{
    Vec3 ang;
    if (!g_engine) return ang;
    __try { ((void(__fastcall*)(void*, Vec3&))(*(void***)g_engine)[19])(g_engine, ang); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return ang;
}

static const char* RecLevelNameRaw()
{
    if (!g_engine) return "";
    const char* n = nullptr;
    __try { n = ((const char*(__fastcall*)(void*))(*(void***)g_engine)[51])(g_engine); }
    __except (EXCEPTION_EXECUTE_HANDLER) { n = nullptr; }
    return n ? n : "";
}

// botox get_level_name_short: "maps/jump_beef.bsp" -> "jump_beef"
static std::string RecLevelName()
{
    std::string s = RecLevelNameRaw();
    if (const size_t sl = s.find_last_of("/\\"); sl != std::string::npos) s.erase(0, sl + 1);
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".bsp") == 0) s.resize(s.size() - 4);
    return s;
}

static float NowReal() { return g_globalVars ? g_globalVars->realtime : 0.f; }

static int ServerTickrate()
{
    const float iv = g_globalVars ? g_globalVars->interval_per_tick : 0.f;
    return iv > 0.f ? (int)(1.f / iv + 0.5f) : 67;
}

// ---- weapons ----------------------------------------------------------------------------
// m_hMyWeapons[i] / m_hActiveWeapon EHANDLEs: & 0xFFFF = entry (NUM_ENT_ENTRY_BITS 13, serial
// shifted by 16), same decode psassist.inl's Atomizer check uses.
static void* WeaponFromHandle(unsigned h)
{
    const int idx = (int)(h & 0xFFFF);
    if (h == 0xFFFFFFFF || idx < 1 || idx >= 2048) return nullptr;
    return GetClientEntity(idx);
}

static unsigned MyWeaponHandle(void* pLocal, int i)
{
    return *(unsigned*)((uintptr_t)pLocal + g_offMyWeapons + i * 4);
}

static bool WeaponsOK() { return g_offMyWeapons > 0 && g_offActiveWeapon > 0 && g_offItemDefIndex > 0; }

// ---- state ------------------------------------------------------------------------------
struct RecClip
{
    std::string file, name, map;
    int tickrate = 67;
    std::vector<RecFrame> frames;
    std::string Label() const { return tickrate == ServerTickrate() ? name : name + " (" + std::to_string(tickrate) + " tick)"; }
};

// one lock for everything: the game thread (cmd, frame stage, mouse) and the render thread
// (menu, overlay, editor) both touch it. Recursive: botox's m_clips_mutex is too.
static std::recursive_mutex  s_lock;
static std::atomic<unsigned> s_requests{ 0u };

static bool                  s_recording = false;
static std::vector<RecFrame> s_recFrames;

// clipper (botox 11-17): the session in progress + finished clips, newest first. History
// survives death / round, goes on map change or recorder off
struct RecHistClip
{
    std::vector<RecFrame> frames;
    bool rolled = false;                    // hit max length: frame 0 moving
    std::string savedAs;
};
static RecClipSession          s_clipSession;
static std::deque<RecHistClip> s_clipHistory;
static int                     s_clipSelected = -1;

static RecFrame s_userInput;
static int      s_userMask = 0, s_userMaskPrev = 0;

static bool   s_playing = false, s_wishStart = false;
static size_t s_playIdx = 0;
static int    s_approachTicks = 0;
static float  s_stepReal = 0.f, s_smoothT0 = 0.f;
static Vec3   s_smoothFrom;
static unsigned long long s_pathStartMs = 0;
static std::vector<RecFrame> s_playFrames;
static std::string s_activeName;
// ticks really sent this playback: take over source + desync check
static std::vector<RecFrame> s_playCapture;
static float  s_playMaxDrift = 0.f;
static int    s_playDriftTick = -1, s_playDriftSmallTick = -1, s_playFinalFixes = 0;
// live replay (recorder.h). s_cmdLive: this cmd's frame went on raw at CmdStart, the features own its move
static bool   s_cmdLive = false;
static int    s_playLive = 0;               // live frames sent this playback (log)
// the clip has live frames. None (REC2 / REC3, or nothing was ever armed) = the old replay untouched:
// binds follow the keyboard, every cmd is re-laid over what the features did
static bool   s_playHasLive = false;
// what a feature bind answers under playback: RecBindAnswer's state + keys of the frame the NEXT lay
// sends, force = s_playHasLive. Atomics: movement.cpp asks per On() without s_lock
static std::atomic<int>      s_bindState{ -1 };
static std::atomic<bool>     s_bindForce{ false };
static std::atomic<uint64_t> s_bindKeys[4];

static std::vector<RecClip> s_clips;
static int    s_selected = -1;
static size_t s_clipsStamp = 0;
static unsigned long long s_lastRefreshMs = 0;
static std::string s_map;

static bool   s_editorOpen = false;
static int    s_editorClip = -1, s_editorStart = 0, s_editorEnd = 0;
static char   s_editorName[128] = {};
static unsigned long long s_editorOpenMs = 0;
static int    s_nearClip = -1;              // route start within k_startRadius (ENTER opens it)

static std::vector<float> s_pointProgress;
static float  s_indAlpha = 0.f;

// per cmd: CmdStart -> CmdEnd hand-off (all of it = the hull BEFORE this cmd runs)
static bool   s_cmdBegun = false;
static void*  s_cmdLocal = nullptr;
static Vec3   s_cmdPos, s_cmdVel;
static int    s_cmdFlags = -1, s_cmdMoveType = 2;
// CmdEnd -> CmdFinal hand-off: the last writer (air stuck stamp, aimbot, lua) must not change
// what playback sends, and a recording stores what really went out
static int       s_finalCmd = -1;
static bool      s_finalPlay = false, s_finalRec = false, s_finalClip = false;
static bool      s_finalLive = false;       // s_finalPlay cmd went out as a live frame
static UserCmd_t s_finalSent{};
// render snapshot of the local hull, written per cmd
static bool   s_localAlive = false;
static Vec3   s_localEye;

static std::vector<std::string> s_msgs;     // chat lines, printed from the game thread

static void Notify(const std::string& s)
{
    s_msgs.push_back(s);
    DebugLog("REC: %s", s.c_str());
}

static bool OwnsCmd() { return s_playing || s_wishStart; }

// under s_lock, after anything that moves s_playing / s_playIdx (OnCreateMove's end, ForceStop). The
// tick after the last frame is the player's again: -1
static void SyncBinds()
{
    const bool frame = s_playing && s_playIdx < s_playFrames.size();
    if (frame)
        for (int i = 0; i < 4; ++i) s_bindKeys[i] = s_playFrames[s_playIdx].keys[i];
    s_bindForce = s_playHasLive;
    s_bindState = frame ? (s_playFrames[s_playIdx].live ? 1 : 0) : s_wishStart ? 0 : -1;
}

// playback yaw != original = camera follows the route too, just turned
static bool CameraLocked() { return g_recLockVa || g_recYaw != 0; }

// ---- frames -----------------------------------------------------------------------------
static RecFrame MakeFrame(void* pLocal, const UserCmd_t* c, const Vec3& pos, const Vec3& vel)
{
    RecFrame f;
    f.pitch = c->viewangles.x; f.yaw = c->viewangles.y;
    f.forward = c->forwardmove; f.side = c->sidemove; f.up = c->upmove;
    f.buttons = c->buttons;
    f.mouseDx = c->mousedx; f.mouseDy = c->mousedy;
    f.posX = pos.x; f.posY = pos.y; f.posZ = pos.z;
    f.velX = vel.x; f.velY = vel.y; f.velZ = vel.z;
    f.hasVel = g_offVelocity > 0;
    f.flags = s_cmdFlags;
    if (!pLocal || !WeaponsOK()) return f;
    const unsigned active = *(unsigned*)((uintptr_t)pLocal + g_offActiveWeapon);
    if (void* w = WeaponFromHandle(active)) f.weaponDef = EntI(w, g_offItemDefIndex);
    else return f;
    for (int i = 0; i < 48; ++i)
        if (MyWeaponHandle(pLocal, i) == active) { f.weaponSlot = i; break; }
    return f;
}

static void Replay(const RecFrame& f, UserCmd_t* c)
{
    c->viewangles.x = f.pitch; c->viewangles.y = f.yaw;
    c->forwardmove = f.forward; c->sidemove = f.side; c->upmove = f.up;
    c->buttons = f.buttons;
    c->mousedx = f.mouseDx; c->mousedy = f.mouseDy;
}

// the cmd half of a frame (Replay's inverse); hull state + weapon stay
static void TakeCmd(RecFrame& f, const UserCmd_t* c)
{
    f.pitch = c->viewangles.x; f.yaw = c->viewangles.y;
    f.forward = c->forwardmove; f.side = c->sidemove; f.up = c->upmove;
    f.buttons = c->buttons;
    f.mouseDx = c->mousedx; f.mouseDy = c->mousedy;
}

// the live half of a recorded frame, at the pipeline's end (before the aimbot: its rewrite is no
// movement feature). raw = the player's own cmd from CmdStart
static void StampLive(RecFrame& f, const uint64_t keys[4], bool armed)
{
    f.rawPitch = s_userInput.pitch; f.rawYaw = s_userInput.yaw;
    f.rawForward = s_userInput.forward; f.rawSide = s_userInput.side; f.rawUp = s_userInput.up;
    f.rawButtons = s_userInput.buttons;
    for (int i = 0; i < 4; ++i) f.keys[i] = keys[i];
    f.live = armed || RecCmdChanged(f);
}

// a replayed tick keeps the route's own live half: a take over records on as the same route
static void CopyLive(RecFrame& f, const RecFrame& from)
{
    f.live = from.live;
    f.rawPitch = from.rawPitch; f.rawYaw = from.rawYaw;
    f.rawForward = from.rawForward; f.rawSide = from.rawSide; f.rawUp = from.rawUp;
    f.rawButtons = from.rawButtons;
    for (int i = 0; i < 4; ++i) f.keys[i] = from.keys[i];
}

static float FrameSpeed(const RecFrame& f) { return std::sqrt(f.velX * f.velX + f.velY * f.velY + f.velZ * f.velZ); }

static bool Playable(const RecClip& c) { return !c.frames.empty() && c.tickrate == ServerTickrate(); }

// ---- files ------------------------------------------------------------------------------
static std::string SanitizeName(std::string name)
{
    for (char& ch : name)
        if (ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*')
            ch = '_';
    while (!name.empty() && isspace((unsigned char)name.front())) name.erase(name.begin());
    while (!name.empty() && isspace((unsigned char)name.back())) name.pop_back();
    return name;
}

static std::filesystem::path Root() { return std::filesystem::path(kRecorderDir); }

static void EnsureRoot()
{
    std::error_code ec;
    if (!std::filesystem::exists(Root(), ec)) std::filesystem::create_directories(Root(), ec);
}

static std::filesystem::path UniqueClipPath(std::string& name)
{
    name = SanitizeName(name);
    if (name.empty()) name = "Clip";
    std::error_code ec;
    auto path = Root() / (name + ".rec");
    if (!std::filesystem::exists(path, ec)) return path;
    const std::string base = name;
    for (int i = 1; i < 1000; ++i)
    {
        name = base + " " + std::to_string(i);
        path = Root() / (name + ".rec");
        if (!std::filesystem::exists(path, ec)) return path;
    }
    return path;
}

static bool ReadClip(const std::filesystem::path& path, RecClip& out)
{
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::vector<uint8_t> bytes;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz > 0) { bytes.resize((size_t)sz); bytes.resize(fread(bytes.data(), 1, (size_t)sz, f)); }
    fclose(f);
    RecClipData d;
    if (!RecDeserialize(bytes, d)) return false;
    out.file = path.filename().string();
    out.name = path.stem().string();
    out.map = std::move(d.map);
    out.tickrate = d.tickrate;
    out.frames = std::move(d.frames);
    return true;
}

static bool WriteClip(const std::filesystem::path& path, const RecClip& c)
{
    RecClipData d;
    d.map = c.map; d.tickrate = c.tickrate; d.frames = c.frames;
    std::vector<uint8_t> bytes;
    if (!RecSerialize(d, bytes)) return false;
    // botox 11-17: tmp + rename, a crash or full disk mid write never leaves a half clip
    auto tmp = path;
    tmp += ".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    ok = (fclose(f) == 0) && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);
    if (!ok || ec) { std::filesystem::remove(tmp, ec); return false; }
    return true;
}

// Disk work runs outside s_lock: Recorder_CmdEnd (game thread) takes the same lock, so reading
// every clip under it stalled CreateMove for longer the more clips got saved. Only the swap locks.
static void RefreshClips(bool onlyIfChanged)
{
    std::string map;
    size_t oldStamp;
    {
        std::lock_guard<std::recursive_mutex> l(s_lock);
        EnsureRoot();
        map = s_map;
        oldStamp = s_clipsStamp;
    }

    // listing stamp: re-parsing every clip each 5 s is the stall botox measured
    std::vector<std::filesystem::path> files;
    std::wstring stamp(map.begin(), map.end());
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(Root(), ec))
    {
        std::error_code fe;
        if (!e.is_regular_file(fe) || e.path().extension() != ".rec") continue;
        stamp += L'|' + e.path().filename().native() + L':' + std::to_wstring(e.file_size(fe)) + L':' +
                 std::to_wstring(e.last_write_time(fe).time_since_epoch().count());
        files.push_back(e.path());
    }
    const size_t hash = std::hash<std::wstring>{}(stamp);
    if (onlyIfChanged && hash == oldStamp) return;

    std::vector<RecClip> clips;
    for (const auto& p : files)
    {
        RecClip c;
        if (!ReadClip(p, c)) continue;
        if (!map.empty() && !c.map.empty() && c.map != map) continue;
        clips.push_back(std::move(c));
    }

    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (map != s_map) return;   // map changed mid-read: stamp left stale, the next call redoes it
    s_clipsStamp = hash;
    s_clips.swap(clips);
    if (s_selected >= (int)s_clips.size()) s_selected = -1;
    if (s_editorClip >= (int)s_clips.size()) s_editorOpen = false;
}

static bool SaveFrames(const std::vector<RecFrame>& frames, const char* kind, std::string* savedAs = nullptr)
{
    if (s_map.empty()) return false;
    if (frames.size() < 2) { Notify("nothing to save"); return false; }
    EnsureRoot();

    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    char date[32] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d_%H-%M-%S", &tm);

    RecClip c;
    c.map = s_map;
    c.tickrate = ServerTickrate();
    c.name = s_map + " " + kind + " " + date;
    c.frames = frames;
    const auto path = UniqueClipPath(c.name);
    c.name = path.stem().string();
    c.file = path.filename().string();

    if (!WriteClip(path, c)) { Notify("couldn't write \"" + c.file + "\""); DebugLog("REC: save FAILED %s", c.file.c_str()); return false; }
    Notify("saved \"" + c.name + "\" " + std::to_string(c.frames.size()) + " ticks");
    DebugLog("REC: saved %s ticks=%d tick=%d", c.file.c_str(), (int)c.frames.size(), c.tickrate);
    if (savedAs) *savedAs = c.name;
    s_clips.push_back(std::move(c));
    s_selected = (int)s_clips.size() - 1;
    return true;
}

// ---- clipper (botox 11-17 clip_tick / finish_clip / save_clip) ---------------------------
static size_t ClipMinTicks() { return std::max<size_t>(2, (size_t)(k_clipMinSeconds * (float)ServerTickrate())); }

static void PushHistory(std::vector<RecFinished>& done)
{
    for (RecFinished& d : done)
    {
        DebugLog("REC: clip ticks=%d rolled=%d", (int)d.frames.size(), d.rolled ? 1 : 0);
        RecHistClip h;
        h.frames = std::move(d.frames);
        h.rolled = d.rolled;
        s_clipHistory.push_front(std::move(h));
        if (s_clipHistory.size() > k_clipHistory) s_clipHistory.pop_back();
        if (s_clipSelected >= 0 && ++s_clipSelected >= (int)s_clipHistory.size()) s_clipSelected = -1;
    }
    done.clear();
}

static bool FinishClip()
{
    std::vector<RecFinished> done;
    const bool kept = s_clipSession.Finish(ClipMinTicks(), done);
    PushHistory(done);
    return kept;
}

static void ClipTick(const RecFrame& f, bool canStart, bool still)
{
    const float tick = (float)ServerTickrate();
    const size_t cap = (size_t)(std::clamp(g_recClipMax, 5.f, 300.f) * tick);
    const int stopTicks = std::max(1, (int)std::lround(std::clamp(g_recClipStopDelay, 0.f, 2.f) * tick));
    std::vector<RecFinished> done;
    if (const float jump = s_clipSession.Tick(f, canStart, still, cap, stopTicks, tick, ClipMinTicks(), done); jump > 0.f)
        DebugLog("REC: clip teleport %.1fu, session closed", jump);
    PushHistory(done);
}

static void SaveBuffered(size_t index)
{
    if (index >= s_clipHistory.size()) return;
    RecHistClip& c = s_clipHistory[index];
    if (!c.savedAs.empty()) { Notify("already saved as \"" + c.savedAs + "\""); return; }
    if (c.rolled) Notify("clip hit max length, starts moving: replay may drift");
    std::string name;
    if (SaveFrames(c.frames, "Clip", &name)) c.savedAs = name;
}

// key / button: still moving = cut the session here, then save the newest
static void SaveClip()
{
    // a tap in progress must not quietly save the clip before it
    if (s_clipSession.active && !FinishClip()) { Notify("clip too short"); return; }
    if (s_clipHistory.empty()) { Notify("clip buffer empty"); return; }
    SaveBuffered(0);
}

static void ClearClipHistory()
{
    s_clipHistory.clear();
    s_clipSelected = -1;
}

// clipper: under 1 u/s before this cmd on ground (noclip too when only ending: the approach can't steer there)
static bool AtRest(bool groundOnly)
{
    const bool ground = s_cmdFlags >= 0 && (s_cmdFlags & kRecFlOnGround);
    const bool hang = s_cmdMoveType == MOVETYPE_NOCLIP_ || s_cmdMoveType == MOVETYPE_LADDER_;
    return (ground || (!groundOnly && hang)) && s_cmdVel.Length() < 1.f;
}

static bool MoveInput(const UserCmd_t* c)
{
    return std::fabs(c->forwardmove) > 0.5f || std::fabs(c->sidemove) > 0.5f || std::fabs(c->upmove) > 0.5f || (c->buttons & IN_JUMP);
}

static void DeleteClip(size_t index)
{
    if (index >= s_clips.size()) return;
    std::error_code ec;
    std::filesystem::remove(Root() / s_clips[index].file, ec);
    s_clips.erase(s_clips.begin() + index);
    if (s_selected >= (int)s_clips.size()) s_selected = -1;
    if (s_editorClip == (int)index) s_editorOpen = false;
    else if (s_editorClip > (int)index) --s_editorClip;
}

static void RenameClip(size_t index, const std::string& newName)
{
    if (index >= s_clips.size()) return;
    RecClip& c = s_clips[index];
    std::string name = SanitizeName(newName);
    if (name.empty()) name = c.name.empty() ? "Clip" : c.name;

    std::error_code ec;
    const auto oldPath = Root() / c.file;
    auto newPath = Root() / (name + ".rec");
    if (newPath != oldPath && std::filesystem::exists(newPath, ec)) newPath = UniqueClipPath(name);
    // botox 11-17: rename failed = keep the old name, the edit write goes there (deleting it lost
    // the clip if that write failed too)
    if (newPath != oldPath)
    {
        std::filesystem::rename(oldPath, newPath, ec);
        std::error_code exists;
        if (ec && std::filesystem::exists(oldPath, exists)) { Notify("couldn't rename \"" + c.file + "\""); return; }
    }
    c.name = name;
    c.file = name + ".rec";
}

static void OpenClipEditor(size_t index)
{
    if (index >= s_clips.size() || s_clips[index].frames.empty()) return;
    s_editorOpen = true;
    s_editorOpenMs = GetTickCount64();
    s_editorClip = (int)index;
    s_editorStart = 0;
    s_editorEnd = (int)s_clips[index].frames.size() - 1;
    memset(s_editorName, 0, sizeof(s_editorName));
    strncpy_s(s_editorName, s_clips[index].name.c_str(), sizeof(s_editorName) - 1);
}

static void ApplyClipEditor()
{
    if (s_editorClip < 0 || s_editorClip >= (int)s_clips.size()) return;
    RecClip& c = s_clips[s_editorClip];
    if (c.frames.empty()) return;
    const std::string oldFile = c.file;

    const int maxFrame = (int)c.frames.size() - 1;
    s_editorStart = std::clamp(s_editorStart, 0, maxFrame);
    s_editorEnd   = std::clamp(s_editorEnd, 0, maxFrame);
    if (s_editorStart > s_editorEnd) std::swap(s_editorStart, s_editorEnd);
    if (s_editorStart > 0 || s_editorEnd < maxFrame)
    {
        std::vector<RecFrame> trimmed(c.frames.begin() + s_editorStart, c.frames.begin() + s_editorEnd + 1);
        c.frames = std::move(trimmed);
        s_editorStart = 0;
        s_editorEnd = (int)c.frames.size() - 1;
    }
    RenameClip((size_t)s_editorClip, s_editorName);
    s_editorOpen = false;
    if (!WriteClip(Root() / s_clips[s_editorClip].file, s_clips[s_editorClip]))
    {
        Notify("couldn't write \"" + s_clips[s_editorClip].file + "\"");
        return;
    }
    Notify("edited \"" + oldFile + "\" to \"" + s_clips[s_editorClip].file + "\"");
}

// ---- playback ---------------------------------------------------------------------------
// botox yaw_offset / camera_at
static RecFakeBlend s_fakeBlend;
static float YawOffset(size_t idx)
{
    const float rate = (float)ServerTickrate();
    const float off = RecYawOffset(g_recYaw, s_playFrames.size(), idx, g_recSmoothEnd * rate, g_recSpinSpeed / rate);
    // fake view bind off = recorded view; mode 0 = on even alt-tabbed (MovementKeyOK says off there)
    const bool want = g_recKeyFakeViewMode == 0 || MovementKeyOK(g_recKeyFakeView, g_recKeyFakeViewMode);
    return s_fakeBlend.Apply(off, want, NowReal(), g_recFakeBlend, s_smoothT0);
}

// smooth start: blend from the view at play press to the route camera
static Vec3 CameraAt(size_t idx, float now)
{
    const RecFrame& f = s_playFrames[std::min(idx, s_playFrames.size() - 1)];
    const float dur = g_recSmoothStart;
    const float w = dur > 0.01f ? RecSmoothstep((now - s_smoothT0) / dur) : 1.f;
    if (w >= 1.f) return Vec3(f.pitch, std::remainder(f.yaw + YawOffset(idx), 360.f), 0.f);
    const float pitch = s_smoothFrom.x + (f.pitch - s_smoothFrom.x) * w;
    const float yaw = s_smoothFrom.y + std::remainder(f.yaw - s_smoothFrom.y, 360.f) * w + YawOffset(idx) * w;
    return Vec3(pitch, std::remainder(yaw, 360.f), 0.f);
}

// true = already holding it (or nothing recorded / owned); false = cmd now asks for the switch.
// botox matches the def first, then the weapon-data slot; TF2's stand-in for the slot is the
// m_hMyWeapons index the clip was recorded with.
static bool SelectWeapon(void* pLocal, UserCmd_t* c, const RecFrame& f)
{
    if (f.weaponSlot < 0 || !pLocal || !WeaponsOK()) return true;
    const unsigned activeH = *(unsigned*)((uintptr_t)pLocal + g_offActiveWeapon);
    void* active = WeaponFromHandle(activeH);
    if (active && EntI(active, g_offItemDefIndex) == f.weaponDef) return true;

    int sameDef = 0, sameSlot = 0;
    for (int i = 0; i < 48; ++i)
    {
        const unsigned h = MyWeaponHandle(pLocal, i);
        void* w = WeaponFromHandle(h);
        if (!w) continue;
        if (EntI(w, g_offItemDefIndex) == f.weaponDef) { sameDef = (int)(h & 0xFFFF); break; }
        if (!sameSlot && i == f.weaponSlot) sameSlot = (int)(h & 0xFFFF);
    }
    const int target = sameDef ? sameDef : sameSlot;
    if (!target || (active && (int)(activeH & 0xFFFF) == target)) return true;
    c->weaponselect = target;
    return false;
}

static void CaptureUserInput(UserCmd_t* c)
{
    s_userInput = MakeFrame(nullptr, c, s_cmdPos, s_cmdVel);
    s_userMaskPrev = s_userMask;
    s_userMask = c->buttons & kUserMoveMask;
}

// the sent view: the route camera (locked) or the player's own. Movement fix keeps the cmd's world
// wish dir under it; same view = untouched, bit exact replay
static void PlaybackView(UserCmd_t* c, Vec3 view)
{
    if (CameraLocked()) view = CameraAt(s_playIdx, NowReal());
    view.z = c->viewangles.z;
    if (view.x == c->viewangles.x && view.y == c->viewangles.y) return;
    CorrectMovement(c, c->viewangles, view);
    c->viewangles = view;
}

// cmd-only: CmdStart/CmdPrePred lay it early too, so features + prediction see the replay.
// raw (live frame, CmdStart only): the recorded input from before the features, under its own view.
// They run on it again; the sent view goes on at the end (OnCreateMove)
static void ApplyPlayback(UserCmd_t* c, bool raw = false)
{
    if (!c || !s_playing || s_playIdx >= s_playFrames.size() || !g_recEnable) return;
    const Vec3 backupView = c->viewangles;
    const RecFrame& f = s_playFrames[s_playIdx];
    Replay(f, c);
    if (raw)
    {
        c->viewangles.x = f.rawPitch; c->viewangles.y = f.rawYaw;
        c->forwardmove = f.rawForward; c->sidemove = f.rawSide; c->upmove = f.rawUp;
        c->buttons = (c->buttons & ~kRecMoveMask) | (f.rawButtons & kRecMoveMask);
    }

    if (g_recForceWeapon)
    {
        c->weaponselect = 0;
        c->weaponsubtype = 0;
        SelectWeapon(s_cmdLocal, c, f);
    }
    if (!raw) PlaybackView(c, backupView);
}

static void ForceStop(bool keepPlayed = false)
{
    const bool wasPlaying = s_playing;
    const size_t played = s_playIdx;
    if (wasPlaying)
        DebugLog("REC: end idx=%d/%d drift max=%.3f first>0.1u=%d first>1u=%d final=%d take=%d live=%d", (int)played,
                 (int)s_playFrames.size(), s_playMaxDrift, s_playDriftSmallTick, s_playDriftTick, s_playFinalFixes, keepPlayed ? 1 : 0,
                 s_playLive);
    s_playing = false;
    s_wishStart = false;
    s_playIdx = 0;
    s_approachTicks = 0;
    s_finalPlay = false;
    s_cmdLive = false;

    // take over: ticks really sent seed the clipper session; go on recording only if opted in
    if (keepPlayed && wasPlaying && !s_playCapture.empty())
    {
        if (g_recTakeOverRec)
        {
            s_recFrames = s_playCapture;
            s_recording = true;
        }
        if (g_recClipper)
        {
            s_clipSession.Drop();
            s_clipSession.frames.assign(s_playCapture.begin(), s_playCapture.end());
            s_clipSession.active = true;
        }
        if (g_recTakeOverRec) Notify("took over at tick " + std::to_string(s_playCapture.size()) + ", recording");
    }
    s_playCapture.clear();
    SyncBinds();   // render thread stop (map change) too: the next cmd's first On() asks the keyboard
}

// finished clips survive death / round reset, only the session in progress goes
static void ResetAll()
{
    ForceStop();
    s_recording = false;
    s_finalRec = s_finalClip = false;
    s_clipSession.Drop();
}

static bool PlayClip(size_t index)
{
    if (index >= s_clips.size()) return false;
    const RecClip& c = s_clips[index];
    if (c.frames.empty()) return false;
    if (!Playable(c))
    {
        Notify("\"" + c.name + "\" is " + std::to_string(c.tickrate) + " tick, server is " + std::to_string(ServerTickrate()));
        return false;
    }
    const RecFrame& f0 = c.frames[0];
    const float dist = s_cmdPos.DistTo(Vec3(f0.posX, f0.posY, f0.posZ));
    if (dist >= k_startRadius) return false;

    s_playFrames = c.frames;
    s_activeName = c.name;
    s_selected = (int)index;
    s_wishStart = true;
    s_approachTicks = 0;
    s_smoothT0 = NowReal();
    s_smoothFrom = RecGetViewAngles();
    s_playMaxDrift = 0.f;
    s_playDriftTick = s_playDriftSmallTick = -1;
    s_playFinalFixes = 0;
    s_playLive = 0;
    s_playCapture.clear();
    s_playCapture.reserve(c.frames.size());

    // the approach stands still on frame 0: a moving start can't line up
    if (f0.hasVel && FrameSpeed(f0) >= 1.f)
        Notify("\"" + c.name + "\" starts moving: replay may drift");
    // live = frames the features fly again (0 on a REC2 / REC3 clip: raw replay, pins in it miss)
    const int live = (int)std::count_if(c.frames.begin(), c.frames.end(), [](const RecFrame& f) { return f.live; });
    s_playHasLive = live > 0;
    DebugLog("REC: play %s ticks=%d live=%d dist=%.2f v0=%.1f fl0=%d yaw=%d in=%.2f out=%.2f", c.file.c_str(), (int)c.frames.size(),
             live, dist, FrameSpeed(f0), f0.flags, g_recYaw, g_recSmoothStart, g_recSmoothEnd);
    return true;
}

// ---- game thread entry points -----------------------------------------------------------
int Recorder_PlayState() { return s_bindState.load(); }

int Recorder_BindPlay(int key, int mode)
{
    const int state = s_bindState.load();
    if (state < 0 || !s_bindForce.load()) return -1;
    const uint64_t keys[4] = { s_bindKeys[0].load(), s_bindKeys[1].load(), s_bindKeys[2].load(), s_bindKeys[3].load() };
    return RecBindAnswer(state, keys, key, mode);
}

void Recorder_CmdStart(void* pLocal, UserCmd_t* pCmd)
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    s_cmdBegun = false;
    s_cmdLive = false;
    s_localAlive = pLocal != nullptr;
    if (!pCmd) return;
    if (!g_recEnable || !pLocal)
    {
        s_requests.exchange(0u);   // botox: requests on a dead/disabled cmd are dropped
        if (s_playing || s_wishStart || s_recording || s_clipSession.active) ResetAll();
        if (!g_recEnable && !s_clipHistory.empty()) ClearClipHistory();
        return;
    }
    s_cmdLocal = pLocal;
    s_cmdPos = g_offOrigin > 0 ? EntV3(pLocal, g_offOrigin) : Vec3();
    s_cmdVel = g_offVelocity > 0 ? EntV3(pLocal, g_offVelocity) : Vec3();
    s_cmdFlags = g_offFlags > 0 ? EntI(pLocal, g_offFlags) : -1;
    s_cmdMoveType = g_offWaterLevel > 0 ? EntB(pLocal, g_offWaterLevel - 4) : 2;   // m_MoveType (movement.cpp EntMoveType)
    s_localEye = s_cmdPos + (g_offViewOffset > 0 ? EntV3(pLocal, g_offViewOffset) : Vec3(0.f, 0.f, 68.f));
    s_cmdBegun = true;

    CaptureUserInput(pCmd);
    s_cmdLive = s_playing && s_playIdx < s_playFrames.size() && s_playFrames[s_playIdx].live;
    ApplyPlayback(pCmd, s_cmdLive);
}

void Recorder_CmdPrePred(UserCmd_t* pCmd)
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (s_cmdBegun && !s_cmdLive) ApplyPlayback(pCmd);   // live: what the pre features made of the raw input stays
}

// botox on_create_move, minus the alive/enabled checks CmdStart already made
static void OnCreateMove(UserCmd_t* c, const uint64_t featKeys[4], bool featArmed)
{
    const unsigned requests = s_requests.exchange(0u);

    struct Edge
    {
        int* key;
        bool was = false;
        bool Pressed()
        {
            const bool now = *key > 0 && *key < 256 && MovementKeyOK(*key, 1);
            const bool edge = now && !was;
            was = now;
            return edge;
        }
    };
    static Edge kStartRec{ &g_recKeyStartRec }, kStopRec{ &g_recKeyStopRec }, kSave{ &g_recKeySave },
                kStartPlay{ &g_recKeyStartPlay }, kStopPlay{ &g_recKeyStopPlay }, kClear{ &g_recKeyClear },
                kClip{ &g_recKeyClip };

    const bool menu = g_showMenu;
    const bool startRec  = (kStartRec.Pressed() && !menu)  || (requests & REC_START_REC);
    const bool stopRec   = (kStopRec.Pressed() && !menu)   || (requests & REC_STOP_REC);
    const bool save      = (kSave.Pressed() && !menu)      || (requests & REC_SAVE);
    const bool startPlay = (kStartPlay.Pressed() && !menu) || (requests & REC_START_PLAY);
    const bool stopPlay  = (kStopPlay.Pressed() && !menu)  || (requests & REC_STOP_PLAY);
    const bool clear     = (kClear.Pressed() && !menu)     || (requests & REC_CLEAR);
    const bool clip      = (kClip.Pressed() && !menu)      || (requests & REC_CLIP);

    // this cmd is the recorder's (approach steer / a frame went on): its stored frame is no feature's
    const bool flown = s_wishStart || (s_playing && s_playIdx < s_playFrames.size());
    int stopIdx = -1;   // stop key on a frame: the cmd going out still is that frame
    s_finalLive = false;

    // fresh press only: still holding w from before play must not kill it
    const bool userMoved = g_recStopOnMove && (s_userMask & ~s_userMaskPrev) != 0;
    if ((stopPlay || userMoved) && OwnsCmd())
    {
        // stop key, or your move on a live frame (its features already own this cmd, their stamps
        // would put it back): the cmd going out still is that frame
        const bool keep = !userMoved || s_cmdLive;
        if (keep && s_playing && s_playIdx < s_playFrames.size()) stopIdx = (int)s_playIdx;
        DebugLog("REC: stop play idx=%d/%d moved=%d", (int)s_playIdx, (int)s_playFrames.size(), userMoved ? 1 : 0);
        ForceStop(true);
        if (!keep) Replay(s_userInput, c);
    }

    if (startRec && !OwnsCmd() && !s_recording)
    {
        s_recFrames.clear();
        s_recording = true;
        Notify("recording");
    }
    if (stopRec && s_recording)
    {
        s_recording = false;
        Notify("stopped recording, " + std::to_string(s_recFrames.size()) + " ticks");
    }
    if (clear && !s_recording && !OwnsCmd())
    {
        s_recFrames.clear();
        Notify("cleared route");
    }
    if (save)
    {
        s_recording = false;
        SaveFrames(s_recFrames, "Route");
    }
    if (clip && g_recClipper) SaveClip();

    if (startPlay && !s_recording && !OwnsCmd())
    {
        size_t target = (size_t)-1;
        const auto startDist = [](const RecClip& rc) { const RecFrame& f = rc.frames[0]; return s_cmdPos.DistTo(Vec3(f.posX, f.posY, f.posZ)); };
        if (s_selected >= 0 && s_selected < (int)s_clips.size() && Playable(s_clips[s_selected])
            && startDist(s_clips[s_selected]) < k_startRadius)
            target = (size_t)s_selected;
        else
        {
            float best = k_startRadius;
            for (size_t i = 0; i < s_clips.size(); ++i)
            {
                if (s_clips[i].frames.empty()) continue;
                const float d = startDist(s_clips[i]);
                if (d < best && (Playable(s_clips[i]) || target == (size_t)-1)) { target = i; best = d; }
            }
        }
        if (target != (size_t)-1) PlayClip(target);
        else Notify("no route start nearby");
    }

    if (s_wishStart && !s_playFrames.empty())
    {
        const RecFrame& first = s_playFrames.front();
        const Vec3 firstPos(first.posX, first.posY, first.posZ);
        const Vec3 delta = firstPos - s_cmdPos;
        const float dist = delta.Length(), dist2d = delta.Length2D();
        const bool grounded = s_cmdFlags >= 0 && (s_cmdFlags & kRecFlOnGround);
        const bool ducked = s_cmdFlags >= 0 && (s_cmdFlags & kRecFlDucking);

        // frame 0 ducked / standing (FL_DUCKING = duck finished): match it before go. REC2 clips
        // have no flags: hold the recorded key, don't wait on it
        bool duck = (first.buttons & IN_DUCK) != 0, duckOk = true;
        if (first.flags >= 0)
        {
            duck = (first.flags & kRecFlDucking) != 0;
            duckOk = ducked == duck;
        }

        if (CameraLocked())
        {
            const Vec3 sv = CameraAt(0, NowReal());
            c->viewangles.x = sv.x; c->viewangles.y = sv.y;
            c->mousedx = 0; c->mousedy = 0;
            RecSetViewAngles(sv);
        }

        const float giveUpTicks = k_approachGiveUp * (float)ServerTickrate();
        const bool timedOut = (float)(++s_approachTicks) > giveUpTicks;
        // standing on it: a start mid stride (old P steer crossed the spot at up to ~90 u/s)
        // replays from the wrong speed. Frame 0 is a pre-cmd state, so is this
        const bool exact = dist2d <= k_posCloseEps && std::fabs(delta.z) <= 1.f && grounded && s_cmdVel.Length() < 1.f && duckOk;
        const bool atStart = exact || (timedOut && dist < 1.f);

        // weapon sets max speed: start only once the recorded one is out
        bool weaponOk = true;
        if (g_recForceWeapon)
        {
            c->weaponselect = 0;
            c->weaponsubtype = 0;
            weaponOk = SelectWeapon(s_cmdLocal, c, first);
        }

        if (atStart && weaponOk)
        {
            s_wishStart = false;
            s_playing = true;
            s_playIdx = 0;
            s_pathStartMs = GetTickCount64();
            DebugLog("REC: start %s dist=%.3f dz=%.2f v=%.2f duck=%d/%d ground=%d approach=%d wpn=%d", exact ? "exact" : "INEXACT", dist,
                     delta.z, s_cmdVel.Length(), ducked ? 1 : 0, duck ? 1 : 0, grounded ? 1 : 0, s_approachTicks, first.weaponDef);
        }
        else if (timedOut && !atStart)
        {
            DebugLog("REC: approach gave up dist=%.2f dz=%.2f v=%.2f duck_ok=%d ground=%d", dist, delta.z, s_cmdVel.Length(),
                     duckOk ? 1 : 0, grounded ? 1 : 0);
            Notify("couldn't reach route start");
            ForceStop();
        }
        else
        {
            // air: no steer, land first
            float wx = 0.f, wy = 0.f;
            if (grounded)
            {
                const float dt = g_globalVars ? g_globalVars->interval_per_tick : 0.015f;
                const float fric = MV_CvarFloat("sv_friction", 4.f) * MV_SurfaceFriction(s_cmdLocal);
                RecApproachWish(delta.x, delta.y, s_cmdVel.x, s_cmdVel.y, dt, fric, MV_CvarFloat("sv_stopspeed", 100.f),
                                ducked ? 0.33333333f : 1.f, wx, wy);
            }
            RecWishToMove(wx, wy, c->viewangles.y, c->forwardmove, c->sidemove);
            c->upmove = 0.f;
            c->buttons &= ~(IN_JUMP | IN_DUCK | IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT | IN_SPEED);
            if (duck) c->buttons |= IN_DUCK;
        }
    }

    if (s_playing)
    {
        if (s_playIdx >= s_playFrames.size())
        {
            DebugLog("REC: done ticks=%d", (int)s_playFrames.size());
            ForceStop();
        }
        else
        {
            // frame idx goes out this tick: its recorded pre-cmd hull vs ours = desync
            const RecFrame& rf = s_playFrames[s_playIdx];
            const float drift = s_cmdPos.DistTo(Vec3(rf.posX, rf.posY, rf.posZ));
            s_playMaxDrift = std::max(s_playMaxDrift, drift);
            if (drift > 0.1f && s_playDriftSmallTick < 0) s_playDriftSmallTick = (int)s_playIdx;
            if (drift > 1.f && s_playDriftTick < 0)
            {
                s_playDriftTick = (int)s_playIdx;
                DebugLog("REC: desync tick=%d/%d drift=%.3f v=%.1f rec_v=%.1f fl=%d rec_fl=%d", s_playDriftTick, (int)s_playFrames.size(), drift,
                         s_cmdVel.Length(), FrameSpeed(rf), s_cmdFlags, rf.flags);
                Notify("replay desynced at tick " + std::to_string(s_playIdx));
            }
            // live: the features flew the raw input off the real hull, their cmd goes out. Only the sent
            // view goes on (same view = their float bits stay)
            s_finalLive = s_cmdLive;
            if (s_cmdLive) { PlaybackView(c, Vec3(s_userInput.pitch, s_userInput.yaw, 0.f)); ++s_playLive; }
            else ApplyPlayback(c);
            ++s_playIdx;
            s_stepReal = NowReal();
        }
    }

    c->viewangles.x = std::clamp(c->viewangles.x, -89.f, 89.f);
    c->viewangles.y = std::remainder(c->viewangles.y, 360.f);

    // live half: a replayed tick (stop key tick too) keeps the route's, your own tick gets this cmd's.
    // Approach / your input laid over a taken over tick = raw frame, the default
    RecFrame f = MakeFrame(s_cmdLocal, c, s_cmdPos, s_cmdVel);
    if (s_playing && s_playIdx > 0)
    {
        CopyLive(f, s_playFrames[s_playIdx - 1]);
        s_playCapture.push_back(f);
    }
    else if (stopIdx >= 0) CopyLive(f, s_playFrames[stopIdx]);
    else if (!flown && !OwnsCmd()) StampLive(f, featKeys, featArmed);   // play pressed this cmd: the approach steered it

    // approach / playback ticks are not yours; take over hands the played ticks to the session
    s_finalClip = false;
    if (!g_recClipper || OwnsCmd())
        s_clipSession.Drop();
    else
    {
        const bool input = MoveInput(c);
        ClipTick(f, input && AtRest(true), !input && AtRest(false));
        s_finalClip = s_clipSession.active;   // this cmd is its back(); a finish cut it (still tail)
    }

    s_finalRec = false;
    if (s_recording)
    {
        s_recFrames.push_back(f);
        s_finalRec = true;
        if ((int)s_recFrames.size() >= kRecMaxTick) { s_recording = false; Notify("record cap hit"); }
    }

    s_finalCmd = c->command_number;
    s_finalPlay = OwnsCmd();
    s_finalSent = *c;
}

static bool OnCreateMoveSeh(UserCmd_t* c, const uint64_t featKeys[4], bool featArmed)
{
    __try { OnCreateMove(c, featKeys, featArmed); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void Recorder_CmdEnd(UserCmd_t* pCmd, const uint64_t featKeys[4], bool featArmed)
{
    std::vector<std::string> msgs;
    {
        std::lock_guard<std::recursive_mutex> l(s_lock);
        if (s_cmdBegun && pCmd)
        {
            s_cmdBegun = false;
            if (!OnCreateMoveSeh(pCmd, featKeys, featArmed)) { DebugLog("REC: SEH in OnCreateMove"); ResetAll(); }
        }
        SyncBinds();   // the frame the next cmd sends: its binds answer from the cmd's first On()
        msgs.swap(s_msgs);
    }
    // detections.cpp chat look; ChatPrintf formats, so no '%' may reach it
    for (std::string& m : msgs)
    {
        m.erase(std::remove(m.begin(), m.end(), '%'), m.end());
        char line[320];
        snprintf(line, sizeof(line), "\x07%02X%02X%02X" "recorder\x07" "BEBEBE | %s",
                 (int)(g_accentColor[0] * 255), (int)(g_accentColor[1] * 255), (int)(g_accentColor[2] * 255), m.c_str());
        Aim_ChatPrint(line);
    }
}

// Movement_AirStuckLastWriter, both CreateMove paths, after the aimbot (aim path), twice a cmd around
// air stuck's final stamp. Replayed cmd: anything rewriting it = the run desyncs, so the replay goes
// back on, before the stamp (play) and after it. Not after it on a live frame: there the stamp is the
// frame's own air stuck pin. Recorded cmd, after the stamp (!play): the frame takes what really went out.
void Recorder_CmdFinal(UserCmd_t* c, bool play)
{
    if (!c) return;
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (s_finalCmd != c->command_number) return;
    if (!play) s_finalCmd = -1;

    if (s_finalPlay)
    {
        if (!play && s_finalLive) return;
        const UserCmd_t& s = s_finalSent;
        const bool same = c->viewangles.x == s.viewangles.x && c->viewangles.y == s.viewangles.y && c->viewangles.z == s.viewangles.z
                       && c->forwardmove == s.forwardmove && c->sidemove == s.sidemove && c->upmove == s.upmove
                       && c->buttons == s.buttons && c->weaponselect == s.weaponselect;
        if (same) return;
        if (s_playing && s_playFinalFixes++ == 0)
            DebugLog("REC: a later writer changed the replay cmd at tick %d (fwd %.1f->%.1f btn %X->%X), put back",
                     (int)s_playIdx - 1, c->forwardmove, s.forwardmove, c->buttons, s.buttons);
        c->viewangles = s.viewangles;
        c->forwardmove = s.forwardmove; c->sidemove = s.sidemove; c->upmove = s.upmove;
        c->buttons = s.buttons;
        c->weaponselect = s.weaponselect; c->weaponsubtype = s.weaponsubtype;
        c->mousedx = s.mousedx; c->mousedy = s.mousedy;
        return;
    }
    if (play) return;
    // jump / duck pressed after the pipeline (aim half: auto rocket jump, fan jump, pogo): no movement
    // feature flies that again on the raw input, so the frame replays as sent
    const bool late = ((c->buttons ^ s_finalSent.buttons) & kRecMoveMask) != 0;
    const auto take = [&](RecFrame& f) { TakeCmd(f, c); if (late) f.live = false; };
    if (s_finalRec && !s_recFrames.empty()) take(s_recFrames.back());
    if (s_finalClip && s_clipSession.active && !s_clipSession.frames.empty()) take(s_clipSession.frames.back());
    s_finalRec = s_finalClip = false;
}

// botox on_frame_stage(FRAME_START)
void Recorder_FrameStart()
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (!CameraLocked() || s_playFrames.empty()) return;
    const float now = NowReal();

    // approach: per frame so smooth start eases at fps, not tick rate
    if (s_wishStart) { RecSetViewAngles(CameraAt(0, now)); return; }
    if (!s_playing || s_playIdx == 0 || s_playIdx >= s_playFrames.size()) return;

    // sent frame idx-1 last tick, idx goes out next: lerp by real time so the camera is smooth at any fps
    const Vec3 from = CameraAt(s_playIdx - 1, now);
    const Vec3 to = CameraAt(s_playIdx, now);
    const float iv = g_globalVars ? g_globalVars->interval_per_tick : 0.f;
    const float t = std::clamp(iv > 1e-6f ? (now - s_stepReal) / iv : 1.f, 0.f, 1.f);
    RecSetViewAngles(Vec3(from.x + (to.x - from.x) * t, RecWrap180(from.y + RecWrap180(to.y - from.y) * t), 0.f));
}

// botox camera_lock
void Recorder_MouseInput(float* x, float* y)
{
    if (!x || !y || !g_recEnable) return;
    std::lock_guard<std::recursive_mutex> l(s_lock);
    const bool lockva = CameraLocked();
    if ((s_playing && lockva) || (s_wishStart && (lockva || g_recLockGoingToStart))) { *x = 0.f; *y = 0.f; }
}

// ---- render thread ----------------------------------------------------------------------
void Recorder_Request(unsigned actions) { s_requests.fetch_or(actions); }

void Recorder_Refresh() { RefreshClips(false); }

bool Recorder_EditorOpen()
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    return s_editorOpen;
}

// botox: ENTER near a route start opens its editor; in the editor ESC closes, ENTER closes
// unless a text field has it. 250 ms debounce so the opening press can't close it (the ps
// point window uses the same rule).
bool Recorder_EditorKey(unsigned vk)
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (!g_recEnable) return false;
    if (s_editorOpen)
    {
        if (GetTickCount64() - s_editorOpenMs <= 250) return vk == VK_RETURN;
        if (vk == VK_ESCAPE || (vk == VK_RETURN && !ImGui::GetIO().WantTextInput)) { s_editorOpen = false; return true; }
        return false;
    }
    if (vk != VK_RETURN || s_nearClip < 0 || s_nearClip >= (int)s_clips.size() || OwnsCmd()) return false;
    s_selected = s_nearClip;
    OpenClipEditor((size_t)s_nearClip);
    return s_editorOpen;
}

static ImU32 Rgba(int r, int g, int b, int a) { return IM_COL32(r, g, b, a); }

static ImU32 AccentU32(float alpha)
{
    const ImVec4 c = ImGui::GetStyleColorVec4(ImGuiCol_Accent);
    return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, alpha));
}

// botox text_flag_outline | text_flag_dropshadow
static void OutlinedText(ImDrawList* dl, ImFont* font, float size, ImVec2 p, ImU32 col, const char* text)
{
    const ImU32 black = IM_COL32(0, 0, 0, (col >> IM_COL32_A_SHIFT) & 0xFF);
    dl->AddText(font, size, ImVec2(p.x + 1.f, p.y + 1.f), black, text);
    dl->AddText(font, size, ImVec2(p.x - 1.f, p.y), black, text);
    dl->AddText(font, size, ImVec2(p.x + 1.f, p.y), black, text);
    dl->AddText(font, size, ImVec2(p.x, p.y - 1.f), black, text);
    dl->AddText(font, size, ImVec2(p.x, p.y + 1.f), black, text);
    dl->AddText(font, size, p, col, text);
}

static void WorldFloorDisc(ImDrawList* dl, const Vec3& c, float radius, ImU32 fill, ImU32 outline, int seg, float th)
{
    ImVec2 pts[64];
    seg = std::min(seg, 64);
    for (int i = 0; i < seg; ++i)
    {
        const float a = ((float)i / (float)seg) * 6.28318530718f;
        if (!W2S_Project(Vec3(c.x + cosf(a) * radius, c.y + sinf(a) * radius, c.z + 1.f), pts[i])) return;
    }
    dl->AddConvexPolyFilled(pts, seg, fill);
    dl->AddPolyline(pts, seg, outline, ImDrawFlags_Closed, th);
}

static Vec3 FramePos(const RecFrame& f) { return Vec3(f.posX, f.posY, f.posZ); }

// botox enqueue_path: frames [begin, end) as polyline strips, broken where a point is off screen.
// Strided past 4096 points: a full redraw cost one projection per recorded tick per frame, so fps
// fell the longer a recording ran. Last frame always drawn.
template <class Frames>
static void DrawPath(ImDrawList* dl, const Frames& frames, size_t begin, size_t end, ImU32 col, float th)
{
    end = std::min(end, frames.size());
    if (begin + 1 >= end) return;
    const size_t n = end - begin, step = n > 4096 ? n / 4096 : 1;
    std::vector<ImVec2> strip;
    strip.reserve(std::min<size_t>(n, 4097));
    const auto flush = [&]() { if (strip.size() >= 2) dl->AddPolyline(strip.data(), (int)strip.size(), col, ImDrawFlags_None, th); strip.clear(); };
    for (size_t i = begin;; i += step)
    {
        if (i >= end) i = end - 1;
        ImVec2 cur;
        if (W2S_Project(FramePos(frames[i]), cur)) strip.push_back(cur);
        else flush();
        if (i == end - 1) break;
    }
    flush();
}

static void RenderPath(ImDrawList* dl, const std::vector<RecFrame>& frames, unsigned long long startMs)
{
    if (!g_recShowLine || frames.size() < 2) return;
    const float progress = startMs ? std::clamp((float)(GetTickCount64() - startMs) / 250.f, 0.f, 1.f) : 1.f;
    const ImVec4 acc = ImGui::GetStyleColorVec4(ImGuiCol_Accent);
    const ImU32 col = Rgba((int)(255.f + (acc.x * 255.f - 255.f) * progress), (int)(255.f + (acc.y * 255.f - 255.f) * progress),
                           (int)(255.f + (acc.z * 255.f - 255.f) * progress), (int)(255.f * progress));

    WorldFloorDisc(dl, FramePos(frames[0]), k_startRadius * 0.45f, Rgba(0, 0, 0, 100), AccentU32(0.85f), 64, 1.5f);
    DrawPath(dl, frames, 0, frames.size(), col, 0.5f);
}

static void RenderRoutePreview(ImDrawList* dl)
{
    if (s_clips.empty()) return;
    const float dt = ImGui::GetIO().DeltaTime;
    if (s_pointProgress.size() != s_clips.size()) s_pointProgress.assign(s_clips.size(), 1.f);
    ImFont* font = g_menuReg ? g_menuReg : ImGui::GetFont();

    for (size_t i = 0; i < s_clips.size(); ++i)
    {
        const RecClip& route = s_clips[i];
        if (route.frames.empty()) continue;
        const RecFrame& first = route.frames[0];
        const Vec3 start = FramePos(first);
        const float distance = s_cmdPos.DistTo(start);
        if (distance < k_startRadius && s_nearClip < 0) s_nearClip = (int)i;

        // botox 11-03: editor open = kept ticks bright, trimmed ends faint, start/end follow the sliders
        if (s_editorOpen && s_editorClip == (int)i)
        {
            const int last = (int)route.frames.size() - 1;
            int ts = std::clamp(s_editorStart, 0, last), te = std::clamp(s_editorEnd, 0, last);
            if (ts > te) std::swap(ts, te);
            const ImU32 cut = Rgba(255, 255, 255, 40);
            DrawPath(dl, route.frames, 0, (size_t)ts + 1, cut, 1.f);
            DrawPath(dl, route.frames, (size_t)te, route.frames.size(), cut, 1.f);
            DrawPath(dl, route.frames, (size_t)ts, (size_t)te + 1, AccentU32(1.f), 1.5f);
            WorldFloorDisc(dl, FramePos(route.frames[ts]), k_startRadius * 0.45f, Rgba(0, 0, 0, 100), AccentU32(0.85f), 64, 1.5f);
            ImVec2 endScreen;
            if (W2S_Project(FramePos(route.frames[te]), endScreen))
            {
                dl->AddCircleFilled(endScreen, 4.f, Rgba(0, 0, 0, 100), 32);
                dl->AddCircle(endScreen, 4.f, AccentU32(1.f), 32);
                if (font) OutlinedText(dl, font, font->FontSize, ImVec2(endScreen.x + 7.f, endScreen.y - font->FontSize * 0.5f), Rgba(255, 255, 255, 255), "end");
            }
            continue;
        }

        if (distance < k_startRadius && font)
        {
            Vec3 fwd;
            AngleVectors(Vec3(first.pitch, first.yaw, 0.f), &fwd);
            ImVec2 aim;
            if (W2S_Project(s_localEye + fwd * 100.f, aim))
            {
                dl->AddCircleFilled(aim, 4.f, Rgba(0, 0, 0, 100), 32);
                dl->AddCircle(aim, 4.f, Rgba(255, 255, 255, 255), 32);
                const ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.f, "aim here");
                OutlinedText(dl, font, font->FontSize, ImVec2(aim.x + 7.f, aim.y - ts.y * 0.5f), Rgba(255, 255, 255, 255), "aim here");
            }
        }

        float alphaMul = 1.f;
        if (distance > 900.f) alphaMul = std::clamp((1000.f - distance) / 100.f, 0.f, 1.f);
        if (alphaMul <= 0.f) continue;

        // botox 11-04: idle line = own checkbox, only near the start (fades 250-300u)
        if (g_recPreviewLine && distance < k_previewLineDist)
            DrawPath(dl, route.frames, 0, route.frames.size(), AccentU32(0.55f * std::clamp((k_previewLineDist - distance) / 50.f, 0.f, 1.f)), 1.f);

        ImVec2 screen;
        if (!W2S_Project(start, screen)) continue;
        s_pointProgress[i] += (1.f - s_pointProgress[i]) * std::clamp(dt * 5.f, 0.f, 1.f);

        WorldFloorDisc(dl, start, k_startRadius * 0.45f * s_pointProgress[i], Rgba(0, 0, 0, (int)(100.f * alphaMul)),
                       AccentU32(0.85f * alphaMul), 64, 1.5f);

        if (font && !route.name.empty())
        {
            const float size = font->FontSize * 0.82f;
            const std::string title = route.Label();
            const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, title.c_str());
            OutlinedText(dl, font, size, ImVec2(screen.x - ts.x * 0.5f, screen.y - 34.f), Rgba(225, 225, 225, (int)(255.f * alphaMul)),
                         title.c_str());
        }
    }
}

// ---- botox 0b8b565 recorder panels: practice / point settings / route calc chrome (MenuPanelBegin),
// title band + one grey label / white value row (route calc keys panel layout)
static constexpr float k_panelBand = 25.f, k_panelPad = 8.f;

static ImVec2 RowPanelSize(ImFont* font, const char* title, const char* label, const char* value)
{
    ImFont* bold = g_menuBold ? g_menuBold : font;
    auto W = [](ImFont* f, const char* s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.f, s).x; };
    return ImVec2(std::max(W(font, label) + 22.f + W(font, value) + k_panelPad * 2.f, W(bold, title) + 40.f),
                  k_panelBand + k_panelPad + font->FontSize + 2.f);
}

static void RowPanel(const char* id, ImFont* font, const char* label, const char* value, int flags, float alpha)
{
    MenuPanelBegin(id, "recorder", flags, alpha);
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    const float valueW = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.f, value).x;
    const float rowY = w->Pos.y + k_panelBand + 2.f;
    w->DrawList->AddText(font, font->FontSize, ImVec2(w->Pos.x + k_panelPad, rowY), ImColor(0.63f, 0.63f, 0.63f, alpha), label);
    w->DrawList->AddText(font, font->FontSize, ImVec2(w->Pos.x + w->Size.x - k_panelPad - valueW, rowY), ImColor(1.f, 1.f, 1.f, alpha), value);
    ImGui::End();
}

// botox panel_flags minus its "game window focused" NoMove: ImGui gets no mouse here while unfocused
static constexpr int k_panelFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse |
                                    ImGuiWindowFlags_NoResize;

static void RenderClipperBox()
{
    if (!g_recClipper || !g_recClipperBox) return;
    const float dt = g_globalVars ? g_globalVars->interval_per_tick : 0.015f;
    const char* label = nullptr;
    char value[48] = {};
    if (s_playing)        { label = "playback";  snprintf(value, sizeof(value), "%.1f / %.1f s", (float)s_playIdx * dt, (float)s_playFrames.size() * dt); }
    else if (s_recording) { label = "recording"; snprintf(value, sizeof(value), "%.1f s", (float)s_recFrames.size() * dt); }
    else if (s_clipSession.active)
    {
        label = "clipping";
        const size_t n = s_clipSession.frames.size();
        snprintf(value, sizeof(value), "%.1f s", (float)(n - std::min(n, (size_t)s_clipSession.still)) * dt);
    }
    else if (!s_clipHistory.empty())
    {
        label = "last clip";
        snprintf(value, sizeof(value), "%.1f s%s", (float)s_clipHistory.front().frames.size() * dt, s_clipHistory.front().savedAs.empty() ? "" : "  saved");
    }
    else return;

    ImFont* font = g_menuReg ? g_menuReg : ImGui::GetFont();
    ImGui::SetNextWindowPos(ImVec2(24.f, 96.f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(RowPanelSize(font, "recorder", label, value), ImGuiCond_Always);
    RowPanel("botox-recorder-clipper", font, label, value, k_panelFlags | ImGuiWindowFlags_NoFocusOnAppearing, 1.f);
}

// botox moved this off the paint queue onto the clipper box's window chrome (0b8b565)
static void RenderIndicator()
{
    if (!g_recRender) return;
    const float target = (s_recording || OwnsCmd()) ? 1.f : 0.f;
    s_indAlpha = std::clamp(s_indAlpha + (target - s_indAlpha) * (1.f - std::exp(-k_indicatorLerpK * ImGui::GetIO().DeltaTime)), 0.f, 1.f);
    if (s_indAlpha <= 0.01f) return;

    const char* label = nullptr;
    char value[48] = {};
    if (s_recording) { label = "recording"; snprintf(value, sizeof(value), "%zu ticks", s_recFrames.size()); }
    else             { label = s_wishStart ? "going to start" : "playback"; snprintf(value, sizeof(value), "%zu / %zu", s_playIdx, s_playFrames.size()); }

    ImFont* font = g_menuReg ? g_menuReg : ImGui::GetFont();
    constexpr float edge = 7.f;
    const ImVec2 size = RowPanelSize(font, "recorder", label, value);
    const ImVec2 disp = ImGui::GetMainViewport()->Size;   // a window: logical (dpi) px, not the screen

    ImVec2 pos(edge, edge);
    switch (g_recPosition)
    {
    case 1: pos = ImVec2(edge, disp.y - size.y - edge); break;
    case 2: pos = ImVec2(disp.x - size.x - edge, disp.y - size.y - edge); break;
    default: break;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, s_indAlpha);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    RowPanel("botox-recorder-timer", font, label, value, k_panelFlags | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs, s_indAlpha);
    ImGui::PopStyleVar();
}

static void RenderClipEditor()
{
    if (!s_editorOpen) return;
    if (s_editorClip < 0 || s_editorClip >= (int)s_clips.size() || s_clips[s_editorClip].frames.empty()) { s_editorOpen = false; return; }
    RecClip& clip = s_clips[s_editorClip];

    const ImVec2 disp = ImGui::GetMainViewport()->Size;   // a window: logical (dpi) px, not the screen
    const float tick = (float)std::max(clip.tickrate, 1);
    ImGui::SetNextWindowPos(ImVec2(disp.x - 270.f, 20.f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(250.f, 0.f), ImVec2(250.f, FLT_MAX));
    MenuPanelBegin("botox-recorder-editor", "edit route", k_panelFlags | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::SetCursorPosY(30.f);

    const int maxFrame = (int)clip.frames.size() - 1;
    s_editorStart = std::clamp(s_editorStart, 0, maxFrame);
    s_editorEnd   = std::clamp(s_editorEnd, 0, maxFrame);

    ImGui::TextDisabled("%zu ticks   %.1f s   %d tick", clip.frames.size(), (float)clip.frames.size() / tick, clip.tickrate);
    ImGui::InputText("name##mr_editor", s_editorName, sizeof(s_editorName));
    ImGui::SliderInt("start tick##mr_editor", &s_editorStart, 0, maxFrame, "%d");
    ImGui::SliderInt("end tick##mr_editor", &s_editorEnd, 0, maxFrame, "%d");
    ImGui::TextDisabled("kept %.1f s", (float)(std::abs(s_editorEnd - s_editorStart) + 1) / tick);

    if (ImGui::Button("apply", ImVec2(-1.f, 15.f))) ApplyClipEditor();
    if (ImGui::Button("close", ImVec2(-1.f, 15.f))) s_editorOpen = false;
    ImGui::End();
}

// botox check_map_change, on the render tick like botox's paint
static void CheckMapChange()
{
    static bool s_wasInGame = false;
    if (!IsInGame())
    {
        if (s_wasInGame || !s_map.empty())
        {
            s_map.clear();
            s_clips.clear();
            s_selected = -1;
            s_recFrames.clear();
            s_editorOpen = false;
            ResetAll();
            ClearClipHistory();
        }
        s_wasInGame = false;
        return;
    }
    const std::string level = RecLevelName();
    if (level.empty() || (s_wasInGame && s_map == level)) return;
    s_wasInGame = true;
    s_map = level;
    s_selected = -1;
    s_editorOpen = false;
    s_recFrames.clear();
    ResetAll();
    ClearClipHistory();
    RefreshClips(false);
    DebugLog("REC: joined %s, %d routes", s_map.c_str(), (int)s_clips.size());
}

static void RenderBody()
{
    CheckMapChange();
    s_nearClip = -1;
    if (!g_recEnable || !IsInGame()) { s_editorOpen = false; return; }

    if (!OwnsCmd() && GetTickCount64() - s_lastRefreshMs > 5000)
    {
        s_lastRefreshMs = GetTickCount64();
        RefreshClips(true);
    }

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (s_localAlive)
    {
        if (OwnsCmd())        RenderPath(dl, s_playFrames, s_pathStartMs);
        else if (s_recording) RenderPath(dl, s_recFrames, 0);
        else                  RenderRoutePreview(dl);

        // menu: picked clip buffer entry shown in the world
        if (g_showMenu && s_clipSelected >= 0 && s_clipSelected < (int)s_clipHistory.size())
        {
            const auto& frames = s_clipHistory[s_clipSelected].frames;
            DrawPath(dl, frames, 0, frames.size(), Rgba(255, 255, 255, 200), 1.5f);
            if (!frames.empty())
                WorldFloorDisc(dl, FramePos(frames[0]), k_startRadius * 0.45f, Rgba(0, 0, 0, 100), Rgba(255, 255, 255, 200), 64, 1.5f);
        }
    }
    RenderIndicator();
    RenderClipEditor();
    RenderClipperBox();
}

static bool RenderSeh()
{
    __try { RenderBody(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void Recorder_Render()
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (!RenderSeh()) s_editorOpen = false;
}

// botox menu_tab_movement "routes" group body
void Recorder_MenuRoutes()
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    if (s_map.empty())
        ImGui::TextDisabled("join a map to see its routes");
    else
        ImGui::TextDisabled("%s   %d routes   server %d tick", s_map.c_str(), (int)s_clips.size(), ServerTickrate());

    if (ImGui::BeginListBox("##recorder routes", ImVec2(-1.f, 220.f)))
    {
        for (size_t i = 0; i < s_clips.size(); ++i)
        {
            const RecClip& c = s_clips[i];
            const float seconds = (float)c.frames.size() / (float)std::max(c.tickrate, 1);
            char row[384];
            snprintf(row, sizeof(row), "%s   %zu ticks  %.1fs##route %zu", c.Label().c_str(), c.frames.size(), seconds, i);
            if (ImGui::Selectable(row, s_selected == (int)i, ImGuiSelectableFlags_AllowDoubleClick))
            {
                s_selected = (int)i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) OpenClipEditor(i);
            }
        }
        ImGui::EndListBox();
    }

    const bool has = s_selected >= 0 && s_selected < (int)s_clips.size();
    ImGui::BeginDisabled(!has);
    if (ImGui::Button("edit route", ImVec2(-1.f, 15.f)) && has) OpenClipEditor((size_t)s_selected);
    if (ImGui::Button("delete route", ImVec2(-1.f, 15.f)) && has) DeleteClip((size_t)s_selected);
    ImGui::EndDisabled();

    if (ImGui::Button("refresh routes", ImVec2(-1.f, 15.f))) RefreshClips(false);
}

// botox menu_tab_movement "clip buffer" group body (11-17)
void Recorder_MenuClips()
{
    std::lock_guard<std::recursive_mutex> l(s_lock);
    ImGui::TextDisabled(s_clipSession.active ? "clipping...   move, stop = clip" : "move from standing, stop = clip");

    if (ImGui::BeginListBox("##recorder clip buffer", ImVec2(-1.f, 110.f)))
    {
        const float tick = (float)std::max(ServerTickrate(), 1);
        for (size_t i = 0; i < s_clipHistory.size(); ++i)
        {
            const RecHistClip& c = s_clipHistory[i];
            char row[128];
            snprintf(row, sizeof(row), "#%zu   %.1f s   %zu ticks%s%s##clip %zu", i + 1, (float)c.frames.size() / tick, c.frames.size(),
                     c.rolled ? "   cut" : "", c.savedAs.empty() ? "" : "   saved", i);
            if (ImGui::Selectable(row, s_clipSelected == (int)i, ImGuiSelectableFlags_AllowDoubleClick))
            {
                s_clipSelected = (int)i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SaveBuffered(i);
            }
        }
        ImGui::EndListBox();
    }

    // newest = same path as the key: a session in progress gets cut and saved
    const bool picked = s_clipSelected >= 0 && s_clipSelected < (int)s_clipHistory.size();
    ImGui::BeginDisabled(s_clipHistory.empty() && !s_clipSession.active);
    if (ImGui::Button(picked ? "save picked clip" : "save newest clip", ImVec2(-1.f, 15.f)))
    {
        if (picked) SaveBuffered((size_t)s_clipSelected);
        else        Recorder_Request(REC_CLIP);
    }
    if (ImGui::Button("clear clip buffer", ImVec2(-1.f, 15.f))) ClearClipHistory();
    ImGui::EndDisabled();
}
