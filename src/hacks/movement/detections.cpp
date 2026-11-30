#include "detections.h"
#include "detections_core.h"
#include "../aim/aim.h"
#include "../hud/points.h"            // botox points_on_trick
#include "../misc/misc_overlays.h"    // botox on_healthshot
#include "../misc/names.h"            // g_detectionPrefixList
#include "../misc/game_pure.h"        // NoPercent: ChatPrintf formats the line
#include <cstdio>
#include <random>
#include <string>

static std::string Hex(const float* c)
{
    const auto b8 = [](float v) { return (int)((v < 0.f ? 0.f : v > 1.f ? 1.f : v) * 255.f + 0.5f); };   // hand-edited cfg > 1 = 3 digits
    char b[8];
    snprintf(b, sizeof(b), "%02X%02X%02X", b8(c[0]), b8(c[1]), b8(c[2]));
    return b;
}

// botox push_notice pick_prefix: static text, or random rows never twice in a row
static std::string PickPrefix()
{
    static char last[64] = {};
    static std::minstd_rand rng(std::random_device{}());
    if (g_detectionPrefixMode == 1) return g_detectionPrefix;
    if (g_detectionPrefixMode != 2) return {};
    const int i = DetPickPrefix(g_detectionPrefixList.text, g_detectionPrefixList.count, last, (unsigned)rng());
    if (i < 0) last[0] = 0;
    else       strncpy_s(last, g_detectionPrefixList.text[i], _TRUNCATE);
    return last;
}

// botox push_notice detection_html: accent label, separator, prefix, trick, each its own color
static void Line(const char* event, const std::string& prefix)
{
    const std::string pre = prefix.empty() ? std::string() : "\x07" + Hex(g_detectionPrefixColor) + n_game::NoPercent(prefix) + " ";
    std::string label = n_game::NoPercent(g_detectionLabel);
    if (label.empty()) label = "botox";
    const std::string line = "\x07" + Hex(g_accentColor) + label +
                             "\x07" + Hex(g_detectionSeparatorColor) + n_game::NoPercent(g_detectionSeparator[0] ? g_detectionSeparator : " | ") +
                             pre + "\x07" + Hex(g_detectionLabelColor) + event;
    Aim_ChatPrint(line.c_str());
    DebugLog("DET: %s", event);
}

static void Print(DetType type, const char* event)
{
    if (!g_detections || !(g_detectionTypes & (1 << type))) return;
    Line(event, PickPrefix());
}

// botox push_notice CHAT_TOKEN_JUMPSTATS + jump_stats g_jump_stats_line: accent label, grey " |",
// values in the tier color, words grey
void Jumpstats_Tick(const JsFrame& frame, const JsCmd& cmd, float maxspeed)
{
    static JsState s;
    static JsFrame lastFrame;
    static JsCmd lastCmd;
    static bool have = false;
    if (!g_jumpstats) { s = {}; have = false; return; }

    JsResult r;
    const bool landed = have && JsStep(s, lastFrame, frame, lastCmd, JsScale(maxspeed), g_jumpstatsShowFails, r);
    lastFrame = frame; lastCmd = cmd; have = true;
    if (!landed) return;

    static constexpr const char* kColors[6] = { "BEBEBE", "4B6AF9", "41FE3F", "FC0301", "E0AD37", "D22CE4" };
    const char* v = kColors[r.tier];
    const char* g = kColors[0];
    char label[64]; int n = 0;
    for (const char* p = g_detectionLabel; *p && n < 63; ++p) if (*p != '%') label[n++] = *p;   // ChatPrintf formats
    label[n] = 0;
    char line[512];
    // "%%%%" -> "%%" in line -> ChatPrintf prints "%"
    snprintf(line, sizeof(line),
             "\x07%02X%02X%02X%s\x07" "7D7D7D |"
             "\x07%s %s: %.2f\x07%s units | \x07%s%d\x07%s strafes | \x07%s%.0f\x07%s pre | "
             "\x07%s%.0f\x07%s max | \x07%s%.2f\x07%s height | \x07%s%d%%%%\x07%s sync",
             (int)(g_accentColor[0] * 255), (int)(g_accentColor[1] * 255), (int)(g_accentColor[2] * 255),
             n ? label : "botox",
             v, r.name, r.distance, g, v, r.strafes, g, v, r.pre, g,
             v, r.max, g, v, r.height, g, v, r.sync, g);
    Aim_ChatPrint(line);
    DebugLog("JSTAT: %s %.2f tier=%d strafes=%d pre=%.0f max=%.0f h=%.2f sync=%d",
             r.name, r.distance, r.tier, r.strafes, r.pre, r.max, r.height, r.sync);
}

// keep = chain x2+ printed live: same prefix as x1. Own slot, a pixelsurf mid chain cannot swap it
static void PrintEb(int chain, bool keep)
{
    static std::string prefix;
    if (!g_detections || !(g_detectionTypes & (1 << DET_EB))) return;
    if (!keep || g_detectionPrefixMode != 2) prefix = PickPrefix();
    char ev[32];
    if (chain > 1) snprintf(ev, sizeof(ev), "edgebugged x%d", chain);
    else           snprintf(ev, sizeof(ev), "edgebugged");
    Line(ev, prefix);
}

bool Detections_Tick(const DetTick& t)
{
    bool trick = false;
    static DetEb eb;
    static int chain = 0, groundTicks = 0;
    static int tbOff = 1 << 30, asOff = 1 << 30, psOff = 1 << 30, wcOff = 1 << 30;

    // chain ends on 2 ground ticks or a jump (botox). Stack mode: TF2 chat cannot rewrite a line
    // the way botox's panorama restack does, so the streak prints once, when it ends.
    // ponytail: stack = print-on-end; live in-place update needs a CHudChat history patch
    groundTicks = t.onGround ? groundTicks + 1 : 0;
    if (chain && (groundTicks >= 2 || (t.onGround && t.jumpPressed)))
    {
        if (g_detectionStackEb) PrintEb(chain, false);
        chain = 0;
    }

    DetStart st;
    st.air        = !t.onGround && t.walk;
    st.landedWalk = t.onGround && t.walk;
    st.vz = t.vz; st.speed = t.speed; st.tick = t.tick;
    const float g = t.gravity * 0.5f * t.interval;
    // botox run_detections prev_ok / prev_vz, read before DetEbStep rolls them (points: jb / head)
    const bool prevOk = eb.prevAir && eb.prevTick == t.tick - 1;
    const float prevVz = eb.prevVz;
    // botox: "an edge surf pin prints edgesurfed below, never an edgebug too"
    if (DetEbStep(eb, st, g, t.tb || t.esVeto, t.ps))
    {
        ++chain;
        trick = true;
        if (!g_detectionStackEb) PrintEb(chain, chain > 1);
        Healthshot_Trigger(1);                 // botox on_healthshot( 1 ) + points_on_trick
        Points_OnTrick(PTS_EDGE_BUG);
    }

    // botox detect() -- fresh = the trick (points + print), still held = its ride bonus
    const auto det = [](bool now, int& off, int trick) {
        if (DetFresh(now, off)) { Points_OnTrick(trick); return true; }
        if (now) Points_OnTrick(trick + (PTS_PIXEL_SURF_RIDE - PTS_PIXEL_SURF));
        return false;
    };
    if (det(t.tb, tbOff, PTS_TEXTURE_BUG)) Print(DET_TB, "texturebugged");
    if (det(t.as, asOff, PTS_AIR_STUCK)) Print(DET_AS, "airstucked");
    const bool psPhys = t.ps && !t.as && !t.tb && !t.esVeto;
    if (psPhys || t.esPhys) trick = true;
    if (det(psPhys, psOff, PTS_PIXEL_SURF)) { Print(DET_PS, "pixelsurfed"); Healthshot_Trigger(2); }
    if (DetFresh(t.wc, wcOff)) { Print(DET_WC, "wallclimbed"); Points_OnTrick(PTS_WALL_CLIMB); }
    // botox es_phys: 125 + "edgesurfed" on the catch, 25 a ride tick while it keeps pinning
    static DetEs es;
    switch (DetEsStep(es, t.esPhys, t.esHeld)) {
    case 1:
        Points_OnTrick(PTS_EDGE_SURF);
        Print(DET_ESURF, "edgesurfed");
        DebugLog("TBC: es xy=%.1f vz=%.3f tick=%d", t.speed, t.vz, t.tick);
        break;
    case 2: Points_OnTrick(PTS_EDGE_SURF_RIDE); break;
    default: break;
    }
    // botox jump bug / head ceiling points (fireman needs a ladder, TF2 has none)
    if (prevOk && prevVz < 0.f && st.air && t.vz > 250.f) Points_OnTrick(PTS_JUMP_BUG);
    if (prevOk && prevVz > g * 2.f + 1.f && st.air && fabsf(t.vz + g) < 1.f) Points_OnTrick(PTS_HEAD_CEILING);
    return trick;
}
