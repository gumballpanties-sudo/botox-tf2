#pragma once
// JUMP UNITS INDICATOR, the pure half (botox csgo movement.cpp units_track 1:1). Engine free:
// tests/units_test.cpp covers it. Fed one frame per cmd = that cmd's START state ( pre-pred ),
// i.e. the last cmd's end. Takeoff = last grounded frame ( or first air frame when no takeoff was
// seen, spawn ), landing = first grounded frame. No height gate.
// Void: a jump holding a performed eb / edge surf / pixel surf ( frame.trick, from Detections_Tick
// on the same frame ) never shows. A landing waits kConfirm frames: an eb straight into the ground
// can confirm late ( botox k_confirm ).
#include <algorithm>
#include <climits>
#include <cmath>

struct UnitsFrame
{
    bool  ground = false, walk = false;
    bool  trick = false;   // performed eb / edge surf / pixel surf this frame
    float x = 0.f, y = 0.f, z = 0.f;
};

struct UnitsTrack
{
    static constexpr int kConfirm = 2;

    bool       active = false, have = false, pending = false;
    UnitsFrame last;
    float      sx = 0.f, sy = 0.f, sz = 0.f;
    float      pu = 0.f, pv = 0.f;   // pending result
    int        n = 0, trickAt = INT_MIN, airAt = 0, landAt = 0;

    // true = a landing passed its confirm this frame: units = 2d dist + 32 ( grim ), vert = land z - takeoff z
    bool Step(const UnitsFrame& f, float& units, float& vert)
    {
        const UnitsFrame prev = last;
        const bool hadPrev    = have;
        last = f;
        have = true;
        ++n;
        if (f.trick) trickAt = n;

        if (!f.walk) { active = pending = false; return false; }

        bool out = false;
        if (pending)
        {
            if (trickAt >= airAt)
                pending = false;
            else if (n - landAt >= kConfirm)
            {
                pending = false;
                units = pu; vert = pv;
                out = true;
            }
        }

        if (!f.ground)
        {
            if (!active)
            {
                const UnitsFrame& s = hadPrev && prev.walk && prev.ground ? prev : f;
                sx = s.x; sy = s.y; sz = s.z;
                // a late eb of the last landing must not void this jump
                airAt  = landAt ? std::max(n, landAt + kConfirm + 1) : n;
                active = true;
            }
            return out;
        }
        if (!active) return out;

        active  = false;
        pu      = std::hypot(f.x - sx, f.y - sy) + 32.f;
        pv      = f.z - sz;
        landAt  = n;
        pending = trickAt < airAt;
        return out;
    }
};
