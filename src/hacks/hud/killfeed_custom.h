#pragma once
// custom killfeed, fpsoverlay killfeed.cpp port (vars cfg/vars_killfeed.h, icon math killfeed_custom_pure.h).
// Every kill (only yours with misc > "only your killfeed") as ImGui rows with TF2's d_ icons from embedded sheets
// (dependencies/data/killfeed). While on, the stock feed is hidden via hud_deathnotice_time.

void KillfeedCustom_OnEvent(void* pEvent);   // killfeed.cpp h_FireEvent, GAME THREAD: player_death -> queue
void RenderKillfeedCustom();                 // render.cpp BuildImGuiFrame, RENDER THREAD
void KillfeedCustom_BuildFont();             // render.cpp BuildFontAtlas, before io.Fonts->Build()
bool KillfeedCustom_FontDue();               // render.cpp atlas-rebuild test (fonts tab > custom killfeed, debounced)
void KillfeedCustom_ResetFont();             // fonts tab "reset to default"
void KillfeedCustom_Restore();               // eject, after the hook drain: hud_deathnotice_time back
