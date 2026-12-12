#pragma once
// botox csgo hacks/movement/surf_corner_cmd.h: steer key's corners + sized slide, ps + tb. probe( first, second ) = engine proof from START
// ( true = the cmd pins, then `second` too when given; the predicted player left in place ).
// NOT botox: ride ends are surf_end.h's ( outside + inside corners, a landing only with its turn proven, dead ends stopped at ). Included by pixelsurf.inl, first user in the movement.cpp TU.
// TF2: no ladders, no duck crop in air. csgo reads the lip height off the move helper's touch list, here it is the pin's own clip traced.
#include "surf_end.h"
#include "surf_steer.h"

static float AsSurfaceFriction(void* pLocal);   // airstuck.inl
namespace tbx { static float HullPlaneDist(const GameTrace_t& tr, const Vec3& mins, const Vec3& maxs); }   // texturebug.inl

namespace surf_steer
{
static exit_face s_exit{};
static int   s_exitCmd = -1, s_exitTicks = 0;
static float s_lipZ    = 0.f;
static int   s_lipCmd  = -1;
static bool  s_starved = false;   // a probe ran out of sims: its "no" is no verdict

// Lips are brush tops. A prop wall on one shares its plane but reads a hair off and hid the corner ( csgo nuke trim ): world + brush
// entities only
struct TraceFilterLip : TraceFilterWorldProps
{
    static bool __fastcall sHit(TraceFilterWorldProps* self, void* pEnt, int mask)
    {
        if (g_offSolidType <= 0 || !TraceFilterWorldProps::sShouldHit(self, pEnt, mask)) return false;
        __try {
            const unsigned* h = VCall<unsigned*>(pEnt, 2);   // GetRefEHandle. serial 1 << 15 = static prop, no entity behind it
            return h && (*h >> 16) != (1u << 15) && EntB(pEnt, g_offSolidType) == 1;   // SOLID_BSP
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    void Init(void* skip)
    {
        Setup(skip);
        static void* vt[2] = { (void*)&sHit, (void*)&TraceFilterWorldProps::sTraceType };
        vfptr = vt;
    }
};

struct lip_trace_t
{
    TraceFilterLip fil{};
    Vec3  mins, maxs;
    float z;   // just under the feet
    lip_trace_t(void* pLocal, const Vec3& org) : mins(EntV3(pLocal, g_offMins)), maxs(EntV3(pLocal, g_offMaxs)), z(org.z + mins.z - .125f) { fil.Init(pLocal); }
    bool operator()(float x, float y, float ex, float ey, float nx, float ny, float& plane)
    {
        const Vec3 zero(0.f, 0.f, 0.f);
        GameTrace_t hit{};
        TraceHull(Vec3(x, y, z), Vec3(ex, ey, z), zero, zero, MASK_PLAYERSOLID, &fil, &hit);
        if (hit.startsolid || hit.allsolid || hit.fraction >= 1.f || hit.plane.normal.x != nx || hit.plane.normal.y != ny)
            return false;
        plane = tbx::HullPlaneDist(hit, zero, zero);
        return true;
    }
};

// world wish -> the cmd, movement keys off
static void SetWish(UserCmd_t& c, const float x, const float y)
{
    const float r = DEG2RADF(c.viewangles.y);
    c.forwardmove = x * cosf(r) + y * sinf(r);
    c.sidemove    = x * sinf(r) - y * cosf(r);
    c.buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT);
}

// feet over the lip, 0 .. 1/32: the smallest press that crosses the riding face always clips on the lip's top ( surfcorner_test ).
// half way round a corner only last cmd's read knows it
static float LipRise(lip_trace_t& lip, const Vec3& org, const Vec3& vel, const float fall, const int cn)
{
    // TF2 since ~2026-12 ( dll of 12-11 ), sv_wallbug 0: a pin with no wall clip ends 1/32 higher ( edgesurf.inl header )
    const auto on_lip = [](const float r) { return r >= 0.f && r <= 2.f * k_skin + 2e-3f; };
    exit_face f{};
    if (riding_face(org.x, org.y, vel.x, vel.y, lip.maxs.x, lip, f)) {
        const float g = (org.x * f.nx + org.y * f.ny - f.plane) * 1.05f;
        GameTrace_t tr{};
        TraceHull(org, Vec3(org.x - f.nx * g, org.y - f.ny * g, org.z - fall * TickInterval()), lip.mins, lip.maxs, MASK_PLAYERSOLID, &lip.fil, &tr);
        if (!tr.startsolid && tr.fraction < 1.f && tr.plane.normal.z > .999f) {
            const float top = tbx::HullPlaneDist(tr, lip.mins, lip.maxs);
            if (on_lip(org.z - top)) {
                s_lipZ   = top;
                s_lipCmd = cn;
                return org.z - top;
            }
        }
    }
    if ((s_lipCmd == cn - 1 || s_lipCmd == cn) && on_lip(org.z - s_lipZ)) {
        s_lipCmd = cn;
        return org.z - s_lipZ;
    }
    return k_skin;
}

// slide_yaw set = no corner: ride the face with a sized press, along that yaw ( gain = speed up, else coast )
template <class Probe>
static bool CornerCmd(void* pLocal, UserCmd_t& out, const Vec3& org, const Vec3& vel, const float accel, const float wish, const float crop,
                      Probe probe, const float* slide_yaw = nullptr, const bool gain = false)
{
    lip_trace_t lip(pLocal, org);
    const auto trace = [&](float x, float y, float ex, float ey, float nx, float ny, float& plane) { return lip(x, y, ex, ey, nx, ny, plane); };
    const auto wished = [&](float x, float y) {
        UserCmd_t c = out;
        SetWish(c, x, y);
        return c;
    };
    const auto try_press = [&](float x, float y, float, float) {
        const UserCmd_t trial = wished(x, y);
        if (!probe(trial, nullptr))
            return false;
        out = trial;
        return true;
    };
    const int   cn   = out.command_number;
    const float dt   = TickInterval();
    const float fall = -2.f * TargetPredictZVel();
    const corner_move move{ dt, accel, wish, crop, LipRise(lip, org, vel, fall, cn), fall };
    const float radius = lip.maxs.x;
    /* the face under you, along your travel ( an axial ride ) */
    const bool  ay = fabsf(vel.y) > fabsf(vel.x);
    const float tx = ay ? 0.f : copysignf(1.f, vel.x), ty = ay ? copysignf(1.f, vel.y) : 0.f;
    exit_face face{};
    const bool on = face_under(org.x, org.y, tx, ty, radius, trace, face);
    if (slide_yaw) {
        const float r = DEG2RADF(*slide_yaw);
        if (!on && !riding_face(org.x, org.y, cosf(r), sinf(r), radius, trace, face))
            return false;
        if (on && cosf(r) * tx + sinf(r) * ty < -.26f) {
            face.tx = -tx;
            face.ty = -ty;
        }
        return follow_face(face, org.x, org.y, vel.x, vel.y, move, gain, try_press);
    }
    if (cn == s_exitCmd + 1 && s_exitTicks > 0 && follow_face(s_exit, org.x, org.y, vel.x, vel.y, move, true, try_press)) {
        --s_exitTicks;
        s_exitCmd = cn;
        return true;
    }
    if (!on)
        return false;
    /* keys back along the face ( 75 deg off it or more. straight off it = still held from before a corner: keep going ) */
    const float vel_yaw = RAD2DEGF(atan2f(vel.y, vel.x));
    const bool  keys    = s_rawFwd != 0.f || s_rawSide != 0.f;
    const float key_yaw = keys ? steer_yaw(out.viewangles.y + RAD2DEGF(atan2f(-s_rawSide, s_rawFwd)), RAD2DEGF(atan2f(-face.ny, -face.nx)), vel_yaw) : vel_yaw;
    const bool turn_back = progress(key_yaw, vel.x, vel.y) < -.26f * vel.Length2D();

    const auto wall = [&](float wx, float wy, float dist, float& plane) {
        TraceFilterWorldProps fil;
        fil.Setup(pLocal);
        GameTrace_t tr{};
        TraceHull(org, Vec3(org.x + wx * dist, org.y + wy * dist, org.z), lip.mins, lip.maxs, MASK_PLAYERSOLID, &fil, &tr);
        if (tr.startsolid || tr.fraction >= 1.f)
            return 0;
        if (tr.plane.normal.x == -wx && tr.plane.normal.y == -wy) {
            plane = -tbx::HullPlaneDist(tr, lip.mins, lip.maxs) - radius;
            return 1;
        }
        plane = tr.endpos.x * wx + tr.endpos.y * wy;
        return 2;
    };
    static end_memory s_ends{};
    const int ends0 = s_ends.next;
    s_starved = false;
    end_press press{};
    exit_face next{};
    const end_act act = ride_end({ org.x, org.y, vel.x, vel.y }, radius, move, s_ends, cn, turn_back, trace, wall,
        [&](const end_press& a, const end_press* b, end_state& e) {
            const UserCmd_t first = wished(a.x, a.y), second = b ? wished(b->x, b->y) : first;
            if (!probe(first, b ? &second : nullptr))
                return false;
            const Vec3 eo = EntV3(pLocal, g_offOrigin), ev = EntV3(pLocal, g_offVelocity);
            e = { eo.x, eo.y, ev.x, ev.y };
            return true;
        }, press, next);
    /* out of sims = no verdict on that end */
    if (s_starved && s_ends.next != ends0) {
        s_ends.next = ends0;
        s_ends.dead[ends0 & 3].cmd = -1 << 30;
    }
    static end_act s_last = end_none;
    if (g_debugLogEnable && (act != s_last || act == end_land || act == end_turn))
        DebugLog("CORNER: %s org=%.6f,%.6f,%.6f vel=%.2f,%.2f rise=%.5f%s dead=%d%s", k_end_names[act], org.x, org.y, org.z, vel.x, vel.y, move.rise,
                 s_lipCmd == cn ? "" : " guess", s_ends.next, s_starved ? " starved" : "");
    s_last = act;
    if (act == end_none)
        return false;
    out = wished(press.x, press.y);
    if (act == end_turn) {
        s_exit      = next;
        s_exitCmd   = cn;
        s_exitTicks = 3;
    }
    return true;
}
} // namespace surf_steer
