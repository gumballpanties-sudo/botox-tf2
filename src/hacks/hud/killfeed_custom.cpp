#include "killfeed_custom.h"
#include "killfeed_custom_pure.h"
#include "gif_tex.h"
#include "hud_extra.h"          // HudFonts_TestBuild
#include "animclock.h"         // game-time clock: host_framerate / host_timescale / demo_timescale / pause
#include "../menu/fonts.h"      // FontSig / FontSettle / Fonts_FindPath / Fonts_ApplyFlags
#include "../misc/names.h"      // g_nameList: name live
#include "../../globals/globals.h"
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>

// ============================================================================================
// fpsoverlay killfeed.cpp + names.cpp collect, 1:1 except:
//   sheets      decoded by GDI+ (gif_tex, no d3dx9 here), same 6 embedded PNGs
//   clock       fpsoverlay animclock.h, ticked here (only the feed runs on game time)
//   rows        every player's kill; misc > "only your killfeed" = fpsoverlay's self-only feed
//   names       IVEngineClient::GetPlayerInfo: h_GetPlayerInfo already applies custom / streamer names
//   font        fonts tab > custom killfeed (atlas face; its dropshadow / outline flags turn the text ones on)
//   left out    per-reskin SVG icon (AWPer Hand only, fpsoverlay weaponhud rasterizer not in this dll)
// ============================================================================================

#include "../../dependencies/data/killfeed/kf_sheet0.h"    // d_images.png     512x512
#include "../../dependencies/data/killfeed/kf_sheet1.h"    // d_images_v2.png  512x1024
#include "../../dependencies/data/killfeed/kf_sheet2.h"    // d_images_v3.png  512x1024
#include "../../dependencies/data/killfeed/kf_csheet0.h"   // consistent d.png  1024x1024
#include "../../dependencies/data/killfeed/kf_csheet1.h"   // consistent d2.png  512x512
#include "../../dependencies/data/killfeed/kf_csheet2.h"   // consistent d3.png  512x1024

// ---- lock-free single producer (game thread) / single consumer (render thread) ring ---------
template<typename T, size_t N>
class SpscQueue {
    T                   m_buf[N + 1];
    std::atomic<size_t> m_read{0};
    std::atomic<size_t> m_write{0};
public:
    bool push(const T& v) {
        size_t w    = m_write.load(std::memory_order_relaxed);
        size_t next = (w + 1) % (N + 1);
        if (next == m_read.load(std::memory_order_acquire)) return false;
        m_buf[w] = v;
        m_write.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& v) {
        size_t r = m_read.load(std::memory_order_relaxed);
        if (r == m_write.load(std::memory_order_acquire)) return false;
        v = m_buf[r];
        m_read.store((r + 1) % (N + 1), std::memory_order_release);
        return true;
    }
};

// ---- sheets ---------------------------------------------------------------------------------
namespace
{
    struct Sheet { const char* id; const unsigned char* data; unsigned len; float w, h; };
    const Sheet kSheets[6] = {
        { "kf_sheet0",  g_kfSheet0,  g_kfSheet0Len,  512.f,  512.f  },
        { "kf_sheet1",  g_kfSheet1,  g_kfSheet1Len,  512.f,  1024.f },
        { "kf_sheet2",  g_kfSheet2,  g_kfSheet2Len,  512.f,  1024.f },
        { "kf_csheet0", g_kfCSheet0, g_kfCSheet0Len, 1024.f, 1024.f },
        { "kf_csheet1", g_kfCSheet1, g_kfCSheet1Len, 512.f,  512.f  },
        { "kf_csheet2", g_kfCSheet2, g_kfCSheet2Len, 512.f,  1024.f },
    };
    GifTex* s_gif[6] = {};   // gif_tex cache entries: node-based map, stable

    // RENDER THREAD. 0 = not decoded / upload failed. Reset drops the texture (GifTex_ReleaseAll), next call re-uploads.
    ImTextureID SheetTex(int i, float& w, float& h)
    {
        if (i < 0 || i >= 6) return (ImTextureID)0;
        if (!s_gif[i]) s_gif[i] = GifTex_Get(kSheets[i].id, kSheets[i].data, kSheets[i].len);
        w = kSheets[i].w; h = kSheets[i].h;
        GifTex_Size(s_gif[i], w, h);
        return GifTex_Frame(s_gif[i], 0.0);
    }

    struct KillEntry {
        char      attackerName[128];
        char      victimName[128];
        bool      localIsAttacker;
        int       attackerTeam;   // 2 RED, 3 BLU, 0 unknown
        int       victimTeam;
        double    birthTime;      // < 0 until the render thread drains it
        float     slidePos, slideVel;
        float     alpha;
        bool      active;
        bool      slidingOut;
        int       slideOutDir;    // +1 exit right, -1 exit left
        float     renderY;        // animated y; -9999 = snap on first frame
        float     renderYVel;
        kfc::Icon icon;
    };

    constexpr int k_kfBufSize = 8;
    std::deque<KillEntry>           s_entries;    // render thread only, oldest first
    SpscQueue<KillEntry, k_kfBufSize> s_pushQueue;

    // ---- hud_deathnotice_time: tiny while on hides the stock feed (0.00001: TF2 still runs the
    // entry -- GetPlayerName etc. -- before it expires, so its caches stay fresh) ----
    ConVar* s_noticeCv   = nullptr;
    float   s_noticeOrig = 5.f;
    bool    s_noticeHeld = false;

    void HoldNotice(bool hold)
    {
        if (!s_noticeCv && g_cvar) s_noticeCv = g_cvar->FindVarWalk("hud_deathnotice_time");
        if (!s_noticeCv) return;
        if (hold)
        {
            if (!s_noticeHeld)
            {
                // the string half: ForceFloat never touches it, so a crash that left the float pinned
                // at 0.00001 still has the player's value there
                float cur = s_noticeCv->GetFloat();
                const ConVarStr s = ConVarStrSlot(s_noticeCv);
                __try { if (s.ppStr && *s.ppStr) cur = (float)atof(*s.ppStr); }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
                s_noticeOrig = (cur > 0.001f) ? cur : 5.f;
                s_noticeHeld = true;
            }
            s_noticeCv->ForceFloat(0.00001f);   // pinned every frame, like the crosshair suppress
            return;
        }
        if (s_noticeHeld) { s_noticeCv->ForceFloat(s_noticeOrig); s_noticeHeld = false; }
    }

    // ---- font -------------------------------------------------------------------------------
    ImFont*    s_font        = nullptr;
    int        s_fontLook    = 0;   // FontTextLook of the face: dropshadow / outline bits
    uint32_t   s_fontApplied = 0;
    FontSettle s_fontSettle;

    // enable is in the sig: the face only sits in the atlas while the feed is on
    uint32_t KfFontSig() { return FontSig(g_kfFontName, g_kfFontSize, g_kfFontFlags, g_customKillfeedEnable ? 1 : 0); }

    // ---- game-time clock (fpsoverlay render.cpp AnimClock_Tick): row lifetime, slides, fades, glow,
    // blob and precipitation follow host_framerate / host_timescale / demo_timescale and stop on pause ----
    double s_animTime = 0.0;
    float  s_animDt   = 0.f;
}

__declspec(noinline) static bool AnimEngineBool(int slot)
{
    if (!g_engine) return false;
    bool r = false;
    __try { r = VCall<bool>(g_engine, slot); } __except (EXCEPTION_EXECUTE_HANDLER) { r = false; }
    return r;
}

// RENDER THREAD, once per drawn frame while the feed is on. The first frame after enable steps 0.
static void AnimClock_Tick()
{
    static LARGE_INTEGER s_freq{}, s_last{};
    if (!s_freq.QuadPart) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double real = (s_last.QuadPart && s_freq.QuadPart) ? double(now.QuadPart - s_last.QuadPart) / double(s_freq.QuadPart) : 0.0;
    s_last = now;

    static ConVar *s_hf = nullptr, *s_ts = nullptr, *s_dts = nullptr, *s_cheats = nullptr;
    if (g_cvar && !(s_hf && s_ts && s_dts && s_cheats))
    {
        if (!s_hf)     s_hf     = g_cvar->FindVarWalk("host_framerate");
        if (!s_ts)     s_ts     = g_cvar->FindVarWalk("host_timescale");
        if (!s_dts)    s_dts    = g_cvar->FindVarWalk("demo_timescale");
        if (!s_cheats) s_cheats = g_cvar->FindVarWalk("sv_cheats");
    }
    const AnimClockIn in = {
        real,
        s_hf  ? s_hf->GetFloat()  : 0.f,
        s_ts  ? s_ts->GetFloat()  : 1.f,
        s_dts ? s_dts->GetFloat() : 1.f,
        s_cheats && s_cheats->GetFloat() != 0.f,
        AnimEngineBool(animslot::engIsPlayingDemo),
        AnimEngineBool(animslot::engIsPaused),
    };
    const double dt = AnimClockStep(in);
    s_animDt = float(dt);
    s_animTime += dt;

    // edge-triggered: what drives the clock, logged when it changes
    const int   mode = AnimClockMode(in);
    const float val  = mode == 1 ? in.hostFramerate : mode == 2 ? in.hostTimescale : 0.f;
    const float dsc  = in.demo ? in.demoTimescale : 0.f;
    static int s_mode = -1; static float s_val = -1.f, s_dsc = -1.f;
    if (mode != s_mode || val != s_val || dsc != s_dsc)
    {
        s_mode = mode; s_val = val; s_dsc = dsc;
        static constexpr const char* k_names[] = { "real time", "host_framerate", "host_timescale", "paused" };
        DebugLog("KFC: clock %s %.3f (cvars hf=%d ts=%d demo_ts=%d cheats=%d), demo %d x%.2f", k_names[mode], val,
                 s_hf != nullptr, s_ts != nullptr, s_dts != nullptr, s_cheats != nullptr, (int)in.demo, in.demoTimescale);
    }
}

// ==== fpsoverlay drawutils.cpp (only what the feed uses) ======================================
static ImDrawFlags CornerFlagsToImDraw(int cf)
{
    if (cf == 0) return ImDrawFlags_RoundCornersAll;
    ImDrawFlags f = ImDrawFlags_RoundCornersNone;
    if (cf & 1) f |= ImDrawFlags_RoundCornersTopLeft;
    if (cf & 2) f |= ImDrawFlags_RoundCornersTopRight;
    if (cf & 4) f |= ImDrawFlags_RoundCornersBottomLeft;
    if (cf & 8) f |= ImDrawFlags_RoundCornersBottomRight;
    return f == ImDrawFlags_RoundCornersNone ? ImDrawFlags_RoundCornersAll : f;
}

static void DrawBoxShadow(ImDrawList* dl, float x0, float y0, float x1, float y1, float offX, float offY, float blur,
                          const float color[4], float alphaScale, float rounding, ImDrawFlags cf)
{
    const float sx0 = x0 + offX, sy0 = y0 + offY, sx1 = x1 + offX, sy1 = y1 + offY;
    const int R = (int)(color[0] * 255), G = (int)(color[1] * 255), B = (int)(color[2] * 255);
    const float baseA = std::clamp(color[3] * alphaScale, 0.f, 1.f);
    if (blur > 0.01f)
    {
        const int N = 8;
        for (int i = N - 1; i >= 0; --i)
        {
            const float t = (float)(i + 1) / N;
            const float expand = t * blur;
            const int ai = (int)(baseA * (1.f - t) * 0.8f * 255.f);
            if (ai <= 0) continue;
            dl->AddRectFilled(ImVec2(sx0 - expand, sy0 - expand), ImVec2(sx1 + expand, sy1 + expand),
                              IM_COL32(R, G, B, ai), rounding + expand, cf);
        }
    }
    dl->AddRectFilled(ImVec2(sx0, sy0), ImVec2(sx1, sy1), IM_COL32(R, G, B, (int)(baseA * 255.f)), rounding, cf);
}

// sides: 0 all, bit 0 top, 1 right, 2 bottom, 3 left
static void DrawOutlineSides(ImDrawList* dl, float x0, float y0, float x1, float y1, ImU32 col, float thick, int sf,
                             float rounding, ImDrawFlags cornerFlags)
{
    if (sf == 0) { dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), col, rounding, cornerFlags, thick); return; }
    const ImVec2 pts[4] = { {x0, y0}, {x1, y0}, {x1, y1}, {x0, y1} };
    for (int i = 0; i < 4; ++i)
        if (sf & (1 << i)) dl->AddLine(pts[i], pts[(i + 1) % 4], col, thick);
}

// each enabled layer starts right outside the previous one
static void DrawOutlineLayers(ImDrawList* dl, float x0, float y0, float x1, float y1, float rounding,
                              ImDrawFlags cornerFlags, float alphaScale)
{
    float offset = 0.f;
    const int count = std::clamp(g_kfOutlineLayerCount, 0, kKfOutlineMax);
    for (int i = 0; i < count; ++i)
    {
        if (!g_kfOlEnable[i]) continue;
        const float* c = g_kfOlColor[i];
        const float t = g_kfOlThick[i], expand = offset + t * 0.5f;
        const ImU32 col = IM_COL32((int)(c[0] * 255), (int)(c[1] * 255), (int)(c[2] * 255), (int)(c[3] * 255 * alphaScale));
        if (g_kfOlBlur[i] > 0.f)
        {
            const int kBN = 8;
            for (int bi = kBN; bi >= 1; --bi)
            {
                const float bt = (float)bi / (float)kBN;
                const float bexp = expand + g_kfOlBlur[i] * bt;
                const int bai = (int)((1.f - bt) * c[3] * alphaScale * 200.f);
                if (bai <= 0) continue;
                DrawOutlineSides(dl, x0 - bexp, y0 - bexp, x1 + bexp, y1 + bexp,
                                 IM_COL32((int)(c[0] * 255), (int)(c[1] * 255), (int)(c[2] * 255), bai), t,
                                 g_kfOlSides[i], rounding > 0.f ? rounding + bexp : 0.f, cornerFlags);
            }
        }
        DrawOutlineSides(dl, x0 - expand, y0 - expand, x1 + expand, y1 + expand, col, t, g_kfOlSides[i],
                         rounding > 0.f ? rounding + expand : 0.f, cornerFlags);
        offset += t;
    }
}

static void DrawBlobGradient(ImDrawList* dl, float rx, float ry, float rw, float rh, const float blobColor[3], float alpha,
                             float size, float speed, float timeOffset, float rounding)
{
    if (alpha <= 0.f || rw <= 0.f || rh <= 0.f) return;
    const float t = (float)fmod(s_animTime, 1000.0) * speed + timeOffset;   // game time

    float nx = 0.38f * sinf(t * 0.19f) + 0.27f * sinf(t * 0.31f + 1.1f) + 0.19f * sinf(t * 0.53f + 2.7f);
    float ny = 0.38f * sinf(t * 0.23f + 0.5f) + 0.27f * sinf(t * 0.37f + 2.3f) + 0.19f * sinf(t * 0.47f + 0.9f);
    nx /= 0.84f * 2.f;
    ny /= 0.84f * 2.f;
    const float cx = rx + rw * (0.5f + nx * 0.55f);
    const float cy = ry + rh * (0.5f + ny * 0.55f);

    const float sigma  = size * std::min(rw, rh);
    const float sigma2 = sigma * sigma * 2.f;
    if (sigma2 <= 0.f) return;

    const float warpAmp1 = sigma * 0.45f, warpAmp2 = sigma * 0.18f;
    const float f1 = 2.8f / std::max(rw, rh), f2 = 5.6f / std::max(rw, rh);
    const float ts1 = t * 0.27f, ts2 = t * 0.61f;
    const float r = std::min(rounding, std::min(rw, rh) * 0.5f);

    auto cornerMask = [&](float px, float py) -> float {
        if (r <= 0.f) return 1.f;
        const bool inX = (px < rx + r) || (px > rx + rw - r);
        const bool inY = (py < ry + r) || (py > ry + rh - r);
        if (!(inX && inY)) return 1.f;
        const float qx = (px < rx + r) ? (rx + r) : (rx + rw - r);
        const float qy = (py < ry + r) ? (ry + r) : (ry + rh - r);
        const float dx = px - qx, dy = py - qy;
        return std::clamp(r - sqrtf(dx * dx + dy * dy) + 1.f, 0.f, 1.f);
    };

    constexpr int COLS = 32, ROWS = 24;
    const float stepX = rw / COLS, stepY = rh / ROWS;
    float bright[ROWS + 1][COLS + 1];
    for (int row = 0; row <= ROWS; row++)
    {
        const float vy = ry + row * stepY;
        for (int col = 0; col <= COLS; col++)
        {
            const float vx = rx + col * stepX;
            const float wx = warpAmp1 * sinf(vx * f1 + ts1) * cosf(vy * f1 + ts1 * 0.7f)
                           + warpAmp2 * sinf(vx * f2 + ts2 + 1.3f) * cosf(vy * f2 + ts2 * 1.4f + 2.1f);
            const float wy = warpAmp1 * cosf(vx * f1 + ts1 * 1.3f) * sinf(vy * f1 + ts1 + 0.9f)
                           + warpAmp2 * cosf(vx * f2 + ts2 * 0.8f + 0.7f) * sinf(vy * f2 + ts2 + 3.7f);
            const float wx2 = vx + wx - cx, wy2 = vy + wy - cy;
            bright[row][col] = expf(-(wx2 * wx2 + wy2 * wy2) / sigma2) * cornerMask(vx, vy);
        }
    }

    const int ir = (int)(blobColor[0] * 255), ig = (int)(blobColor[1] * 255), ib = (int)(blobColor[2] * 255);
    auto mkV = [&](float b) -> ImU32 { const int a = (int)(b * alpha * 255.f); return IM_COL32(ir, ig, ib, a < 0 ? 0 : a); };
    for (int row = 0; row < ROWS; row++)
        for (int col = 0; col < COLS; col++)
        {
            const float b00 = bright[row][col], b10 = bright[row][col + 1];
            const float b01 = bright[row + 1][col], b11 = bright[row + 1][col + 1];
            if (b00 < 0.003f && b10 < 0.003f && b01 < 0.003f && b11 < 0.003f) continue;
            dl->AddRectFilledMultiColor(ImVec2(rx + col * stepX, ry + row * stepY),
                                        ImVec2(rx + (col + 1) * stepX, ry + (row + 1) * stepY),
                                        mkV(b00), mkV(b10), mkV(b11), mkV(b01));
        }
}

// mode 0 rain, 1 snow. slot = per-row particle state.
static void DrawPrecipitation(ImDrawList* dl, float bx, float by, float bw, float bh, int mode, int count, float speed,
                              float size, float wind, const float col4[4], float dt, int slot)
{
    if (!dl || bw <= 0.f || bh <= 0.f || count <= 0 || col4[3] <= 0.f) return;

    constexpr int k_maxSlots = k_kfBufSize, k_maxParticles = 200;
    struct Flake { float x, y, startX, sz, opacity, fallSpeed, hPhase, hSpeed, hAmp, vPhase, vSpeed, vAmp; };
    static Flake s_flakes[k_maxSlots][k_maxParticles] = {};
    static bool  s_init[k_maxSlots] = {};
    static float s_bw[k_maxSlots] = {}, s_bh[k_maxSlots] = {}, s_t[k_maxSlots] = {};

    const int N = std::min(count, k_maxParticles);
    slot = std::clamp(slot, 0, k_maxSlots - 1);

    if (!s_init[slot] || fabsf(s_bw[slot] - bw) > 4.f || fabsf(s_bh[slot] - bh) > 4.f)
    {
        s_bw[slot] = bw; s_bh[slot] = bh; s_init[slot] = true;
        auto rf = [](float lo, float hi) { return lo + (hi - lo) * ((rand() % 10000) / 10000.f); };
        for (Flake& f : s_flakes[slot])
        {
            f.startX = rf(0.f, bw); f.x = f.startX; f.y = rf(0.f, bh);
            f.sz = rf(0.5f, 1.5f); f.opacity = rf(0.25f, 0.85f); f.fallSpeed = rf(0.8f, 2.2f);
            f.hPhase = rf(0.f, 6.28318f); f.hSpeed = rf(0.3f, 0.9f); f.hAmp = rf(8.f, 20.f);
            f.vPhase = rf(0.f, 6.28318f); f.vSpeed = rf(0.5f, 1.3f); f.vAmp = rf(10.f, 30.f);
        }
    }

    s_t[slot] += dt;
    const float t = s_t[slot];
    constexpr float kWindSnowDrift = 25.f, kWindRainSlant = 0.6f;
    const int cr = (int)(col4[0] * 255), cg = (int)(col4[1] * 255), cb = (int)(col4[2] * 255);
    const float baseAlpha = col4[3];

    dl->PushClipRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), true);
    for (int i = 0; i < N; ++i)
    {
        Flake& f = s_flakes[slot][i];
        if (mode == 0)
        {
            const float fallPx = f.fallSpeed * bh * speed * dt;
            f.y += fallPx;
            f.x += wind * kWindRainSlant * fallPx;
            if (f.y > bh + 2.f || f.x < -4.f || f.x > bw + 4.f)
            {
                f.x = ((rand() % 10000) / 10000.f) * (bw + fabsf(wind) * 10.f) - fabsf(wind) * 5.f;
                f.y = -f.sz * size * 12.f;
            }
            const float wx = bx + f.x, wy = by + f.y;
            const float len = f.sz * size * 10.f, dx = wind * kWindRainSlant * len, dy = len;
            const float a = baseAlpha * f.opacity;
            dl->AddLine(ImVec2(wx - dx, wy - dy), ImVec2(wx, wy), IM_COL32(cr, cg, cb, (int)(a * 0.12f * 255.f)), 1.0f);
            dl->AddLine(ImVec2(wx - dx * 0.6f, wy - dy * 0.6f), ImVec2(wx, wy), IM_COL32(cr, cg, cb, (int)(a * 0.45f * 255.f)), 1.0f);
            dl->AddLine(ImVec2(wx - dx * 0.2f, wy - dy * 0.2f), ImVec2(wx, wy), IM_COL32(cr, cg, cb, (int)(a * 255.f)), 1.2f);
        }
        else
        {
            f.y += (f.fallSpeed * bh + sinf(t * f.vSpeed + f.vPhase) * f.vAmp) * speed * dt;
            f.startX += wind * kWindSnowDrift * dt;
            f.x = f.startX + sinf(t * f.hSpeed + f.hPhase) * f.hAmp;
            if (f.y > bh + f.sz || f.x < -40.f || f.x > bw + 40.f)
            {
                f.startX = ((rand() % 10000) / 10000.f) * bw;
                f.x = f.startX;
                f.y = -f.sz * size * 3.f;
            }
            const ImVec2 p(bx + f.x, by + f.y);
            const float r = f.sz * size * 2.2f;
            const int baseA = (int)(baseAlpha * f.opacity * 255.f);
            dl->AddCircleFilled(p, r * 3.0f, IM_COL32(cr, cg, cb, (int)(baseA * 0.04f)));
            dl->AddCircleFilled(p, r * 2.0f, IM_COL32(cr, cg, cb, (int)(baseA * 0.12f)));
            dl->AddCircleFilled(p, r * 1.3f, IM_COL32(cr, cg, cb, (int)(baseA * 0.30f)));
            dl->AddCircleFilled(p, r * 0.7f, IM_COL32(cr, cg, cb, (int)(baseA * 0.70f)));
        }
    }
    dl->PopClipRect();
}

using kfc::SpringToward;   // killfeed_custom_pure.h: substepped, stable at any speed / frame time

// ==== event half (game thread) =================================================================
static void PlayerName(int idx, char* out, size_t n)
{
    out[0] = 0;
    if (idx < 1 || !g_engine) return;
    alignas(8) unsigned char pi[0x200] = {};   // TF2 player_info_t, name[32] @0 (h_GetPlayerInfo: custom names in)
    if (VCall<bool>(g_engine, 8, idx, pi))
        snprintf(out, n, "%.32s", reinterpret_cast<const char*>(pi));
}

static int PlayerTeam(int idx)
{
    if (idx < 1 || g_offTeamNum <= 0) return 0;
    void* ent = GetClientEntity(idx);
    return ent ? *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(ent) + g_offTeamNum) : 0;
}

// fpsoverlay names.cpp "custom killfeed push", widened to every player's kill. misc > "only your
// killfeed" = fpsoverlay behaviour (rows you are in only). Runs before killfeed.cpp's filter, so it
// checks that flag itself.
static bool Collect(void* ev, KillEntry& e)
{
    const char* name = IGameEventVtbl::GetName(ev);
    if (!name || strcmp(name, "player_death") != 0) return false;
    // no local gate (TF2's feed has none): SourceTV demo = no local player; -1 matches nobody below
    const int local = GetLocalPlayerIndex();

    const int att = GetPlayerForUserID(IGameEventVtbl::GetInt(ev, "attacker", 0));
    const int vic = GetPlayerForUserID(IGameEventVtbl::GetInt(ev, "userid", 0));
    if (vic < 1) return false;
    const int ast = GetPlayerForUserID(IGameEventVtbl::GetInt(ev, "assister", 0));
    if (g_selfKillfeedOnly && att != local && vic != local && ast != local) return false;

    // TF2 ShouldShowDeathNotice (killfeed_csgo.cpp has the same): a dead ringer feign is hidden from the
    // spy and the spy's team (the enemy must see it), a silent kill from the victim's team
    const int vicTeam   = PlayerTeam(vic);
    const int localTeam = PlayerTeam(local);
    const int flags     = IGameEventVtbl::GetInt(ev, "death_flags", 0);
    if ((flags & 0x0020) && (vic == local || vicTeam == localTeam)) return false;
    if (IGameEventVtbl::GetInt(ev, "silent_kill", 0) && vicTeam == localTeam && vic != local) return false;

    char icon[96];
    kfc::PickIcon(IGameEventVtbl::GetString(ev, "weapon", ""), IGameEventVtbl::GetInt(ev, "customkill", 0),
                  g_kfPlainWeaponIcons, icon, sizeof(icon));

    // names through h_GetPlayerInfo (custom / alias / streamer names applied); you = "me" if unreadable
    auto nameOf = [local](int idx, char* out, size_t n) {
        PlayerName(idx, out, n);
        if (!out[0]) strcpy_s(out, n, idx == local ? "me" : "?");
    };

    memset(&e, 0, sizeof(e));
    nameOf(vic, e.victimName, sizeof(e.victimName));
    if (att > 0) nameOf(att, e.attackerName, sizeof(e.attackerName));   // world / fall: no attacker name
    e.localIsAttacker = att == local && vic != local;
    e.attackerTeam    = att > 0 ? PlayerTeam(att) : 0;
    e.victimTeam      = vicTeam;
    e.icon            = kfc::Resolve(icon, g_kfConsistentIcons);

    float initSlide;
    if      (g_kfSlideDir == 1) initSlide = -400.f;
    else if (g_kfSlideDir == 2) initSlide =  400.f;
    else                        initSlide = (g_kfOrigin == 0) ? -400.f : 400.f;
    e.birthTime   = -1.0;
    e.slidePos    = g_kfSlideIn ? initSlide : 0.f;
    e.slideOutDir = (initSlide < 0.f) ? -1 : 1;
    e.alpha       = g_kfFadeIn ? 0.f : 1.f;
    e.renderY     = -9999.f;
    e.active      = true;
    DebugLog("KFC: att='%s' vic='%s' icon='%s' sheet=%d", e.attackerName, e.victimName, icon, e.icon.sheet);
    return true;
}

static bool CollectSafe(void* ev, KillEntry& e)
{
    __try { return Collect(ev, e); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void KillfeedCustom_OnEvent(void* pEvent)
{
    if (!pEvent || !g_customKillfeedEnable || g_eject) return;
    KillEntry e;
    if (CollectSafe(pEvent, e)) s_pushQueue.push(e);   // full queue drops the row (8 kills in one frame)
}

// ==== font (fonts tab > custom killfeed) ========================================================
void KillfeedCustom_BuildFont()
{
    s_fontApplied = KfFontSig();
    s_font = nullptr;
    s_fontLook = 0;
    if (!g_customKillfeedEnable) return;

    const float px = (float)std::clamp(g_kfFontSize > 0 ? g_kfFontSize : kKfFontDefSize, 6, 100);
    const int flags = FontFlagsNorm(g_kfFontFlags);
    const std::string path = Fonts_FindPath(g_kfFontName);
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES && HudFonts_TestBuild(path, px, flags))
    {
        ImFontAtlas* atlas = ImGui::GetIO().Fonts;
        ImFontConfig c;
        Fonts_ApplyFlags(c, flags, path, px);
        s_font = atlas->AddFontFromFileTTF(path.c_str(), px, &c, atlas->GetGlyphRangesCyrillic());   // latin + cyrillic names
        if (s_font) s_fontLook = FontTextLook(flags);
    }
    else
        DebugLog("killfeed: font '%s' unusable (%s) -- default face", g_kfFontName, path.c_str());
}

bool KillfeedCustom_FontDue() { return s_fontSettle.Due(KfFontSig(), s_fontApplied, GetTickCount64()); }

void KillfeedCustom_ResetFont()
{
    strcpy_s(g_kfFontName, kKfFontDefName);
    g_kfFontSize  = 0;
    g_kfFontFlags = 0;
}

void KillfeedCustom_Restore() { HoldNotice(false); }

// ==== draw half (render thread) =================================================================
void RenderKillfeedCustom()
{
    KillEntry pending;
    if (!g_customKillfeedEnable || g_eject)
    {
        HoldNotice(false);
        while (s_pushQueue.pop(pending)) {}   // no stale rows on the next enable
        s_entries.clear();
        return;
    }

    // sheets: decode + upload up front (one hitch at enable, not at the first kill); cheap once cached
    for (int i = 0; i < (g_kfConsistentIcons ? 6 : 3); ++i) { float w, h; SheetTex(i, w, h); }

    AnimClock_Tick();
    const double now = s_animTime;   // game time (animclock.h)
    const int maxEntries = std::clamp(g_kfMaxEntries, 1, k_kfBufSize);
    while (s_pushQueue.pop(pending))
    {
        pending.birthTime = now;
        while (!s_entries.empty() && (int)s_entries.size() >= maxEntries) s_entries.pop_front();
        s_entries.push_back(pending);
    }
    // max entries lowered with rows up: oldest go now (fpsoverlay left them un-animated until the next kill)
    while ((int)s_entries.size() > maxEntries) s_entries.pop_front();

    const bool inGame = IsInGame();
    HoldNotice(inGame);
    if (!inGame) return;

    const float dt = s_animDt;
    const float screenW = ImGui::GetIO().DisplaySize.x;

    ImFont* font = s_font ? s_font : ImGui::GetIO().FontDefault;
    if (!font) font = ImGui::GetFont();
    const float fontSize = font->FontSize;
    const bool textShadow  = g_kfTextDropShadow || (s_fontLook & (1 << FF_DROPSHADOW));
    const bool textOutline = g_kfTextOutline    || (s_fontLook & (1 << FF_OUTLINE));

    const float iconH   = g_kfUseIcons ? (32.f * g_kfIconScale) : 0.f;
    const float iconPad = g_kfUseIcons ? 6.f : 0.f;
    const float padX    = g_kfPadX;
    const float padY    = 5.f;
    const float rowH    = (g_kfMinHeight > 0.f ? g_kfMinHeight : std::max(iconH, fontSize)) + padY * 2.f;

    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // active rows in display order: newest first, or oldest first with grow down
    int order[k_kfBufSize]; int orderCount = 0;
    for (int i = 0; i < (int)s_entries.size() && orderCount < k_kfBufSize; ++i)
        if (s_entries[i].active) order[orderCount++] = i;
    std::stable_sort(order, order + orderCount, [](int a, int b) {
        return g_kfGrowDown ? s_entries[a].birthTime < s_entries[b].birthTime
                            : s_entries[a].birthTime > s_entries[b].birthTime;
    });
    const int displayCount = std::min(orderCount, maxEntries);

    // widths: padX | attacker | iconPad | icon | iconPad | victim | padX. Name live: your name in
    // a row you won cycles by the row's age.
    float       entryWidths[k_kfBufSize] = {};
    const char* aNames[k_kfBufSize]      = {};
    float       aWidths[k_kfBufSize]     = {};
    for (int d = 0; d < displayCount; ++d)
    {
        const KillEntry& e = s_entries[order[d]];
        const char* aName = e.attackerName;
        const int cycleCount = std::clamp(g_nameList.count, 0, n_names::kMaxNames);
        if (g_kfNameLive && e.localIsAttacker && g_enableNameCycle && cycleCount > 0 && g_nameInterval > 0.f)
        {
            const int ci = (int)((now - e.birthTime) / (double)g_nameInterval) % cycleCount;
            if (g_nameList.text[ci][0]) aName = g_nameList.text[ci];
        }
        aNames[d]  = aName;
        aWidths[d] = font->CalcTextSizeA(fontSize, FLT_MAX, 0.f, aName).x;
        const float vW = font->CalcTextSizeA(fontSize, FLT_MAX, 0.f, e.victimName).x;
        const float iW = g_kfUseIcons ? kfc::IconWidth(e.icon, iconH) : 0.f;
        entryWidths[d] = padX + aWidths[d] + iconPad + iW + iconPad + vW + padX;
    }

    auto baseX = [&](float w) -> float {
        if (g_kfOrigin == 0) return g_kfOffsetX;
        if (g_kfOrigin == 1) return screenW - g_kfOffsetX - w;
        return screenW * 0.5f + g_kfOffsetX - w * 0.5f;
    };

    float targetY[k_kfBufSize] = {};
    for (int d = 0; d < displayCount; ++d) targetY[d] = g_kfOffsetY + d * (rowH + g_kfEntryPadY);

    const ImDrawFlags kfCF = CornerFlagsToImDraw(g_kfBgCornerFlags);
    auto teamCol = [&](int team, float alpha) -> ImU32 {
        const float* c = team == 2 ? g_kfRedColor : team == 3 ? g_kfBluColor : g_kfTextColor;
        return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], c[3] * alpha));
    };

    for (int d = 0; d < displayCount; ++d)
    {
        KillEntry& e = s_entries[order[d]];
        if (!e.active) continue;

        // ---- animate ----
        if (now - e.birthTime >= (double)g_deathNoticeTime)
        {
            bool any = false;
            if (g_kfFadeOut)
            {
                e.alpha = std::max(0.f, e.alpha - dt * g_kfFadeOutSpeed);
                if (e.alpha > 0.f) any = true;
            }
            if (g_kfSlideOut)
            {
                e.slidingOut = true;
                const float outTarget = g_kfSlideOutDir == 1 ? -400.f : g_kfSlideOutDir == 2 ? 400.f : (float)e.slideOutDir * 400.f;
                SpringToward(e.slidePos, e.slideVel, outTarget, dt, g_kfSlideOutSpeed * 2.f);
                if (std::abs(e.slidePos) < 380.f) any = true;
            }
            if (!any) { e.active = false; continue; }
        }
        else if (g_kfFadeIn) e.alpha = std::min(1.f, e.alpha + dt * g_kfFadeSpeed);
        else                 e.alpha = 1.f;

        if (!e.slidingOut)
        {
            if (g_kfSlideIn) SpringToward(e.slidePos, e.slideVel, 0.f, dt, g_kfSlideSpeed * 2.f);
            else             e.slidePos = 0.f;
        }
        if (g_kfSmoothShift)
        {
            if (e.renderY < -9000.f) e.renderY = targetY[d];
            SpringToward(e.renderY, e.renderYVel, targetY[d], dt, g_kfSmoothShiftSpeed * 2.f);
        }
        else e.renderY = targetY[d];

        // ---- box ----
        const float alpha = e.alpha;
        const float w  = entryWidths[d];
        const float x0 = baseX(w) + e.slidePos, x1 = x0 + w;
        const float y0 = e.renderY, y1 = y0 + rowH;

        if (g_kfBoxShadow)
            DrawBoxShadow(dl, x0, y0, x1, y1, g_kfBoxShadowOffX, g_kfBoxShadowOffY, g_kfBoxShadowBlur,
                          g_kfBoxShadowColor, alpha, g_kfBgRounding, 0);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(g_kfBgColor[0], g_kfBgColor[1], g_kfBgColor[2], g_kfBgColor[3] * alpha)),
                          g_kfBgRounding, kfCF);
        if (g_kfBlobEnable)
            DrawBlobGradient(dl, x0, y0, w, rowH, g_kfBlobColor, g_kfBlobAlpha * alpha, g_kfBlobSize, g_kfBlobSpeed,
                             (float)d * 1.3f, g_kfBgRounding);
        if (g_kfOutlineLayerCount > 0)
            DrawOutlineLayers(dl, x0, y0, x1, y1, g_kfBgRounding, kfCF, alpha);
        if (g_kfPrecipEnable)
        {
            const float pc[4] = { g_kfPrecipColor[0], g_kfPrecipColor[1], g_kfPrecipColor[2], g_kfPrecipColor[3] * alpha };
            DrawPrecipitation(dl, x0, y0, w, rowH, g_kfPrecipMode, g_kfPrecipCount, g_kfPrecipSpeed, g_kfPrecipSize,
                              g_kfPrecipWind, pc, dt, d);
        }
        if (g_kfKillGlowEnable && g_kfKillGlowDuration > 0.f)
        {
            const double age = now - e.birthTime;
            const float glowA = age < (double)g_kfKillGlowDuration ? (1.f - (float)(age / g_kfKillGlowDuration)) * alpha : 0.f;
            if (glowA > 0.01f)
            {
                const int kN = 10;
                const float stepPx = std::max(1.f, g_kfKillGlowSpread) / (float)kN;
                const int R = (int)(g_kfKillGlowColor[0] * 255), G = (int)(g_kfKillGlowColor[1] * 255), B = (int)(g_kfKillGlowColor[2] * 255);
                for (int ri = kN - 1; ri >= 0; --ri)
                {
                    const float expand = (ri + 0.5f) * stepPx;
                    const int ai = (int)((1.f - (float)ri / (float)(kN - 1)) * glowA * g_kfKillGlowColor[3] * 200.f);
                    if (ai <= 0) continue;
                    dl->AddRect(ImVec2(x0 - expand, y0 - expand), ImVec2(x1 + expand, y1 + expand), IM_COL32(R, G, B, ai),
                                g_kfBgRounding + expand, kfCF, stepPx + 1.f);
                }
            }
        }

        // ---- text: outline, shadow, base ----
        const float textY = y0 + padY + (rowH - padY * 2.f - fontSize) * 0.5f;
        auto drawText = [&](float tx, float ty, ImU32 col, const char* str) {
            if (textOutline)
            {
                const float ot = g_kfTextOutlineThickness;
                const ImU32 oc = ImGui::ColorConvertFloat4ToU32(ImVec4(g_kfTextOutlineColor[0], g_kfTextOutlineColor[1],
                                                                       g_kfTextOutlineColor[2], g_kfTextOutlineColor[3] * alpha));
                static const float kDirs[8][2] = { {-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1} };
                for (const auto& o : kDirs) dl->AddText(font, fontSize, ImVec2(tx + o[0] * ot, ty + o[1] * ot), oc, str);
            }
            if (textShadow)
            {
                const float ox = g_kfTextDropShadowOffX, oy = g_kfTextDropShadowOffY;
                const float* sc = g_kfTextDropShadowColor;
                if (g_kfTextDropShadowBlur)
                {
                    const ImU32 c = ImGui::ColorConvertFloat4ToU32(ImVec4(sc[0], sc[1], sc[2], sc[3] * alpha * 0.35f));
                    for (int by = -1; by <= 1; ++by)
                        for (int bx = -1; bx <= 1; ++bx)
                            dl->AddText(font, fontSize, ImVec2(tx + ox + bx, ty + oy + by), c, str);
                }
                else
                    dl->AddText(font, fontSize, ImVec2(tx + ox, ty + oy),
                                ImGui::ColorConvertFloat4ToU32(ImVec4(sc[0], sc[1], sc[2], sc[3] * alpha)), str);
            }
            dl->AddText(font, fontSize, ImVec2(tx, ty), col, str);
        };

        float curX = x0 + padX;
        drawText(curX, textY, teamCol(e.attackerTeam, alpha), aNames[d]);
        curX += aWidths[d] + iconPad;

        // ---- icon ----
        if (g_kfUseIcons)
        {
            float sw = 0.f, sh = 0.f;
            const ImTextureID tex = (e.icon.sheet >= 0 && e.icon.h > 0) ? SheetTex(e.icon.sheet, sw, sh) : (ImTextureID)0;
            const float iw = kfc::IconWidth(e.icon, iconH);
            if (tex)
            {
                float uv[4];
                kfc::IconUV(e.icon, iconH, sw, sh, uv);
                const float iy0 = y0 + padY + (rowH - padY * 2.f - iconH) * 0.5f;
                dl->AddImage(tex, ImVec2(curX, iy0), ImVec2(curX + iw, iy0 + iconH), ImVec2(uv[0], uv[1]), ImVec2(uv[2], uv[3]),
                             ImGui::ColorConvertFloat4ToU32(ImVec4(g_kfIconColor[0], g_kfIconColor[1], g_kfIconColor[2], g_kfIconColor[3] * alpha)));
            }
            curX += iw;   // no texture: keep the gap so the victim name does not jump when it uploads
        }
        curX += iconPad;

        drawText(curX, textY, teamCol(e.victimTeam, alpha), e.victimName);
    }

    for (auto it = s_entries.begin(); it != s_entries.end();)
        it = it->active ? it + 1 : s_entries.erase(it);
}
