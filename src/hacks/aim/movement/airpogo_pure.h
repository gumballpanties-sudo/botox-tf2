#pragma once
// Demo air pogo, pure half. No engine types: autopogo.cpp feeds it our predicted flight (q[k] = us
// after cmd N + k: its movement done, its PostThink not yet) and its stickies' predicted paths, and
// turns the answers into buttons + angles. tests/airpogo_test.cpp flies whole chains with it.
//
// Why a sticky can ride with you: it leaves at fwd*S + up*200, S = 900..2400 by charge, and does NOT
// get your velocity (tf_weaponbase_gun.cpp:687). Gravity pulls it and you the same, so relative to you
// it flies a straight line at (its launch velocity - yours). Launch it AT your velocity, leaned a bit
// toward the spot it should blow at, and it rides along, arms 0.8 s later right where the push you
// want comes from, and the det throws you back up. A launch is at least |(900, 200)| = 922 u/s, so you
// need about that much speed: every det steers you back to kHoldSpeed along your heading + kUpVz up,
// which keeps it.
//
// The loop, one sticky out while the next one charges:
//   BestDet     the armed tick whose summed push leaves you closest to Want()
//   PressNow    start the next charge so it's ready when that det's push shows in our prediction
//               (launched before the det it would fly off at the push's speed)
//   ReleaseNow  let go when one more charge tick can't bring the speed closer to the plan's
//   PlanRelease the det tick T, the spot (SpotFor: where a sticky must blow for the push you want)
//               and the launch velocity that puts it there
// Det order inside one cmd (tf_weapon_pipebomblauncher.cpp:156): BaseClass::ItemPostFrame runs
// SecondaryAttack -> DetonateRemotePipebombs first, which skips unarmed stickies (:551), then the
// IN_ATTACK release launches. A det never takes the sticky still arming.
#include "../../movement/goomba_pure.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace apg
{
using gmb::V;
using gmb::Body;

// ponytail: feel knobs, tune from debug.log (`POGO: det ... -> v` vs `want`)
// horizontal speed each det steers back to. A narrow band (airpogo_test sweeps 980..1200):
//  floor ~930: the spot sits ~110u under the muzzle, so the launch = your velocity + ~180 u/s down,
//   and right after a det (vz +360) that must stay over the 922 a sticky leaves with at least;
//  ceiling ~1050: faster = a longer charge (S - 900) / 5.7 cmds after the 0.6 s refire = a longer
//   cycle = a bigger push = a closer spot = a step off tilts it more -> speed spirals up past 1100.
inline constexpr float kHoldSpeed = 1000.f;
inline constexpr float kUpVz = 360.f;       // vz each det leaves you with (~altitude neutral at the 57-tick cycle)
inline constexpr float kMinPush = 150.f;    // up push below this = not a pogo
inline constexpr int   kSlack = 2;          // earliest planned det = arm + this (arm rounding, clock)
inline constexpr int   kWin = 32;           // latest planned det = arm + this
// spot's nearest hull point stays this far inside the 146 reach. Far = a sticky a few u off barely
// tilts the push; past the edge = no push at all. 110..125 test about the same
inline constexpr float kReach = 125.f;
inline constexpr float kMaxMiss = 20.f;     // can't match the speed closer than this by the det = no shot
// physics steps a sticky has made when the det cmd runs = ticks since its release - lag. Psilent
// chokes the release cmd, so the server runs it in the same frame as the next one; VPhysics steps
// after the frame's usercmds (CPhysicsHook::FrameUpdatePostEntityThink): 1 step short. Anti-cheat
// compatibility holds the cmd after it too (bs_math.h:467): 2. A plan off by one = every sticky 16u
// off its spot = 0/40 chains up (airpogo_test lag runs), so World::lag is learned from Observe.
inline constexpr int   kStepLag = 1;

struct World
{
    float g = 800.f, dt = 0.015f;
    int   arm = 54;             // ticks release -> a det blows it (tf_grenadelauncher_livetime 0.8 x sticky_arm_time)
    float dmg = 120.f;          // launcher's unhooked script damage (gmb::SelfStickyPush)
    float range = 1.f;          // mult_projectile_range
    float chargeTime = 4.f;     // stickybomb_charge_rate: seconds for 900 -> 2400
    int   hold = 2;             // shortest press, cmds
    V     eye = { 0.f, 0.f, 45.f };   // shoot pos - origin, crouched
    int   ackLag = 6;           // cmds from a det until its push shows in our prediction (~ping)
    float zRef = -1e9f;         // feet height the bounces' low points are held at (the chain's first det); -1e9 = none
    int   lag = kStepLag;       // steps short at the det, as Observe last measured it
};

// launch speed S after `ticks` of charge (GetProjectileSpeed, pipebomblauncher.cpp:355; x range :686)
inline float SpeedFor(int ticks, const World& w)
{
    return std::min(900.f + 1500.f * float(ticks) * w.dt / w.chargeTime, 2400.f) * w.range;
}
// press length that reaches S
inline int ChargeFor(float S, const World& w)
{
    return std::max(gmb::StickyChargeTicks(S / w.range, w.chargeTime, w.dt), w.hold);
}
// |launch velocity| of a speed-S sticky: fwd*S + up*200
inline float LaunchLen(float S) { return sqrtf(S * S + 40000.f); }

inline V Heading(const Body& b, V fwd)
{
    const float h = sqrtf(b.vel.x * b.vel.x + b.vel.y * b.vel.y);
    return h > 50.f ? V{ b.vel.x / h, b.vel.y / h, 0.f } : fwd;
}
// the velocity each det steers you to. fwd = your view's flat forward, used while you barely move.
// Altitude hold: a det below zRef asks for more vz (0.5 u/s per u, ~half the gap back per bounce),
// above it less -- every late det / weak push would otherwise sink the chain for good.
inline constexpr float kAltGain = 0.5f;
inline V Want(const Body& b, V fwd, const World& w)
{
    const V h = Heading(b, fwd);
    float vz = kUpVz;
    if (w.zRef > -1e8f)
        vz = std::clamp(kUpVz + kAltGain * (w.zRef - b.org.z), kUpVz - 100.f, kUpVz + 240.f);
    return { h.x * kHoldSpeed, h.y * kHoldSpeed, vz };
}

// distance from s to the nearest point of b's hull (what the blast reach is measured to)
inline float HullDist(V s, const Body& b)
{
    const V np = { fminf(fmaxf(s.x, b.org.x - b.half), b.org.x + b.half),
                   fminf(fmaxf(s.y, b.org.y - b.half), b.org.y + b.half),
                   fminf(fmaxf(s.z, b.org.z), b.org.z + b.hullZ) };
    return (s - np).Len();
}

// where a sticky must blow to hand `me` the push P. The engine pushes along -(src - 10z - center)
// (gmb::BlastImpulse), so the spot sits on the ray from center + 10z away from P. Size: 1000 within
// ~50u, down to ~604 at the 146 edge, so only the direction is exact: walk out to the farthest spot
// whose push is still >= |P| (farther = a sticky a few units off still pushes the same way).
// got = the push it really gives: |got| > |P| when you want less than the edge gives.
inline V SpotFor(const Body& me, V P, float dmg, V& got)
{
    const bool ducked = me.hullZ < 70.f;
    const V base = me.org + V{ 0.f, 0.f, me.hullZ * 0.5f + 10.f };
    const float len = P.Len();
    const V d = len > 1e-3f ? P * (-1.f / len) : V{ 0.f, 0.f, -1.f };
    const float want = std::min(len, 999.f);   // the 1000 cap: the farthest spot that still hits it
    auto At = [&](float L) { return base + d * L; };
    auto Force = [&](float L) { return gmb::SelfStickyPush(At(L), me, dmg, ducked).Len(); };

    float lo = 0.f, hi = 400.f;    // reach grows along a ray out of the hull: farthest L inside kReach
    for (int i = 0; i < 30; ++i)
    {
        const float m = 0.5f * (lo + hi);
        (HullDist(At(m), me) <= kReach ? lo : hi) = m;
    }
    float L = lo;
    if (Force(L) < want)
    {
        float a = 0.5f, b = L;     // push never grows with L (the dip near center is under the cap)
        for (int i = 0; i < 30; ++i)
        {
            const float m = 0.5f * (a + b);
            (Force(m) >= want ? a : b) = m;
        }
        L = a;
    }
    got = gmb::SelfStickyPush(At(L), me, dmg, ducked);
    return At(L);
}

// launch velocity that has a sticky at `to` after `steps` physics steps from `from`. Gravity is in
// it; the drag isn't (autopogo.cpp scales by its measured drag, the release sims fix the rest).
inline V NeedVel(V from, V to, int steps, const World& w)
{
    const float t = float(steps) * w.dt;
    return { (to.x - from.x) / t, (to.y - from.y) / t, (to.z - from.z) / t + 0.5f * w.g * t };
}

struct Plan
{
    int   r = 0, T = 0, charge = 0;   // leaves the cmd q[r], det cmd q[r + T], press length
    float S = 0.f, miss = 1e9f, cost = 1e9f;
    V     spot, u, push, want;        // u = launch velocity wanted (drag in), push = what the spot gives
    bool  floor = false;              // PlanFloor: it sticks to the floor ahead instead of riding along
};

// a sticky leaving in cmd q[r]'s PostThink. Sfix > 0 = the charge we already hold (only the aim is
// free), else pick it. T over [arm + kSlack, arm + kWin], before touchdown:
//   miss  = how far the speed we can't match carries it off the spot by the det, u
//   steer = the push we want but a sticky can't give (604..1000, only away from itself), u/s / 5
//   + 1 u per tick waited (a later det = falling longer; a few u of miss beats that)
inline bool PlanRelease(const Body* q, int nq, int touch, int r, V fwd, const World& w, float Sfix, float drag, Plan& out)
{
    out = {};
    if (r < 0 || r >= nq)
        return false;
    const float sMin = SpeedFor(w.hold, w), sMax = 2400.f * w.range;
    const V from = q[r].org + w.eye;
    for (int T = w.arm + kSlack; T <= w.arm + kWin; ++T)
    {
        const int k = r + T;
        if (k >= nq || (touch >= 0 && k >= touch))
            break;
        const Body& b = q[k];
        const V want = Want(b, fwd, w) - b.vel;
        V got;
        const V spot = SpotFor(b, want, w.dmg, got);
        if (got.z < kMinPush)
            continue;
        const int steps = T - w.lag;
        const V u = NeedVel(from, spot, steps, w) * (1.f + drag);
        const float l = u.Len();
        const float Sneed = l > 200.f ? sqrtf(l * l - 40000.f) : 0.f;
        const float S = Sfix > 0.f ? Sfix : std::clamp(Sneed, sMin, sMax);
        float p, y;
        if (!gmb::StickyAnglesFor(u, S, p, y))
            continue;
        const float miss = fabsf(LaunchLen(S) - l) * float(steps) * w.dt;
        const float cost = miss + 0.2f * (want - got).Len() + float(T - w.arm - kSlack);
        if (cost < out.cost)
            out = { r, T, ChargeFor(S, w), S, miss, cost, spot, u, got, want };
    }
    return out.T > 0 && out.miss <= kMaxMiss;
}

// press this cmd? detK = the out sticky's planned det (q already carries its push from there), -1 =
// none out. The next one should leave at the earliest cmd r (from the one after that det, or from
// now + the shortest press) whose plan works and whose charge fits in the r cmds before it; press
// when that charge is exactly r (a press a cmd early = a cmd of overcharge = a later, lower det).
// Fast you = long charge, so r can be 50+ cmds out: walk by 4, then back to the exact cmd.
// r0 with a longer charge than r0 = already late: press now.
// rMin = earliest cmd it may leave (ReleaseNow's rule): the one after the det, + w.ackLag when the
// det's push is only a guess (Trusted).
// 1 = press, 0 = wait, -1 = no shot before you land.
// Charged for kUnder less than the plan: the plan's speed rests on the det's push, a guess until the
// det. Short = ReleaseNow tops it up a few cmds later; long can't be undone (charge only grows) and a
// too-fast sticky drifts ahead = a backward push = the next one too fast too.
inline constexpr float kUnder = 50.f;
inline int PressNow(const Body* q, int nq, int touch, int detK, int rMin, V fwd, const World& w, float drag, Plan& out)
{
    const int r0 = std::max(rMin, w.hold);
    auto Fits = [&](int r)
    {
        if (!PlanRelease(q, nq, touch, r, fwd, w, 0.f, drag, out))
            return false;
        out.charge = ChargeFor(std::max(out.S - kUnder * w.range, SpeedFor(w.hold, w)), w);
        return out.charge <= r || (detK >= 0 && r == r0);
    };
    for (int r = r0; r < nq && (touch < 0 || r < touch); r += 4)
    {
        if (!Fits(r))
            continue;
        for (int e = std::max(r - 3, r0); e < r; ++e)
            if (Fits(e))
                return out.charge >= e ? 1 : 0;
        Fits(r);
        return out.charge >= r ? 1 : 0;
    }
    return -1;
}

// release this cmd? cc = charge ticks held so far (>= w.hold). Never with a det still to come
// (detK >= 0), nor while a det's push is an untrusted guess the prediction doesn't show yet
// (bGuess): the sticky must match the velocity you really leave the det with. Aimed off a guess, the
// guess's error (10u of sticky off at the ~150u lever = ~60 u/s) rides along with it for 0.85 s,
// comes back as a ~3x worse push, and the chain dies inside 3 dets (airpogo_test noise runs before
// Observe). A det of only Observe'd stickies is a trusted guess. Then: now vs next cmd.
inline bool ReleaseNow(const Body* q, int nq, int touch, int cc, int detK, bool bGuess, V fwd, const World& w, float drag, Plan& now)
{
    if (detK >= 0 || bGuess)
        return false;
    Plan next;
    const bool bNow = PlanRelease(q, nq, touch, 0, fwd, w, SpeedFor(cc, w), drag, now);
    const bool bNext = PlanRelease(q, nq, touch, 1, fwd, w, SpeedFor(cc + 1, w), drag, next);
    return bNow && (!bNext || now.cost <= next.cost);
}

// ---- floor mode: slower than a sticky can ride along with (h=280..700 off a real jump) ----
// Mid-air needs ~930 u/s of your own (a launch is >= 922 and gets none of yours): below that no
// sticky can stay near you, it's physics. What works at any speed: fire it IN FRONT of you onto the
// floor where you'll come down, and det it the cmd before you'd touch -- you bounce off it from the
// air, every bounce, and never land. Push ~1000 near the floor -> vz ~+500 -> the next touchdown is
// ~1.25 s out, past the 0.8 s arm. A plain jump (0.65 s up) is too short for the first one.
inline constexpr int   kFloorEarly = 2;    // floor det no later than this many cmds before touchdown
inline constexpr int   kFloorLead = 16;    // floor sticky leaves no earlier than arm + this before its det
inline constexpr float kFloorBack = 16.f;  // spot this far behind your feet along your heading: up + a bit on

// speed-S sticky from `from` onto the floor spot `to`: the flattest (fastest) arc. steps = flight
inline bool FloorAim(V from, V to, float S, const World& w, float& pitch, float& yaw, int& steps)
{
    const float dx = to.x - from.x, dy = to.y - from.y, d = sqrtf(dx * dx + dy * dy);
    yaw = d > 1e-3f ? atan2f(dy, dx) * 57.29578f : 0.f;
    // z where it crosses the spot's distance, minus the spot's z (> 0 = passes over). t = when
    auto Err = [&](float p, float& t)
    {
        const V u = gmb::StickyLaunchVel(S, p, yaw);
        const float uh = d > 1e-3f ? (u.x * dx + u.y * dy) / d : sqrtf(u.x * u.x + u.y * u.y);
        if (uh < 1.f)
            return -1e9f;
        t = d / uh;
        return from.z + u.z * t - 0.5f * w.g * t * t - to.z;
    };
    float best = 1e9f, lo = 0.f, hi = 0.f, t;
    for (float p = -60.f; p < 89.f; p += 1.f)   // every over -> under crossing: keep the quickest
    {
        float ta, tb;
        const float ea = Err(p, ta), eb = Err(p + 1.f, tb);
        if (ea >= 0.f && eb < 0.f && eb > -1e8f && tb < best)
            best = tb, lo = p, hi = p + 1.f;
    }
    if (best >= 1e9f)
        return false;
    for (int i = 0; i < 24; ++i)
    {
        const float m = 0.5f * (lo + hi);
        (Err(m, t) >= 0.f ? lo : hi) = m;
    }
    pitch = lo;
    Err(pitch, t);
    steps = int(ceilf(t / w.dt));
    return true;
}

// floor sticky leaving in cmd q[r]'s PostThink for the det at touch - kFloorEarly. Sfix as PlanRelease
// (free: the shortest press). It must be on the floor and armed by the det.
inline bool PlanFloor(const Body* q, int nq, int touch, int r, V fwd, const World& w, float Sfix, Plan& out)
{
    out = {};
    if (touch < 0 || touch >= nq || r < 0 || r >= nq)
        return false;
    const int D = touch - kFloorEarly, T = D - r;
    if (T < w.arm + kSlack)
        return false;
    const Body& b = q[D];
    const V h = Heading(b, fwd);
    const V spot = { b.org.x - h.x * kFloorBack, b.org.y - h.y * kFloorBack, q[touch].org.z + 2.f };
    const float S = Sfix > 0.f ? Sfix : SpeedFor(w.hold, w);
    float p, y;
    int steps;
    if (!FloorAim(q[r].org + w.eye, spot, S, w, p, y, steps) || steps + w.lag > T)
        return false;
    const V got = gmb::SelfStickyPush(spot, b, w.dmg, b.hullZ < 70.f);
    if (got.z < kMinPush)
        return false;
    out = { r, T, w.hold, S, 0.f, 0.f, spot, gmb::StickyLaunchVel(S, p, y), got, {}, true };
    return true;
}
// press for a floor sticky? leaves at rMin (or the shortest press). 1 = press, 0 = wait (you land
// far off: closer = less of your own steering to guess), -1 = no shot before you land
inline int PressFloor(const Body* q, int nq, int touch, int rMin, V fwd, const World& w, Plan& out)
{
    if (touch < 0)
        return 0;
    if (!PlanFloor(q, nq, touch, std::max(rMin, w.hold), fwd, w, 0.f, out))
        return -1;
    return out.T <= w.arm + kSlack + kFloorLead ? 1 : 0;
}
// release a floor sticky this cmd? same gate as ReleaseNow, then: does the charge we hold still land
// it in time
inline bool ReleaseFloor(const Body* q, int nq, int touch, int cc, int detK, bool bGuess, V fwd, const World& w, Plan& now)
{
    if (detK >= 0 || bGuess)
        return false;
    return PlanFloor(q, nq, touch, 0, fwd, w, SpeedFor(cc, w), now);
}

// ---- the stickies we have out ----
struct Out
{
    int R = 0;              // tickbase of the release cmd
    bool floor = false;     // a floor sticky (PlanFloor): det just before touchdown, scored on vz
    std::vector<V> path;    // path[m - 1] = after m physics steps (ProjSim, exact launch)
    int lag = kStepLag;     // World::lag when it left: the steps short its path was planned with
    int shift = 0;          // Observe: steps the server's sticky runs ahead of that
    V   off;                //          + what's left after that
    bool seen = false;
    int lastAck = 0, missed = 0;   // engine side: snapshots it wasn't in (gone = drop it)
};
// where it is when det cmd `tick` runs. false = not out yet / past the known path
inline bool SpotAt(const Out& o, int tick, V& s)
{
    const int m = tick - o.R - o.lag + o.shift;
    if (m < 1 || m > int(o.path.size()))
        return false;
    s = o.path[m - 1] + o.off;
    return true;
}
// the server's own sticky, seen: its networked origin from the snapshot that acked our cmd at
// tickbase `ackTick` (that frame ran the cmd, then VPhysics stepped once more). A step off = a
// server frame that ran our cmds bunched: ~15u along its flight, 6 degrees of push at the 150u
// lever, ~70 u/s -- enough to drop you under the 922 floor in two dets (airpogo_test jitter runs).
// Splits the miss into whole steps along its velocity + a remainder, both used until the det.
inline void Observe(Out& o, int ackTick, V obs, float dt)
{
    const int m = ackTick - o.R - o.lag + 1;             // steps the snapshot's sticky has made
    const int n = int(o.path.size());
    if (m < 2 || m > n - 4)
        return;
    const V e = obs - o.path[m - 1];
    const V vs = (o.path[m] - o.path[m - 2]) * (0.5f / dt);
    const float sp = vs.Len();
    int d = 0;
    if (sp > 100.f)
        d = std::clamp(int(lroundf((e.x * vs.x + e.y * vs.y + e.z * vs.z) / (sp * sp * dt))), -3, 3);
    o.shift = d;
    o.off = obs - o.path[std::clamp(m - 1 + d, 0, n - 1)];
    o.seen = true;
}
inline bool Armed(const Out& o, int tick, const World& w) { return tick - o.R >= w.arm; }
// World::lag = the median of the last 3 stickies' first sightings (o.lag - o.shift each): one sticky
// a frame off (cmds bunched) can't flip the plan, a real change (anti-cheat compat toggled) wins in 2
struct LagVote
{
    int v[3] = { kStepLag, kStepLag, kStepLag }, n = 0;
    void Reset(int lag) { v[0] = v[1] = v[2] = lag, n = 0; }
    void Add(int lag) { v[n++ % 3] = lag; }
    int Get() const { return std::max(std::min(v[0], v[1]), std::min(std::max(v[0], v[1]), v[2])); }
};
// a det in cmd `tick` blows only Observe'd stickies: its push guess is as good as the server's
inline bool Trusted(const Out* o, int n, int tick, const World& w)
{
    for (int i = 0; i < n; ++i)
        if (Armed(o[i], tick, w) && !o[i].seen)
            return false;
    return true;
}

// summed push of every armed sticky if the det is cmd `tick` (each blows on its own, summed: gmb)
inline V PushAt(const Out* o, int n, int tick, const Body& me, const World& w)
{
    V p;
    for (int i = 0; i < n; ++i)
    {
        V s;
        if (Armed(o[i], tick, w) && SpotAt(o[i], tick, s))
            p = p + gmb::SelfStickyPush(s, me, w.dmg, me.hullZ < 70.f);
    }
    return p;
}
// -1e9 = unusable: too weak, or still falling after it
inline float DetScore(const Body& me, V push, V fwd, const World& w)
{
    if (push.z < kMinPush || me.vel.z + push.z <= 0.f)
        return -1e9f;
    return -((me.vel + push) - Want(me, fwd, w)).Len();
}
// a floor sticky armed by cmd `tick`: that det is a floor bounce
inline bool FloorArmed(const Out* o, int n, int tick, const World& w)
{
    for (int i = 0; i < n; ++i)
        if (o[i].floor && Armed(o[i], tick, w))
            return true;
    return false;
}
// best det cmd N + k over our flight (airborne, armed, known path). Earliest wins ties. -1 = none.
// A floor bounce: no later than kFloorEarly before touchdown (a cmd late = you land first), scored on
// the vz you leave with (closer = more push, later = falling faster: the score finds the peak)
inline int BestDet(const Body* q, int nq, int touch, const Out* o, int n, int N, V fwd, const World& w, V* pPush = nullptr)
{
    int best = -1;
    float bestScore = -1e9f;
    const int end = touch >= 0 ? std::min(nq, touch) : nq;
    for (int k = 0; k < end; ++k)
    {
        const V p = PushAt(o, n, N + k, q[k], w);
        float s;
        if (FloorArmed(o, n, N + k, w))
        {
            if (touch >= 0 && k > touch - kFloorEarly)
                break;
            s = p.z < kMinPush || q[k].vel.z + p.z <= 0.f ? -1e9f : q[k].vel.z + p.z;
        }
        else
            s = DetScore(q[k], p, fwd, w);
        if (s > bestScore)
        {
            bestScore = s, best = k;
            if (pPush) *pPush = p;
        }
    }
    return best;
}

// q after a det in cmd N + k: the push lands in that cmd's PostThink, so q[k] keeps its velocity and
// every later tick carries it. k < 0 = a det already sent whose push the prediction doesn't show yet.
// ponytail: air only (walls / floor after the push not re-traced) -- the engine side re-runs its
// trace path from the pushed state instead; this is for the test world
inline void AddPush(Body* q, int nq, int k, V P, float dt)
{
    for (int j = std::max(k + 1, 0); j < nq; ++j)
    {
        q[j].vel = q[j].vel + P;
        q[j].org = q[j].org + P * (float(j - k) * dt);
    }
}
}
