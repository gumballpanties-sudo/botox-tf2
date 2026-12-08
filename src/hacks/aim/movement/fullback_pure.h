#pragma once
// Full back speed, engine-free half (tests/fullback_test.cpp).
//
// TF2 WalkMove (tf_gamemovement.cpp:1832) caps the part of ground velocity that points BEHIND
// the cmd yaw at tf_clamp_back_speed (0.9) x max speed, once speed > tf_clamp_back_speed_min (100).
// Yaw + 180 with forward/side negated = same world wish, but velocity now points in FRONT of the
// cmd yaw -> no cap. Others see the yaw of the LAST cmd the server ran (m_angEyeAngles), so the
// flip only rides choked cmds and the sent cmd keeps the real view.
#include <cmath>

namespace fbs
{
    struct Move { float yaw, fwd, side; };

    inline Move Flip(Move m)
    {
        m.yaw  = std::remainder(m.yaw + 180.f, 360.f);
        m.fwd  = -m.fwd;
        m.side = -m.side;
        return m;
    }

    // keys whose back part is > 0.9 of the wish: the only ones the cap bites (straight back up to
    // ~26 deg off). A wider diagonal never clamps, so flipping it would choke for nothing.
    inline bool BackClamps(float fwd, float side)
    {
        return fwd < 0.f && fwd * fwd > 0.81f * (fwd * fwd + side * side);
    }

    // true = this cmd flips and is choked. false = it goes out with the real view.
    // A flipped cmd is never the sent one, whatever choke / canChoke say.
    inline bool FlipThis(int choked, int maxChoke, bool canChoke)
    {
        return canChoke && choked < maxChoke;
    }
}
