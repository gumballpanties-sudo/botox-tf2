#include "../sdk/sdk.h"
#include "../sim/ticks.h"
#include "fullback_pure.h"

// Full back speed. Holding S on the ground, TF2 caps your back speed at 0.9 x max (fullback_pure.h).
// Choked cmds go out with yaw + 180 and forward/side negated (same world move, no cap); the sent cmd
// keeps your real view, so the yaw the server networks to everyone (last cmd run) looks normal.
// Aletherium AntiAim's real/fake split: choked = real, sent = fake.
// Camera never moves: cmd-only write, the engine view is untouched (prediction.cpp:1753 puts the
// local player back on it every frame). Demo POV: the CPrediction_GetLocalViewAngles hook hands the
// recorder the engine view while this is on (hooks.cpp).
// Runs last in the aim CreateMove hook: the final say over the cmd angles and the send flag.

extern bool g_fullBack;
extern int  g_fullBackKey, g_fullBackMode, g_fullBackChoke;
bool MovementKeyOK(int key, int mode);

// cmds after any attack press with no flip: melee hits trace ~0.2 s after the swing with THAT tick's
// angles (13 ticks), bows / stickies fire on release
static constexpr int kQuietCmds = 20;

void FullBack_Run(CTFPlayer* pLocal, CUserCmd* pCmd, bool* pSendPacket)
{
	static bool s_bHeld = false;     // flipped cmds sit in the choke queue: the next real-view cmd must go out
	static int  s_iQuietUntil = 0;

	if (pCmd->buttons & (IN_ATTACK | IN_ATTACK2) || G::Attacking == 1)
		s_iQuietUntil = pCmd->command_number + kQuietCmds;

	const bool bWant = g_fullBack && MovementKeyOK(g_fullBackKey, g_fullBackMode)
		&& fbs::BackClamps(pCmd->forwardmove, pCmd->sidemove)
		&& pCmd->command_number >= s_iQuietUntil
		&& !G::SilentAngles && !G::PSilentAngles   // aimbot owns the angles this cmd
		&& pLocal->IsAlive() && pLocal->m_hGroundEntity()
		&& pLocal->m_MoveType() == MOVETYPE_WALK && !pLocal->IsSwimming()
		&& !pLocal->IsTaunting() && !pLocal->InCond(TF_COND_SHIELD_CHARGE)
		&& !pLocal->InCond(TF_COND_HALLOWEEN_KART) && !pLocal->IsAGhost()
		&& pLocal->m_flMaxspeed() > 100.f;   // tf_clamp_back_speed_min: slower never clamps

	// clc_Move carries 15 cmds at most (4-bit new-command count): 14 choked + the sent one
	const int iMaxChoke = std::clamp(g_fullBackChoke, 1, 14);
	if (bWant && fbs::FlipThis(I::ClientState->chokedcommands, iMaxChoke, F::Ticks.CanChoke()))
	{
		const fbs::Move m = fbs::Flip({ pCmd->viewangles.y, pCmd->forwardmove, pCmd->sidemove });
		pCmd->viewangles.y = m.yaw;
		pCmd->forwardmove = m.fwd;
		pCmd->sidemove = m.side;
		*pSendPacket = false;
		s_bHeld = true;
		return;
	}

	// this cmd keeps the real view. If flipped ones wait in the queue it goes out now, last.
	// psilent's own choke keeps the hold: its release cmd is a real-view one too (ticks.cpp ManagePacket)
	if (s_bHeld && !G::PSilentAngles)
	{
		*pSendPacket = true;
		s_bHeld = false;
	}
}
