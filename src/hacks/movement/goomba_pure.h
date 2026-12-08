#pragma once
// Auto goomba timing, pure (tests/goomba_test.cpp). No engine types.
//
// Why "contact right after launch" is the max boost: when a player leaves the hull they stand
// on, CGameMovement::SetGroundEntity (gamemovement.cpp:3624) adds that ground's abs velocity
// to their base velocity (z = ground vz), and CPlayerMove::CheckMovingGround
// (player_command.cpp:115) turns it into a real impulse next cmd. Landing on us sets
// base.z = our vz too (:3618). So whatever is above gets OUR vz at the contact tick. Our vz
// peaks the tick we launch (jump = 289 set, tf_gamemovement.cpp:1330) and only falls after,
// so fire so the contact lands on the first tick after the launch.

#include <cmath>
#include <initializer_list>

namespace gmb {

// height gained t seconds after leaving with vz0. Exact for the engine's half-gravity
// StartGravity/FinishGravity split: the per-tick sum telescopes to this closed form.
inline float Rise(float vz0, float g, float t) { return vz0 * t - 0.5f * g * t * t; }

// First tick k in [1, maxK] where their feet reach our head if we launch NOW.
// gap = their feet z - our head z (> 0 = still above). myVz = our vz right after the cmd:
// 289 for a jump, our current vz for a rocket / sticky (the blast lands later, the caller's
// lead covers that delay). myFalls = we are airborne after it (jumped, or already in air);
// false = standing still on the floor, no gravity on our head.
// -1 = no contact inside the window, or already touching (gap <= 0: they stand on us,
// nothing to time).
inline constexpr float kTouch = 2.f;

// our head rise k ticks after the fire cmd starts. kick = vz a blast adds at the END of the
// fire tick: a sticky goes off in the det cmd's PostThink (SecondaryAttack ->
// DetonateRemotePipebombs -> Detonate, tf_weapon_pipebomblauncher.cpp:566), which runs after
// that cmd's ProcessMovement (player_command.cpp RunCommand). So tick 1 moves on the old vz
// (the jump of a 0x806 press), every tick after on old + kick. kick 0 = one closed form.
inline float MyRise(float myVz, bool myFalls, float kick, float g, float dt, int k)
{
    const float t = dt * (float)k;
    if (kick == 0.f || k <= 1) return myFalls ? Rise(myVz, g, t) : myVz * t;
    const float first = myFalls ? Rise(myVz, g, dt) : myVz * dt;
    return first + Rise((myFalls ? myVz - g * dt : myVz) + kick, g, t - dt);
}

// our vz right after the fire tick: what a landing on us hands them (gamemovement.cpp:3622)
inline float LaunchVz(float myVz, bool myFalls, float kick, float g, float dt)
{
    return (myFalls ? myVz - g * dt : myVz) + kick;
}

// our start for the fire cmd. A press with IN_JUMP off the floor = 289 set (tf_gamemovement.cpp:1330),
// EXCEPT while FL_DUCKING: CheckJumpButton refuses a floor jump outright (:1221, non-scout), so a
// crouched sticky det leaves on its kick alone and a crouched plain jump does nothing. No jump
// press (rocket: the ARJ ctap goes later) = head waits on the floor. In the air: the arc we have.
struct Launch { float vz0 = 0.f; bool falls = false, jumps = false; };
inline Launch MyLaunch(bool onGround, bool ducked, bool pressesJump, float vzNow)
{
    if (!onGround) return { vzNow, true, false };
    const bool j = pressesJump && !ducked;
    return { j ? 289.f : 0.f, j, j };
}

// a landing hands them our vz, but they only leave our head again over 250 (kJumpMargin's upper
// edge). A launch under that is a ride, never a boost: no fire (a sticky det would be wasted)
inline bool Bounces(float launchVz) { return launchVz * 1.0075f > 250.f; }

// ---- server order: who closes the gap ------------------------------------------------------
// Each server tick runs both players' cmds one after the other, in an order the client can't see
// (sim list + packet timing). The boost only comes when THEIR move (or their 2u ground probe)
// puts their feet on our head. If OUR move carries our head into their feet first, TryPlayerMove
// clips our vz on their hull and the landing after it hands them ~0. After a sticky kick we climb
// ~15u a tick vs their ~6u fall, so a fire tick almost never works for both orders (goomba_test):
// log 12-07 sticky 4/13, misses landed one tick late at ~233 = the order the timing didn't bet on.
// Tick they land under the given order, -1 = we ram them first / no landing inside maxK.
inline int OrderedContact(float gap, float theirVz, float myVz, bool myFalls, float kick, float g, float dt, int maxK, bool weFirst)
{
    if (gap <= 0.f || dt <= 0.f) return -1;
    float them = gap, head = 0.f;   // their feet / our head before this tick, from our head now
    for (int k = 1; k <= maxK; ++k)
    {
        const float t1 = gap + Rise(theirVz, g, dt * (float)k);
        const float h1 = MyRise(myVz, myFalls, kick, g, dt, k);
        if (weFirst)
        {
            if (h1 >= them) return -1;            // our move reaches their feet: clipped
            if (t1 - h1 <= kTouch) return k;      // their probe / fall lands them on our new head
        }
        else
        {
            if (t1 - head <= kTouch) return k;    // they drop onto our head where it was
            if (h1 >= t1) return -1;
        }
        them = t1; head = h1;
    }
    return -1;
}

// learned order: each sticky result is one vote. A hit = the order we bet on happened, a miss
// that still landed = the other one. Decayed so a new target / server flips it in a few fires.
// Seed leans they-first (log 12-07: 9 of 13 fires behaved they-first).
struct OrderVote
{
    float wf = 0.5f, tf = 1.f;
    bool WeFirst() const { return wf > tf; }
    void Add(bool betWeFirst, bool hit)
    {
        wf *= 0.8f; tf *= 0.8f;
        ((betWeFirst == hit) ? wf : tf) += 1.f;
    }
};

inline int ContactTick(float gap, float theirVz, float myVz, bool myFalls, float g, float dt, int maxK, float kick = 0.f)
{
    if (gap <= 0.f || dt <= 0.f) return -1;
    for (int k = 1; k <= maxK; ++k)
    {
        const float t = dt * (float)k;
        // touch = their ground probe reaching our head: CategorizePosition traces 2u down
        // (tf_gamemovement.cpp:2373). Heroin's goomba assist uses a 1.2u window the same way
        if (gap + Rise(theirVz, g, t) - MyRise(myVz, myFalls, kick, g, dt, k) <= kTouch)
            return k;
    }
    return -1;
}

// ---- simulated target path (aim/movement/autorocketjump.cpp Aim_GoombaPath) -----------------------
// Heroin's goomba assist (FUN_180075a10) runs the real ProcessMovement on its target instead
// of a parabola: walls, ceilings, ledges and OUR hull stop them. p[k-1] = their feet +
// velocity after k ticks past the server time our cmd runs at.
struct PathPt { float x = 0.f, y = 0.f, z = 0.f, vx = 0.f, vy = 0.f, vz = 0.f; };

// ContactTick on that path. me/myVel = our feet + velocity now, myHull = our height,
// reach = per-axis touch distance (half widths summed). First k whose feet are within kTouch
// of our (moving) head with the hulls overlapping in xy; -1 = they never land on us inside n
// (a ledge caught them, they slid off, or they passed beside us).
inline int PathContact(const PathPt* p, int n, float meX, float meY, float meZ, float myVx, float myVy,
                       float myHull, float myVz, bool myFalls, float kick, float reach, float g, float dt)
{
    for (int k = 1; k <= n; ++k)
    {
        const float t = dt * (float)k;
        const float feet = meZ + MyRise(myVz, myFalls, kick, g, dt, k);
        const PathPt& q = p[k - 1];
        const bool over = fabsf(q.x - (meX + myVx * t)) < reach && fabsf(q.y - (meY + myVy * t)) < reach;
        if (over && q.z - (feet + myHull) <= kTouch)
            return k;
        if (q.z < feet) return -1;   // their feet under ours: went past us
    }
    return -1;
}

// ticks to run a target's snapshot forward to the server frame our cmd runs in, in SERVER ticks.
// rtt = netchannel out + in latency: out = send -> ack (wire up + the server's frame wait + wire
// down), in = how long we held the snapshot before acking. stale = server ticks since their
// simtime last moved (choke / loss: the snapshot holds an older them). Not tickbase - simtime:
// each client's tickbase floats +-sv_clockcorrection_msecs (4 ticks) around the server clock
// (player.cpp:3152) with no correction inside the band, so that mixes two drifting clocks.
// cap 0.5 s: past that it is a lag spike, not physics
inline int AheadTicks(float rtt, int stale, float dt, float cap = 0.5f)
{
    if (dt <= 0.f) return 0;
    const int n = (int)(rtt / dt + 0.5f) + (stale > 0 ? stale : 0);
    const int m = (int)(cap / dt + 0.5f);
    return n < 0 ? 0 : (n > m ? m : n);
}

// fire this cmd: contact lands within 1 + lead ticks. lead = launch delay (rocket travel)
// plus ping, the in-game tuning knob.
inline bool ShouldFire(int contactTick, int lead) { return contactTick >= 1 && contactTick <= 1 + lead; }

// regular jump adds this to lead. A tick-1 contact only lands when the server moves us before
// them that tick: players run in sim-list order (physics_main.cpp:2066), not ours to pick. Them
// first = they drop onto our still-standing head (vz 0, no boost). A tick-2 contact is still
// above our head after their tick-1 drop, either order. Cost: one tick of gravity (~12 u/s).
// Sticky too: its blast lands in the det cmd's PostThink, so a tick-1 contact never carries the
// kick (a plain-jump bounce at best); tick 2 is the first one moving at jump + kick.
// Upper edge (why not later): TF leaves the ground only over 250 vz (tf_gamemovement.cpp:2358),
// so the double bounce needs our vz * 1.0075 > 250 at their landing: 277/265/253 = jump ticks
// 1-3, 241 on tick 4 = they just ride us (vz zeroed, :2677)
inline constexpr int kJumpMargin = 1;

// rocket plan: latest landing tick after the blast that still counts as a goomba. After the
// blast we climb ~15u a tick: they land on us only if they move into us, not us into them, so
// every extra tick of meeting is another server-order coin flip on a longer strafe guess.
// Log 11-12: contact 5-10 -> 1 boost in 6
inline constexpr int kRocketMeet = 2;

// the 2 cmds before the fire one: release jump so the fire cmd's IN_JUMP is a fresh press
// (CheckJumpButton refuses held jump, tf_gamemovement.cpp:1235). 2 not 1: a held bhop key
// would launch us early, and a k that skips a value still gets its release.
inline bool ShouldPrime(int contactTick, int lead) { return contactTick >= 2 + lead && contactTick <= 3 + lead; }

// ---- blast model: the rocket aim search scores every candidate impact with this ----------
struct V
{
    float x = 0.f, y = 0.f, z = 0.f;
    V operator+(const V& o) const { return { x + o.x, y + o.y, z + o.z }; }
    V operator-(const V& o) const { return { x - o.x, y - o.y, z - o.z }; }
    V operator*(float f)    const { return { x * f, y * f, z * f }; }
    float Len() const { return sqrtf(x * x + y * y + z * z); }
};

// a player at one instant. org = feet (abs origin), half = hull half width, hullZ = hull height
struct Body { V org, vel; float half = 24.f, hullZ = 82.f; };

// velocity impulse a blast at src gives b.
// CTFRadiusDamageInfo::ApplyToEntity (tf_gamerules.cpp:5755): distance = the nearer of
// WorldSpaceCenter and abs origin, damage = RemapValClamped(dist, 0, radius, dmg, dmg*falloff).
// CTFPlayer::ApplyPushFromDamage (tf_player.cpp:10232) + DamageForce (:8661): force =
// damage * 82/sizeZ * scale, capped at 1000, along -(src - 10z - center) (OnTakeDamage :9349).
// scale: enemy 6 (tf_damageforcescale_other), soldier self 10 in air / 5 grounded.
// forceSizeZ: 82 standing, 62 ducked enemy, 55 for a ducked self (the :10252 override).
// reach = NEAREST HULL POINT within radius (CalcNearestPoint, tf_gamerules.cpp:5644 / :5710);
// past radius by center/origin the remap clamps to the falloff damage, not 0 (:5813) -- a blast
// beside the hull edge still pushes at half.
inline V BlastImpulse(V src, const Body& b, float dmg, float radius, float falloff, float scale, float forceSizeZ)
{
    if (radius <= 0.f || forceSizeZ <= 0.f) return {};
    const V np = { fminf(fmaxf(src.x, b.org.x - b.half), b.org.x + b.half),
                     fminf(fmaxf(src.y, b.org.y - b.half), b.org.y + b.half),
                     fminf(fmaxf(src.z, b.org.z), b.org.z + b.hullZ) };
    if ((src - np).Len() > radius) return {};
    const V center = b.org + V{ 0.f, 0.f, b.hullZ * 0.5f };
    const float dist = fminf(fminf((src - center).Len(), (src - b.org).Len()), radius);
    const float d = dmg + (dmg * falloff - dmg) * (dist / radius);
    const float force = fminf(d * (82.f / forceSizeZ) * scale, 1000.f);
    V dir = src - V{ 0.f, 0.f, 10.f } - center;
    const float l = dir.Len();
    if (l < 1e-3f) return { 0.f, 0.f, force };   // dead centre: straight up, the engine's normalize of 0 is 0
    return dir * (-force / l);
}

// our launch off our own sticky: on the thrower a sticky ALWAYS uses TF_GRENADE_JUMP_RADIUS 146
// (tf_weaponbase_grenadeproj.cpp:391 -> tf_gamerules.cpp:5666) -- no air-det 0.85 ramp, no
// mult_explosion_radius -- and the launcher's unhooked script damage (:5670, sticky jumper /
// quickiebomb mult_dmg don't count). Self x0.75 (:5826), half falloff, scale 9
// (DAMAGE_FORCE_SCALE_SELF, tf_player.cpp:10297), crouch hull counts as 55 (:10252).
// Each sticky is its own explosion: the caller sums them.
inline constexpr float kStickyJumpRadius = 146.f;
inline V SelfStickyPush(V src, const Body& me, float baseDmg, bool ducked)
{
    return BlastImpulse(src, me, baseDmg * 0.75f, kStickyJumpRadius, 0.5f, 9.f, ducked ? 55.f : 82.f);
}

// soldier pogo off our own rocket: on the attacker the blast always uses the stock RL's radius
// 121 (TF_ROCKET_RADIUS_FOR_RJS, tf_weaponbase_rocket.cpp:510) and the weapon's unhooked script
// damage (tf_gamerules.cpp:5663), half falloff, scale 10 airborne (tf_player.cpp:10272; 5 on the
// ground = the bounce must land while we are still in the air), times mult_dmgself_push_force.
inline V SelfRocketPush(V src, const Body& me, float baseDmg, bool ducked, float pushMult = 1.f)
{
    return BlastImpulse(src, me, baseDmg, 110.f * 1.1f, 0.5f, 10.f, ducked ? 55.f : 82.f) * pushMult;
}

// rocket pogo timing. psilent chokes the fire cmd, so the server runs it with the next one and
// then steps the rocket: impact step s (1 = first step) blasts us where cmd lead + s left us.
// touch = first cmd that ends on the ground. Body index must be the last airborne cmd (touch - 1)
// or the one before (one tick early still bounces; a later one is a ground blast + fall damage).
// <0 = too early (wait), 0 = fire, >0 = too late.
inline int PogoTiming(int lead, int s, int touch)
{
    const int k = lead + s;
    return k < touch - 2 ? -1 : k <= touch - 1 ? 0 : 1;
}

// sticky launch: velocity = fwd(view) * S + up(view) * 200 (tf_weaponbase_gun.cpp:687), the
// player's own velocity NOT added. Source angles: pitch down = positive, roll 0.
inline V StickyLaunchVel(float S, float pitch, float yaw)
{
    const float p = pitch * 0.01745329f, y = yaw * 0.01745329f;
    const float sp = sinf(p), cp = cosf(p), sy = sinf(y), cy = cosf(y);
    const V f = { cp * cy, cp * sy, -sp }, u = { sp * cy, sp * sy, cp };
    return f * S + u * 200.f;
}
// view angles that send a sticky of speed S along u's direction (fwd pitched down by atan(200/S)
// so the +200 up lands on u). false = pitch past +-89.
inline bool StickyAnglesFor(V u, float S, float& pitch, float& yaw)
{
    yaw = atan2f(u.y, u.x) * 57.29578f;
    pitch = -atan2f(u.z, sqrtf(u.x * u.x + u.y * u.y)) * 57.29578f + atan2f(200.f, S) * 57.29578f;
    return pitch >= -89.f && pitch <= 89.f;
}
// full inverse: wanted launch velocity u -> charge speed S (|u|^2 = S^2 + 200^2) + angles.
// false = S outside [sMin, sMax] (900..2400 x mult_projectile_range) or pitch out of range.
inline bool StickyLaunchFor(V u, float sMin, float sMax, float& S, float& pitch, float& yaw)
{
    const float l2 = u.x * u.x + u.y * u.y + u.z * u.z;
    if (l2 <= 40000.f) return false;
    S = sqrtf(l2 - 40000.f);
    return S >= sMin && S <= sMax && StickyAnglesFor(u, S, pitch, yaw);
}
// charge cmds for a raw (pre mult_projectile_range) speed: 900 -> 2400 over chargeTime s
// (pipebomblauncher.cpp:355). Release `n` cmds after the press = n ticks of charge.
inline int StickyChargeTicks(float raw, float chargeTime, float dt)
{
    if (raw <= 900.f) return 0;
    return int(ceilf((raw - 900.f) / (1500.f / chargeTime * dt) - 1e-3f));
}

// det now iff now (score[0]) is usable and no later airborne tick (1..n-1) scores higher.
// unusable ticks (not armed / push too weak) = -1e9.
inline bool DetNow(const float* score, int n)
{
    if (n <= 0 || score[0] <= -1e9f) return false;
    for (int i = 1; i < n; i++)
        if (score[i] > score[0]) return false;
    return true;
}

// what the target leaves with after a blast. me / them = both bodies the instant the blast
// lands (impulses already added). Both fly ballistic; the first tick their feet come within
// kTouch of our head with the hulls overlapping is the landing, and a landing hands them our
// vz (gamemovement.cpp:3618 -> player_command.cpp:115). No landing = they keep their own vz.
struct Outcome { float vz = -1e9f; int contact = -1; float myVz = 0.f, theirVz = 0.f; };
inline Outcome Fly(Body me, Body them, float g, float dt, int maxT)
{
    Outcome o;
    o.theirVz = them.vel.z;
    o.vz = them.vel.z;   // push only
    if (them.org.z - (me.org.z + me.hullZ) <= 0.f) return o;   // not above us: no landing to time
    const float reach = me.half + them.half;
    for (int k = 1; k <= maxT; ++k)
    {
        for (Body* b : { &me, &them })
        {
            b->org = b->org + b->vel * dt + V{ 0.f, 0.f, -0.5f * g * dt * dt };
            b->vel.z -= g * dt;
        }
        const float gap = them.org.z - (me.org.z + me.hullZ);
        if (gap <= kTouch && gap > -them.hullZ
            && fabsf(them.org.x - me.org.x) < reach && fabsf(them.org.y - me.org.y) < reach)
        {
            o.contact = k;
            o.myVz = me.vel.z;
            o.vz = fmaxf(o.theirVz, me.vel.z);
            return o;
        }
        if (them.org.z < me.org.z) break;   // passed us: no landing
    }
    return o;
}

} // namespace gmb
