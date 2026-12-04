#pragma once
#include "../../globals/globals.h"
#include "movement.h"
#include "recorder_ser.h"

// Movement recorder: botox hacks/movement/movement_recorder.cpp 1:1 on this pipeline.
// Record a route (or let the clipper cut one per move-from-standing), walk onto its start,
// replay it tick for tick.
// NOT botox, live replay: a frame also stores the player's raw input + the feature binds down.
// Frames a movement feature was armed on / rewrote are "live": playback lays the raw input, feature
// binds answer as recorded (movement.cpp FeatKey) and the features solve the tick again off the real
// hull. Every other frame replays the sent cmd bit for bit with all bound features off. Needs the same
// feature settings as the recording. A clip with no live frame (REC2 / REC3, or nothing was armed) =
// the old replay untouched: binds follow the keyboard, every cmd re-laid.
// Playback keeps the recorded WORLD wish dir under any sent view (CorrectMovement), so the
// camera can be free, original, turned (left/right/back) or spinning.
// Not ported: CS:GO jetpack replay, round freeze events (TF2 preround: the 3 s approach
// give-up covers it), botox's detection-window toasts (messages go to chat instead).
// Clips live under kRecorderDir, one ".rec" file per clip (map + tickrate inside the file).
static constexpr const char* kRecorderDir = "C:\\botox-tf2\\recorder";

inline bool  g_recEnable           = false;
inline bool  g_recShowLine         = true;    // playback / approach / recording line
inline bool  g_recPreviewLine      = false;   // idle: route lines within 300u of their start
inline bool  g_recRender           = true;    // timer box
inline int   g_recPosition         = 0;       // timer: top left / bottom left / bottom right
inline bool  g_recLockVa           = true;    // original playback viewangles
inline bool  g_recLockGoingToStart = true;    // freeze the mouse while walking to the start
inline bool  g_recClipper          = false;   // auto clips: move from standing, stop = clip
inline bool  g_recClipperBox       = true;
inline float g_recClipStopDelay    = 0.25f;   // s at rest that ends a clip
inline float g_recClipMax          = 60.f;    // s, longer = front cut ("cut")
inline bool  g_recStopOnMove       = false;   // fresh WASD/jump/duck press = take over
inline bool  g_recTakeOverRec      = false;   // stopped playback goes on recording
inline bool  g_recForceWeapon      = true;
inline int   g_recYaw              = 0;       // original / left / right / backwards / spinning
inline float g_recSpinSpeed        = 360.f;   // deg/s
inline float g_recSmoothStart      = 0.f;     // s
inline float g_recSmoothEnd        = 0.f;     // s
inline int   g_recKeyFakeView      = 0;       // fake viewangle bind: off = recorded view
inline int   g_recKeyFakeViewMode  = 0;       // 0 always on, 1 hold, 2 toggle
inline float g_recFakeBlend        = 0.25f;   // s, fake view bind on/off blend
// press actions (no style: always on / toggle would fire them on every menu close)
inline int g_recKeyStartRec = 0, g_recKeyStopRec = 0, g_recKeySave = 0, g_recKeyStartPlay = 0,
           g_recKeyStopPlay = 0, g_recKeyClear = 0, g_recKeyClip = 0;

enum RecAction : unsigned
{
    REC_START_REC  = 1u << 0,
    REC_STOP_REC   = 1u << 1,
    REC_SAVE       = 1u << 2,
    REC_START_PLAY = 1u << 3,
    REC_STOP_PLAY  = 1u << 4,
    REC_CLEAR      = 1u << 5,
    REC_CLIP       = 1u << 6,
};

// ---- game thread (Movement_RunImpl / Movement_Run) ----
// Start: pLocal null = dead (resets). Captures the player's own input, then lays the replay
// frame on the cmd so every feature + prediction sees the recorded input (live frame: the raw one).
void Recorder_CmdStart(void* pLocal, UserCmd_t* pCmd);
void Recorder_CmdPrePred(UserCmd_t* pCmd);   // re-lay it: pre features may have rewritten it (raw frames)
// keys/actions, approach, step, record the final cmd. featKeys / featArmed = the feature binds that
// answered on this cmd (vk bitmap) / any On() at all (movement.cpp FeatKey)
void Recorder_CmdEnd(UserCmd_t* pCmd, const uint64_t featKeys[4], bool featArmed);
// Movement_AirStuckLastWriter, around air stuck's final stamp. play (before it): a replayed cmd the
// aimbot rewrote goes back on. !play (after it): again, unless a live frame (its AS pin stays); a
// recording's stored frame takes what really went out
void Recorder_CmdFinal(UserCmd_t* pCmd, bool play);
// lock free, this cmd: -1 no playback, 0 walking to the start / raw frame (replay owns the cmd),
// 1 live frame (features own the move)
int  Recorder_PlayState();
// a feature bind's answer under playback, -1 = ask the keyboard (no playback, or a clip with no live
// frame: the old replay)
int  Recorder_BindPlay(int key, int mode);
void Recorder_FrameStart();                  // FrameStageNotify FRAME_START: per-frame camera
void Recorder_MouseInput(float* x, float* y);// OverrideMouseInput: mouse lock

// ---- render thread ----
void Recorder_Request(unsigned actions);     // menu buttons, consumed on the next cmd
void Recorder_Render();                      // path, route starts, timer, clipper box, editor
void Recorder_MenuRoutes();                  // "routes" group body (list, edit, delete, refresh)
void Recorder_MenuClips();                   // "clip buffer" group body (finished clips, save, clear)
void Recorder_Refresh();
bool Recorder_EditorOpen();                  // imgui owns input while true
bool Recorder_EditorKey(unsigned vk);        // WndProc fresh keydown: ENTER opens/closes, ESC closes
