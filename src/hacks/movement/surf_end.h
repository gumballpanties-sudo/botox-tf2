#pragma once
// NOT botox: the steer key near the END of a wall over lip ride ( ps / tb / edge surf under a wall ). surf_corner.h ( botox, byte copy )
// lands past a tip on its math alone and knows no inside corner. log 12-12 plr_hightower: every ride fell after its first corner, 1. back
// at the corner the other way round the turn is impossible ( a slanted brush over the lip clips by side order, always the same face ),
// 2. 56 u further the next wall sticks out, the hull ran into it.
// Here: outside AND inside corners, a landing is only sent once the turn after it pinned in the engine ( replayed from START ). no turn =
// the end is dead: brake, go back, stay on. Pure: traces + sims come in as callbacks. Test: tests/surfend_test.cpp
// Same file in botox-tf2 and botox-css: edit one, copy to the other.
#include "surf_corner.h"

namespace surf_steer
{
struct end_state { float x{}, y{}, vx{}, vy{}; };
struct end_press { float x{}, y{}; };

enum end_act : int { end_none, end_back, end_brake, end_stop, end_land, end_turn };
constexpr const char* k_end_names[] = { "none", "back", "brake", "stop", "land", "turn" };

// ends no landing got round ( face + tip plane ): no more proofs there for a while
struct end_memory
{
    struct dead_t { float nx{}, ny{}, tx{}, ty{}, at{}; int cmd = -1 << 30; } dead[4];
    int next = 0;
    bool has(float nx, float ny, float tx, float ty, float at, int cn, int keep) const
    {
        for (const dead_t& d : dead)
            if (cn >= d.cmd && cn - d.cmd < keep && d.nx == nx && d.ny == ny && d.tx == tx && d.ty == ty && std::fabs(d.at - at) < .1f) return true;
        return false;
    }
    void add(float nx, float ny, float tx, float ty, float at, int cn) { dead[next++ & 3] = { nx, ny, tx, ty, at, cn }; }
};

/* along speed for this cmd on a ride whose press is exact ( tb's ladder ): v = now, signed. want = the way your keys point ( -1 / 1, 0 = none ),
   room = free way ahead of v, brake = most change. Never ends under 1 u/s: that is stuck, not a ride */
inline float along_speed(const float v, const int want, const float room, const float brake, const float dt)
{
    const float way = v != 0.f ? std::copysign(1.f, v) : want ? (float)want : 1.f, sp = std::fabs(v), slower = .85f * brake;
    const float most = std::sqrt(slower * slower + 2.f * slower * (std::max)(room - .06f, 0.f) / dt) - slower;
    const bool  back = (want && (float)want != way) || most < 1.5f;
    float to = back ? sp - brake : (std::min)({ (std::max)(sp, (std::min)(sp + brake, 30.f)), (std::max)(most, sp - brake) });
    if (to < 1.5f)
        to = back && sp + 1.5f <= brake ? (std::max)(to, -3.f) : 1.5f;
    if (to > -1.5f && to < 1.5f)
        to = -1.5f;
    return way * to;
}

/* axial face under the hull's side, hull centre ( x, y ) inside its skin. t = axial travel direction, `at` = where along t it was met. tail
   first ( past a tip only the tail is on ), then every 6 u up to the front edge: 8 u thin walls, a hull on by its last hair */
template <class Lip>
bool face_under(const float x, const float y, const float tx, const float ty, const float radius, Lip lip, exit_face& out, float* at = nullptr)
{
    const float b = x * tx + y * ty, r = radius - .02f;
    for (int i = -1; i <= 8; ++i) {
        const float q = i < 0 ? b - radius - .125f : b - r + r * .25f * i;
        for (const float side : { 1.f, -1.f }) {
            const float nx = side * std::fabs(ty), ny = side * std::fabs(tx), a = x * nx + y * ny;
            float plane = 0.f;
            if (!lip(a * nx + q * tx, a * ny + q * ty, (a - radius - 1.f) * nx + q * tx, (a - radius - 1.f) * ny + q * ty, nx, ny, plane))
                continue;
            if (const float g = a - plane - radius; g <= 0.f || g > k_skin)
                continue;
            out = { nx, ny, tx, ty, plane + radius };
            if (at) *at = q;
            return true;
        }
    }
    return false;
}

/* one cmd. lip( x, y, ex, ey, nx, ny, plane ) = surf_corner.h's line just under the feet. wall( tx, ty, dist, plane ) = the hull swept
   along t: 0 = clear, plane = the hull centre's coordinate along t where it touches, 1 = a face square to t, 2 = anything else: stop only.
   fly( first, second, end ): START + first, then + second when given: every tick pinned, END read. turn_back = your keys point back.
   returns the press in `out`, exit = the face a turn went onto */
template <class Lip, class Wall, class Fly>
end_act ride_end(const end_state& s, const float radius, const corner_move& mv, end_memory& mem, const int cn, const bool turn_back, Lip lip,
                 Wall wall, Fly fly, end_press& out, exit_face& exit)
{
    const bool  ay = std::fabs(s.vy) > std::fabs(s.vx);
    const float dir = std::copysign(1.f, ay ? s.vy : s.vx);
    const float tx = ay ? 0.f : dir, ty = ay ? dir : 0.f;
    const float b = s.x * tx + s.y * ty, vb = s.vx * tx + s.vy * ty;
    const float acc = mv.accel * mv.max_wish, brake = .95f * acc, slower = .85f * acc, dt = mv.dt;
    if (vb < 1.f || acc <= 0.f || mv.fall <= 0.f || mv.crop <= 0.f)
        return end_none;

    exit_face on{};
    float at = 0.f;
    if (!face_under(s.x, s.y, tx, ty, radius, lip, on, &at))
        return end_none;
    const float nx = on.nx, ny = on.ny, face = on.plane - radius, gap = s.x * nx + s.y * ny - on.plane;
    const float va = s.vx * nx + s.vy * ny;

    // what ends it: the lip's tip ( hull centre there = tip + radius ) or a wall across, nearest first
    const float look = (std::min)(256.f, vb * dt * (3.f + vb / (2.f * slower)) + 2.f);
    float tip = 0.f, end = 0.f;
    bool  found = false, inner = false, blocked = false;
    const float in = face - .125f;
    for (float q = at; !found && q < b + radius + look; q += 8.f)
        found = lip(in * nx + (q + 8.f) * tx, in * ny + (q + 8.f) * ty, in * nx + q * tx, in * ny + q * ty, tx, ty, tip);
    if (found)
        end = tip + radius;
    float w = 0.f;
    if (const int hit = wall(tx, ty, look, w); hit && (!found || w < end) && w - b > 0.f) {
        found = inner = true;
        blocked = hit != 1;
        end     = w;
    }
    const float left = end - b;
    if (!inner && found && left < -k_skin)
        return end_none;

    const auto press = [&](const float from_a, const float from_b, const float to_a, const float to_b, const auto& use) {
        return air_press(from_a, from_b, to_a, to_b, mv.accel, mv.max_wish, mv.crop,
                         [&](float a, float t) { return use(end_press{ a * nx + t * tx, a * ny + t * ty }); });
    };
    /* the turn at st: outside = cross both planes, the end face has to win the wall's clip. inside = cross the wall ahead only, off the old face.
       it must come out moving along the new face */
    const float gx = inner ? nx : -nx, gy = inner ? ny : -ny;
    const auto turn_at = [&](const end_state& st, const auto& flies, end_press& won, int tries) {
        const float g = st.x * nx + st.y * ny - face - radius, over = inner ? end - (st.x * tx + st.y * ty) : st.x * tx + st.y * ty - end;
        const float a = st.vx * nx + st.vy * ny, t = st.vx * tx + st.vy * ty;
        if (over <= 0.f || over > k_skin)
            return false;
        const auto use = [&](const end_press& p) {
            end_state e;
            if (tries-- <= 0 || !flies(p, e) || e.vx * gx + e.vy * gy < 1.f)
                return false;
            won = p;
            return true;
        };
        if (!inner)
            return g > 0.f && g <= k_skin
                && mv.turn(g, over, a, t, corner_move::any_wall, [&](float pn, float pt) { return tries > 0 && use({ pn * nx + pt * tx, pn * ny + pt * ty }); });
        const float least = over * 1.05f / dt, most = mv.most(over);
        for (const float share : { .9f, .6f, .35f, .2f })
            for (const float into : { (std::max)(6.f, least), (std::min)(15.f, most), least * 1.2f, (std::min)(t, most) })
                if (into >= least && into <= most && tries > 0 && press(a, t, (std::min)(share * acc, 28.f), into, use))
                    return true;
        return false;
    };

    if (found && !blocked && left <= (inner ? k_skin : 0.f)) {
        if (!turn_at(s, [&](const end_press& p, end_state& e) { return fly(p, nullptr, e); }, out, 24))
            return end_none;
        exit = inner ? exit_face{ -tx, -ty, nx, ny, end * -1.f } : exit_face{ tx, ty, -nx, -ny, end };
        return end_turn;
    }

    const auto go = [&](const float v) {
        for (const float into : { 1.06f, 2.f })
            if (const float c = gap * into / dt; c <= mv.most(gap) && press(va, vb, -c, v, [&](const end_press& p) {
                    end_state e;
                    if (!fly(p, nullptr, e)) return false;
                    out = p;
                    return true;
                }))
                return true;
        return false;
    };
    // under 1 u/s = stuck, the pin is gone: step over it. turned round = 3 u/s at most: an end may sit right behind, the next cmd looks that way
    const auto moving = [&](const float v) { return std::fabs(v) >= 1.5f ? v : std::copysign(1.5f, vb + 1.5f <= brake ? -1.f : 1.f); };
    if (turn_back)
        return go(moving((std::max)(vb - brake, -3.f))) || go(moving((std::max)(vb - .6f * brake, -1.5f))) ? end_back : end_none;

    const float dead    = inner ? .06f : k_skin + .03f;
    const auto  allowed = [&](const float l) { return std::sqrt(slower * slower + 2.f * slower * (std::max)(l - dead, 0.f) / dt) - slower; };
    const float gain    = vb < 30.f ? (std::min)(30.f, vb + brake) : vb + 8.f;   // what anything else may do this cmd
    if (!found || allowed(left - gain * dt) >= gain)
        return end_none;

    /* landing spots in the end's skin, deep ones first. v = the speed that ends there, the turn after it must fit one press */
    const auto spot = [&](const float l, const float from, const float room, const int i, float& v) {
        constexpr float k_parts[] = { .5f, .6f, .4f, .7f, .8f, .3f, .9f, .2f, .97f, .12f };
        if (i >= (int)(sizeof(k_parts) / sizeof(k_parts[0])))
            return -1;
        const float p = k_parts[i] * k_skin;
        v = (inner ? l - p : l + p) / dt;
        if (v < 1.1f || v > 28.f || std::fabs(v - from) > room)
            return 0;
        if (inner)
            return v - mv.most(p) <= .85f * acc ? 1 : 0;
        const corner_move safe{ dt, mv.accel, mv.max_wish * .96f, mv.crop, mv.rise, mv.fall };
        return l >= mv.reach() * 1.04f * (l + p) && safe.turn(gap, p, 0.f, v, corner_move::any_wall, [](float, float) { return true; }) ? 1 : 0;
    };
    constexpr int k_keep = 400;   // cmds a dead end stays dead
    const bool known_dead = blocked || mem.has(nx, ny, tx, ty, end, cn, k_keep);
    if (!known_dead) {
        float v = 0.f;
        int tried = 0;
        for (int i = 0, ok; tried < 3 && (ok = spot(left, vb, brake, i, v)) >= 0; ++i) {
            if (!ok || !go(v)) continue;
            end_state e1;
            const end_press land = out;
            if (!fly(land, nullptr, e1)) continue;
            ++tried;
            end_press next;
            if (turn_at(e1, [&](const end_press& p, end_state& e) { return fly(land, &p, e); }, next, 9)) {
                out = land;
                return end_land;
            }
        }
        if (tried)
            mem.add(nx, ny, tx, ty, end, cn);
        else {
            // a speed the next cmd, or the one after, can land from
            const float slow = (std::max)(1.1f, vb - brake), quick = (std::min)(28.f, vb + brake);
            // the landing can still turn out dead: only states you can stop + turn round from
            const auto safe = [&](float l, float q) {
                for (; l > 0.f; l -= q * dt) {
                    if (q <= (std::max)(brake - 1.6f, 1.1f)) return true;
                    q = (std::max)(q - slower, 1.1f);
                }
                return false;
            };
            const auto lands = [&](const float l, const float from) {
                float q = 0.f;
                for (int i = 0, ok; (ok = spot(l, from, .9f * brake, i, q)) >= 0; ++i)
                    if (ok) return true;
                return false;
            };
            if (slow < quick && left - slow * dt < 2.f * brake * dt) {
                for (int i = 0; i < 24; ++i)
                    if (const float q = quick + (slow - quick) * (i / 23.f), l = left - q * dt; l > dead && safe(l, q) && lands(l, q) && go(q)) return end_brake;
                for (int i = 0; i < 12; ++i) {
                    const float q = quick + (slow - quick) * (i / 11.f), l = left - q * dt;
                    for (int j = 0; j < 12; ++j)
                        if (const float r = (std::max)(1.1f, q - .9f * brake) + (j / 11.f) * 1.8f * brake, l2 = l - r * dt; r <= 28.f && l2 > dead && safe(l, q) && safe(l2, r) && lands(l2, r)) {
                            if (go(q)) return end_brake;
                            break;
                        }
                }
            }
        }
    }
    const float most = allowed(left), next = vb <= most ? vb : (std::max)(vb - brake, most);
    if (next >= 1.5f && left - next * dt > dead && go(next))
        return end_brake;
    for (const float back : { (std::max)(vb - brake, -6.f), (std::max)(vb - .7f * brake, -3.f) })
        if (std::fabs(back) >= 1.1f && (back < 0.f || left - back * dt > 0.f) && go(back))
            return end_stop;
    // a weak ( crouched ) press can not step over the 1 u/s stop from here: slow down first, turn round next cmd
    if (const float crawl = (std::max)(vb - brake, 1.1f); left - crawl * dt > 0.f && go(crawl))
        return end_stop;
    return end_none;
}
} // namespace surf_steer
