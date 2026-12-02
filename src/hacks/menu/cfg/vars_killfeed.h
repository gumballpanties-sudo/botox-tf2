#pragma once
// custom killfeed (hud/killfeed_custom.cpp), fpsoverlay killfeed 1:1. Defaults = fpsoverlay dllmain.cpp.
// Every player's kill lands in it (only yours with "only your killfeed", fpsoverlay's behaviour); while on, the stock
// feed is hidden through hud_deathnotice_time.
inline bool  g_customKillfeedEnable  = false;
inline float g_deathNoticeTime       = 5.f;    // entry lifetime, s
inline int   g_kfOrigin              = 1;      // 0 left, 1 right, 2 center
inline float g_kfOffsetX             = 10.f;
inline float g_kfOffsetY             = 10.f;
inline int   g_kfMaxEntries          = 5;      // 1..8
inline float g_kfEntryPadY           = 2.f;
inline float g_kfPadX                = 8.f;
inline float g_kfMinHeight           = 0.f;    // 0 = max(icon, font)
inline bool  g_kfGrowDown            = false;  // false = newest on top
inline float g_kfBgColor[4]          = { 0.05f, 0.05f, 0.07f, 0.78f };
inline float g_kfTextColor[4]        = { 0.90f, 0.90f, 0.90f, 1.0f };
inline float g_kfRedColor[4]         = { 0.95f, 0.35f, 0.35f, 1.0f };
inline float g_kfBluColor[4]         = { 0.35f, 0.60f, 1.0f, 1.0f };
inline float g_kfIconColor[4]        = { 1.f, 1.f, 1.f, 1.f };
inline float g_kfBgRounding          = 3.f;
inline int   g_kfBgCornerFlags       = 0;      // bit 0 tl, 1 tr, 2 bl, 3 br; 0 = all
inline bool  g_kfBoxShadow           = false;
inline float g_kfBoxShadowOffX       = 3.f;
inline float g_kfBoxShadowOffY       = 3.f;
inline float g_kfBoxShadowColor[4]   = { 0.f, 0.f, 0.f, 0.55f };
inline float g_kfBoxShadowBlur       = 5.f;
// outline layers (fpsoverlay OutlineLayer[4]), flat: primitive types only
constexpr int kKfOutlineMax = 4;
inline int   g_kfOutlineLayerCount   = 0;
inline bool  g_kfOlEnable[kKfOutlineMax] = {};
inline float g_kfOlThick[kKfOutlineMax]  = { 1.f, 1.f, 1.f, 1.f };
inline int   g_kfOlSides[kKfOutlineMax]  = {};   // bit 0 top, 1 right, 2 bottom, 3 left; 0 = all
inline float g_kfOlColor[kKfOutlineMax][4] = { { 1.f, 1.f, 1.f, 0.6f }, { 1.f, 1.f, 1.f, 0.6f },
                                               { 1.f, 1.f, 1.f, 0.6f }, { 1.f, 1.f, 1.f, 0.6f } };
inline float g_kfOlBlur[kKfOutlineMax]   = {};
inline bool  g_kfBlobEnable          = false;
inline float g_kfBlobColor[4]        = { 0.3f, 0.6f, 1.f, 1.f };   // rgb used, a ignored (FLOAT4 cfg row)
inline float g_kfBlobAlpha           = 0.4f;
inline float g_kfBlobSize            = 1.f;
inline float g_kfBlobSpeed           = 1.f;
inline bool  g_kfPrecipEnable        = false;
inline int   g_kfPrecipMode          = 0;      // 0 rain, 1 snow
inline int   g_kfPrecipCount         = 30;
inline float g_kfPrecipSpeed         = 1.f;
inline float g_kfPrecipSize          = 1.f;
inline float g_kfPrecipWind          = 0.f;
inline float g_kfPrecipColor[4]      = { 1.f, 1.f, 1.f, 0.6f };
inline bool  g_kfKillGlowEnable      = false;
inline float g_kfKillGlowColor[4]    = { 1.f, 0.6f, 0.1f, 0.8f };
inline float g_kfKillGlowDuration    = 1.5f;
inline float g_kfKillGlowSpread      = 15.f;
inline bool  g_kfTextDropShadow      = false;
inline float g_kfTextDropShadowColor[4] = { 0.f, 0.f, 0.f, 0.6f };
inline float g_kfTextDropShadowOffX  = 1.5f;
inline float g_kfTextDropShadowOffY  = 1.5f;
inline bool  g_kfTextDropShadowBlur  = false;
inline bool  g_kfTextOutline         = false;
inline float g_kfTextOutlineColor[4] = { 0.f, 0.f, 0.f, 0.8f };
inline float g_kfTextOutlineThickness = 1.f;
inline bool  g_kfUseIcons            = true;
inline bool  g_kfPlainWeaponIcons    = false;
inline bool  g_kfConsistentIcons     = false;
inline float g_kfIconScale           = 1.f;
inline bool  g_kfSlideIn             = true;
inline float g_kfSlideSpeed          = 12.f;
inline int   g_kfSlideDir            = 0;      // 0 auto, 1 from left, 2 from right
inline bool  g_kfSlideOut            = false;
inline float g_kfSlideOutSpeed       = 8.f;
inline int   g_kfSlideOutDir         = 0;      // 0 auto (entry side), 1 to left, 2 to right
inline bool  g_kfFadeIn              = true;
inline float g_kfFadeSpeed           = 4.f;
inline bool  g_kfFadeOut             = false;
inline float g_kfFadeOutSpeed        = 2.5f;
inline bool  g_kfSmoothShift         = false;
inline float g_kfSmoothShiftSpeed    = 12.f;
inline bool  g_kfNameLive            = false;  // your name in old rows follows the name cycle
// fonts tab > custom killfeed: ImGui atlas face (file stem like the net graph page), size 0 = default.
// fpsoverlay default: segoeui at 15 px.
constexpr const char* kKfFontDefName  = "segoeui";
constexpr int         kKfFontDefSize  = 15;
inline char  g_kfFontName[64]        = "segoeui";
inline int   g_kfFontSize            = 0;
inline int   g_kfFontFlags           = 0;
