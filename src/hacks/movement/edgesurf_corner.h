#pragma once
// NOT botox: the steer key's outside corner on an EDGE SURF ride ( ps / tb corners = surf_corner.h ). An open ledge has no wall over
// the lip to eat a hard press: a hull that ends on the face plane stands on the top. So every closing speed here sits in the window
// the core's ride uses: the crossing's full step rounds onto the plane, what is left after the top hit ( fraction f0 ) rounds back off
// it. A press square to the face normal leaves the closing speed alone = the ride holds while you brake. Then: land past the tip
// inside the end face's 1/32 skin, next tick cross the end face with its window speed + a hard move round the corner. The core
// ( n_es::tick ) rides the new face from there. Axial brush ledges only. W = the core's adapter. Test: tests/esurf_corner_test.cpp
// Same file in botox-tf2 and botox-css: edit one, copy to the other.
#include "edgesurf_core.h"
#include "surf_corner.h"

namespace n_esc
{
enum why_t : int { k_slow, k_no_face, k_wall_over, k_no_top, k_no_tip, k_refused, k_ride, k_brake, k_land, k_turn, k_catch };
constexpr const char* k_names[] = { "slow", "no face", "wall over", "no top", "no tip", "refused", "ride", "brake", "land", "turn", "catch" };

// the end face a turn went onto: the next ticks stop its closing speed
struct mem_t { n_es::edge_t face{}; int cmd = -1, left = 0; };

// one AirAccelerate from v onto ( tx, ty ). false = more than one press
template <class W>
bool press_to(const W& w, const n_es::v3& v, const float tx, const float ty, const bool duck, n_es::mv_t& m)
{
    m = {};
    m.duck = duck;
    const float dx = tx - v.x, dy = ty - v.y, dl = sqrtf(dx * dx + dy * dy);
    if (dl == 0.f) return true;
    const float after = (v.x * dx + v.y * dy) / dl + dl, wish = (std::max)(dl / w.k_acc, after) + FLT_EPSILON;
    if (after > 30.f || wish > w.max_speed) return false;
    m.wish = wish / (duck ? w.crop : 1.f);
    m.yaw  = atan2f(dy, dx) * n_es::k_rad;
    return true;
}

// closing step window, in face ulps, of a hull n ulps off the plane: the full step rounds onto it ( s >= n - 1/2 ), the top hit's part +
// the rest round back off ( round( f0 s ) + ( 1 - f0 ) s < n - 1/2 ). TF2 since ~2026-12 ( dll of 12-11 ) rides at top + 0.0629 = f0 0.176, not 0.0026:
// lo / ( 1 - f0 ) is only right for n f0 < 1/2
inline bool window(const float n, const float f0, float& lo, float& hi)
{
    lo = n - .5f;
    hi = (n - floorf(f0 * lo + .5f) - .5f) / (1.f - f0);
    return hi > lo;
}

// START on a ledge pin. k_ride and up = out is this cmd, proven pinned. turn_back = your keys point back along the ledge
template <class W>
why_t tick(W& w, mem_t& m, const int cn, const n_es::st_t& s, n_es::mv_t& out, const bool turn_back = false)
{
    using namespace n_es;
    constexpr float k_skin = surf_steer::k_skin;
    const hull_t h  = w.hull(s.duck);
    if (m.left > 0 && cn == m.cmd + 1) {
        --m.left;
        m.cmd = cn;
        return find_pin(w, m.face, h, s, [&] { w.reset(); }, face_ulp(m.face, s.o), out) ? k_catch : k_refused;
    }
    m.left = 0;
    const float rad = h.maxs.x, z = s.o.z + h.mins.z - .125f;
    const bool  ay  = std::fabs(s.v.y) > std::fabs(s.v.x);
    const float dir = std::copysign(1.f, ay ? s.v.y : s.v.x);
    const v3    t   = mk(ay ? 0.f : dir, ay ? dir : 0.f, 0.f);
    const float vb  = s.v.x * t.x + s.v.y * t.y;
    if (vb < 1.f || w.k_acc <= 0.f) return k_slow;
    const auto line = [&](float x, float y, float ex, float ey, float nx, float ny, float& plane) {
        hit_t q;
        if (!w.trace(mk(x, y, z), mk(ex, ey, z), v3{}, v3{}, q) || q.start_solid || !q.world || q.disp || q.ladder || !q.moves || q.n.x != nx || q.n.y != ny)
            return false;
        plane = q.d;
        return true;
    };
    // the face under the hull's side, read just behind its tail first: past the tip nothing else is on. right after a turn the tail is off
    const float b = s.o.x * t.x + s.o.y * t.y;
    float back = b;
    edge_t a, f;
    bool on = false;
    for (const float at : { b - rad - .125f, b - .5f * rad, b, b + .5f * rad, b + rad - .02f })
    for (const float side : { 1.f, -1.f }) {
        const v3 nn = mk(ay ? side : 0.f, ay ? 0.f : side, 0.f);
        const float c = s.o.x * nn.x + s.o.y * nn.y;
        float plane = 0.f;
        if (on || !line(c * nn.x + at * t.x, c * nn.y + at * t.y, (c - rad - 1.f) * nn.x + at * t.x, (c - rad - 1.f) * nn.y + at * t.y, nn.x, nn.y, plane))
            continue;
        back    = at;
        a.n     = nn;
        a.d     = plane;
        a.brush = true;
        const float g = gap(a, s.o, h);
        on = g > 0.f && g <= k_skin;
    }
    if (!on) return k_no_face;

    // the first open spot from the hull's tail on = this ledge's end
    const float acc = w.k_acc * w.max_speed * (s.duck ? w.crop : 1.f), brake = .95f * acc;
    const float in   = a.d - .125f;
    const float look = (std::min)(256.f, vb * w.dt * (3.f + vb / (2.f * .85f * acc)) + 1.f) + 2.f * rad;
    float tip = 0.f;
    bool found = false;
    for (float q = back; !found && q < back + look; q += 8.f)
        found = line(in * a.n.x + (q + 8.f) * t.x, in * a.n.y + (q + 8.f) * t.y, in * a.n.x + q * t.x, in * a.n.y + q * t.y, t.x, t.y, tip);
    hit_t down;
    if (!w.trace(mk(in * a.n.x + back * t.x, in * a.n.y + back * t.y, z + 1.f), mk(in * a.n.x + back * t.x, in * a.n.y + back * t.y, z - 1.f), v3{}, v3{}, down))
        return k_no_top;
    if (down.start_solid) return k_wall_over;
    if (down.n.z < .999f || !down.world) return k_no_top;
    a.top = down.d;
    f = a;
    f.n = t;
    f.d = found ? tip : b + rad + 1e4f;   // none in reach = plain ride

    int k = 0;
    float f0 = 0.f;
    if (!crossing(a.top, s.o.z, s.v.z, .5f * h.maxs.z, w.pin, w.dt, k, f0) || k != 0) return k_refused;
    const float left = -gap(f, s.o, h), ga = gap(a, s.o, h), vxy = speed_xy(s.v);
    // the end face's grid where the hull lands: a power of two between here and there doubles it
    const float reach = found ? left + k_skin : 0.f;
    const float ua = face_ulp(a, s.o), uf = face_ulp(f, mk(s.o.x + t.x * reach, s.o.y + t.y * reach, s.o.z));
    st_t end;          // the last sim's END
    float got = 0.f;   // the closing speed the last sim really had: a wish yaw in float degrees is coarser than the window on a hard brake
    const auto sends = [&](const edge_t& e, const float into, const float along_t) {   // into = closing on a, along_t = speed along t
        mv_t q;
        if (w.sims_left() <= 0 || !press_to(w, s.v, -into * a.n.x + along_t * t.x, -into * a.n.y + along_t * t.y, s.duck, q)) return false;
        w.reset();
        end = w.sim(q);
        got = closing(a, end.v);
        if (verdict(w, e, h, end, vxy) != k_pin || gap(e, end.o, h) <= 0.f) return false;   // on the plane = no next tick
        out = q;
        return true;
    };
    // the turn from s0 ( from( ) puts the engine there ), hull past the tip: cross the end face in its window + a hard move round
    const auto turn_from = [&](const st_t& s0, const auto& from, mv_t& mv) {
        const float u = face_ulp(f, s0.o), v0 = speed_xy(s0.v);
        int k1 = 0;
        float f1 = 0.f, lo = 0.f, hi = 0.f;
        if (!crossing(a.top, s0.o.z, s0.v.z, .5f * h.maxs.z, w.pin, w.dt, k1, f1) || k1 != 0 || !window(gap(f, s0.o, h) / u, f1, lo, hi)) return false;
        for (const float share : { .9f, .6f, .35f, .2f })
            for (const float q : { .3f, .6f, .1f, .85f }) {
                const float into = (std::max)(share * acc, 2.f), along_t = -(lo + (hi - lo) * q) * u / w.dt;
                if (w.sims_left() <= 0) return false;
                if (!press_to(w, s0.v, -into * a.n.x + along_t * t.x, -into * a.n.y + along_t * t.y, s0.duck, mv)) continue;
                from();
                const st_t r = w.sim(mv);
                if (verdict(w, f, h, r, v0) == k_pin && gap(f, r.o, h) > 0.f) return true;
            }
        return false;
    };

    if (left < 0.f) {
        if (-left > k_skin) return k_no_tip;
        if (!turn_from(s, [&] { w.reset(); }, out)) return k_refused;
        m = { f, cn, 2 };
        return k_turn;
    }
    // a landing leaves the ledge for good: only with the turn after it flown from its END
    // replayed, no snapshot: a loaded state re-categorizes = friction 1, the server keeps the pin's 0.25 ( prediction.cpp SERVER PARITY )
    const auto proven = [&] {
        const st_t e1 = end;
        const mv_t landing = out;
        mv_t next;
        return turn_from(e1, [&] { w.reset(); w.sim(landing); }, next);
    };

    // along speed v, the closing speed kept, else put back in its window
    const float c0 = closing(a, s.v);
    float lo = 0.f, hi = 0.f;
    const bool open = window(ga / ua, f0, lo, hi);
    /* a wish yaw is float degrees: 2.7e-7 rad steps at worst = `grain` u/s of closing on a full brake. where the window is thinner ( CSS's old
       0.0013 ulp under coord ~512 ) only a softer brake hits it for sure: plan with that one */
    const float grain = 2.7e-7f * acc, fine = open ? std::clamp((hi - lo) * ua / w.dt / grain, .15f, 1.f) : 1.f;
    const float n = uf / w.dt;   // an ulp of travel
    const auto aimed = [&](const float v, const bool exact) {
        for (const float q : { .5f, .3f, .7f }) {
            const float want = (lo + (hi - lo) * q) * ua / w.dt;
            float aim = want;
            for (int i = 0; i < 2 && open; ++i, aim += want - got)
                if (sends(a, aim, v) && (!exact || proven())) return true;
        }
        return false;
    };
    // exact: the landing speed, an ulp either way = another rounding draw. else a brake: a softer one aims finer
    enum { k_soft, k_plan, k_proof };   // k_plan = exact too, the landing after it is only planned
    const auto go = [&](const float v, const int how) {
        if (sends(a, c0, v) && (how != k_proof || proven())) return true;
        if (how != k_soft) {
            for (const float dv : { 0.f, n, -n, 2.f * n, -2.f * n })
                if (aimed(v + dv, how == k_proof)) return true;
            return false;
        }
        for (const float part : { 1.f, .93f, .86f, .77f, .6f, .4f, .2f, .1f })
            if (const float to = vb + (v - vb) * part; std::fabs(to) >= 1.05f && aimed(to, false)) return true;   // under 1 u/s = stuck
        return false;
    };
    // past the tip by p at speed ( l + p ) / dt: the turn after it stops that speed, closes p and still moves you round. p = n ulps where
    // the top hit's part and the rest both round back off the end face ( the core's arrival_gaps rule )
    const auto spot = [&](const float l, const float v_from, const float room, float& v, const int from = 0) {   // 1 + the spot's index, 0 = none
        constexpr float k_parts[] = { .8f, .7f, .6f, .9f, .5f, .75f, .65f, .55f, .4f, .3f, .2f, .1f, .05f, .03f };
        for (int i = from; i < (int)(sizeof(k_parts) / sizeof(k_parts[0])); ++i) {
            const float part = k_parts[i];
            const float n = floorf(part * k_skin / uf), x = n * f0, fr = x - floorf(x), p = n * uf;
            v = (l + p) / w.dt;
            if (n >= 1.f && fr > .6f * f0 && fr < .47f && v >= 1.1f && l > k_skin + 1.05f * f0 * (l + p) && std::fabs(v - v_from) <= room
                && (v + p / w.dt) * (v + p / w.dt) + 4.f <= .92f * acc * acc)
                return i + 1;
        }
        return 0;
    };
    // along speed under 1 u/s = stuck, the pin dies: step over it. turned round = 3 u/s at most: an end may sit right behind
    const auto moving = [&](const float v) { return std::fabs(v) >= 1.5f ? v : std::copysign(1.5f, vb + 1.5f <= brake ? -1.f : 1.f); };
    if (turn_back) return go(moving((std::max)(vb - brake, -3.f)), k_soft) || go(moving((std::max)(vb - .6f * brake, -1.5f)), k_soft) ? k_ride : k_refused;
    if (!found) return go(vb < 29.9f ? (std::min)(vb + brake, 29.9f) : vb, k_soft) ? k_ride : k_refused;
    float v = 0.f;
    for (int i = 0; (i = spot(left, vb, brake, v, i)) != 0;)
        if (go(v, k_proof)) return k_land;
    // a planned landing can still miss its window: only states you can stop + turn round from
    const auto safe = [&](float l, float q) {
        for (; l > k_skin; l -= q * w.dt) {
            if (q <= (std::max)(brake - 1.1f, 1.1f)) return true;
            q = (std::max)(q - .85f * acc * fine, 1.1f);
        }
        return false;
    };
    const float slow = (std::max)(1.1f, vb - brake), quick = (std::min)(28.f, vb + brake);
    if (slow < quick && left - slow * w.dt < 2.f * brake * w.dt) {
        for (int i = 0; i < 48; ++i) {
            const float q = quick + (slow - quick) * (i / 47.f), l = left - q * w.dt;
            if (safe(l, q) && spot(l, q, .95f * brake, v) && go(q, k_plan)) return k_brake;
        }
        for (int i = 0; i < 24; ++i) {
            const float q = quick + (slow - quick) * (i / 23.f), l = left - q * w.dt;
            const float s2 = (std::max)(1.1f, q - .95f * brake), q2 = (std::min)(28.f, q + .95f * brake);
            for (int j = 0; j < 24; ++j) {
                const float r = q2 + (s2 - q2) * (j / 23.f), l2 = l - r * w.dt;
                if (safe(l, q) && safe(l2, r) && spot(l2, r, .9f * brake, v)) {
                    if (go(q, k_plan)) return k_brake;
                    break;
                }
            }
        }
    }
    // closer than this no landing is left ( spot( )'s rule ): go back along the ledge, the next run in draws another one
    const float dead    = k_skin * (1.f + 1.05f * f0) / (1.f - 1.05f * f0) + .03f + 2.5f * w.dt * (std::min)(4.f / brake, 1.f);
    const float room    = (std::max)(left - dead, 0.f), slower = .85f * acc * fine;
    const float allowed = std::sqrt(slower * slower + 2.f * slower * room / w.dt) - slower;
    const float next    = vb <= allowed ? (std::max)(vb, (std::min)({ vb + brake, 29.9f, allowed })) : (std::max)(vb - brake, allowed);
    if (next >= 1.5f && left - next * w.dt > dead && go(next, k_soft)) return k_brake;
    for (const float back : { (std::max)(vb - brake, -6.f), (std::max)(vb - .7f * brake, -3.f) })
        if (std::fabs(back) >= 1.1f && go(back, k_soft)) return k_brake;
    // a weak ( crouched ) press can not step over the 1 u/s stop from here: slow down first, turn round next cmd
    if (const float crawl = (std::max)(vb - brake, 1.1f); left - crawl * w.dt > k_skin && go(crawl, k_soft)) return k_brake;
    return k_refused;
}
} // namespace n_esc
