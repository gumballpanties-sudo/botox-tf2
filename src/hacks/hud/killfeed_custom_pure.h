#pragma once
// custom killfeed (killfeed_custom.cpp): the engine-free half, tested by tests/kfcustom_test.cpp.
// fpsoverlay names.cpp icon pick + killfeed.cpp icon resolve / width, 1:1.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../../dependencies/data/killfeed/killfeed_icons.h"              // KfIconDef, k_kfIcons, KfFindIcon (sheets 0-2)
#include "../../dependencies/data/killfeed/killfeed_icons_consistent.h"   // KfFindIconConsistent (sheets 3-5, falls back)

namespace kfc
{
    // CHudBaseDeathNotice::GetIcon names: "d_" + event weapon, or a customkill icon unless plainOnly.
    inline void PickIcon(const char* weapon, int customkill, bool plainOnly, char* out, size_t outSize)
    {
        if (!weapon) weapon = "";
        const char* icon = nullptr;
        if (!plainOnly)
        {
            switch (customkill)
            {
            case 51:   // TF_DMG_CUSTOM_HEADSHOT_DECAPITATION
            case 1:    // TF_DMG_CUSTOM_HEADSHOT
                if (!strcmp(weapon, "huntsman"))        icon = "d_huntsman_headshot";
                else if (!strcmp(weapon, "ambassador")) icon = "d_ambassador_headshot";
                else if (!strcmp(weapon, "sniperrifle") || !strcmp(weapon, "machina") ||
                         !strcmp(weapon, "shooting_star") || !strcmp(weapon, "bazaar_bargain") ||
                         !strcmp(weapon, "classic") || !strcmp(weapon, "hitman_heatmaker"))
                    icon = "d_headshot";
                // else: customkill 1 off a non-sniper (custom server quirk) -> plain weapon icon
                break;
            case 2:  icon = "d_backstab"; break;              // TF_DMG_CUSTOM_BACKSTAB
            case 17: icon = "d_huntsman_burning"; break;      // TF_DMG_CUSTOM_BURNING_ARROW
            case 18: icon = "d_huntsman_flyingburn"; break;   // TF_DMG_CUSTOM_FLYINGBURN
            case 19: icon = "d_pumpkindeath"; break;          // TF_DMG_CUSTOM_PUMPKIN_BOMB
            default: break;
            }
        }
        if (!icon && (!weapon[0] || !strcmp(weapon, "world") || !strcmp(weapon, "fall") || !strcmp(weapon, "suicide")))
            icon = "d_skull";
        if (icon) snprintf(out, outSize, "%s", icon);
        else      snprintf(out, outSize, "d_%s", weapon);
    }

    // sprite rect on one of the 6 sheets; sheet -1 = no icon. Unknown name = d_skull (cropped).
    struct Icon { int sheet = -1, x = 0, y = 0, w = 0, h = 0; bool crop = false; };

    inline Icon Resolve(const char* name, bool consistent)
    {
        Icon r;
        if (!name || !name[0]) return r;
        const KfIconDef* d = consistent ? KfFindIconConsistent(name) : KfFindIcon(name);
        bool skull = !strcmp(name, "d_skull") || !strcmp(name, "d_skull_tf");
        if (!d) { d = KfFindIcon("d_skull"); skull = true; }
        if (!d) return r;
        r = { d->sheet, d->x, d->y, d->w, d->h, skull };
        return r;
    }

    // drawn width at icon height iconH: aspect kept, skulls cropped to iconH + 10 around the middle
    inline float IconWidth(const Icon& ic, float iconH)
    {
        const float nat = (ic.h > 0 && ic.sheet >= 0) ? iconH * (float)ic.w / (float)ic.h : iconH;
        return ic.crop ? std::min(iconH + 10.f, nat) : nat;
    }

    // Critically damped spring toward target (vel in px/s), omega ~22 = tight, no overshoot.
    // fpsoverlay took one explicit step per frame: unstable once omega * dt > ~0.83 (speed 50 at
    // 60 fps, or any hitch) -> inf / NaN rows. Here: dt capped at 0.1 s, steps of omega * h <= 0.25.
    inline void SpringToward(float& val, float& vel, float target, float dt, float omega)
    {
        if (!(dt > 0.f) || !(omega > 0.f)) return;
        dt = std::min(dt, 0.1f);
        const int n = std::min(64, (int)(omega * dt / 0.25f) + 1);
        const float h = dt / (float)n;
        for (int i = 0; i < n; ++i)
        {
            vel -= (2.f * omega * vel + omega * omega * (val - target)) * h;
            val += vel * h;
        }
        if (std::fabs(val - target) < 0.15f && std::fabs(vel) < 0.5f) { val = target; vel = 0.f; }
    }

    // sheet uv of the drawn part (crop = centre slice of width iw)
    inline void IconUV(const Icon& ic, float iconH, float sheetW, float sheetH, float uv[4])
    {
        const float nat = iconH * (float)ic.w / (float)ic.h;
        const float iw  = IconWidth(ic, iconH);
        float x = (float)ic.x, w = (float)ic.w;
        if (ic.crop && iw < nat)
        {
            const float vis = iw * (float)ic.h / iconH;
            x += ((float)ic.w - vis) * 0.5f;
            w = vis;
        }
        uv[0] = x / sheetW;       uv[1] = (float)ic.y / sheetH;
        uv[2] = (x + w) / sheetW; uv[3] = (float)(ic.y + ic.h) / sheetH;
    }
}
