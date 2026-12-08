#include "../sdk/sdk.h"
#include "../aimbot/aim_global.h"
#include "../sim/projsim.h"
#include "../sim/engineprediction.h"
#include "../../movement/goomba_pure.h"
#include "airpogo_pure.h"
#include <chrono>

// Auto pogo, own bind. Sticky launcher = demo AIR pogo, rocket launcher = soldier pogo.
//
// Demo air pogo (12-07 rewrite #3): you sticky jump yourself; once you're airborne the bind keeps you
// up off your own stickies, no floor. The deciding is airpogo_pure.h (why a sticky rides along with
// you, the loop, the knobs; tests/airpogo_test.cpp flies whole chains with it). This side feeds it:
//  our flight  OurPath from this cmd's prediction + every det push the prediction doesn't show yet
//              (s_vPend, dropped once the server acks the det's cmd): no dead time waiting on ping
//  stickies    ProjSim path at the release, exact seed (PredictCmdNum), then re-anchored on the
//              server's own origin each snapshot (ObserveOut -> apg::Observe: a step off = 70 u/s)
//  buttons     in the air the attack keys are ours: IN_ATTACK held while charging, released psilent
//              at the planned aim; IN_ATTACK2 = the det. Crouched (55 force hull), this cmd re-predicted
//              crouched so pLocal is the us the server moves
// On the ground nothing is touched (your own jump). Your own det's push: wait until it shows.
// Runs INSIDE engine prediction (hooks.cpp Ticks.Start): pLocal = after this cmd.

extern bool g_autoPogo;
extern int  g_autoPogoKey, g_autoPogoMode;
bool MovementKeyOK(int key, int mode);
void DebugLog(const char* fmt, ...);
// air pogo holds the attack keys + angles this cmd: auto det / aimbot (aimbot.cpp RunMain), crit hack's
// anti-cheat branch (it re-aims a non-crit shot at your crosshair, unchoked) and no spread skip it
bool g_bPogoOwnsCmd = false;

namespace
{
	constexpr int   kPath = 150;        // our flight, 2.25 s
	constexpr int   kFlight = 132;      // rocket sim cap
	constexpr float kMinPush = 150.f;   // rocket: up push below this = hp for nothing
	// press held at least this many cmds. 2, not 1: anti-cheat compatibility (hooks.cpp:680)
	// re-adds IN_ATTACK after a 1-cmd press and eats the planned release.
	constexpr int   kHold = 2;
	constexpr float kPushWait = 0.5f;   // rocket: fire -> push shows in our vz within this
	constexpr int   kRetry = 4;         // no shot: plan again this many cmds later (a scan = up to ~37 plans)

	struct Diag { int cmds = 0, presses = 0, releases = 0, dets = 0, landed = 0, seen = 0, noshot = 0, sims = 0; float planMs = 0.f, planMaxMs = 0.f; } s_tDiag;
	void DiagFlush()
	{
		const Diag& d = s_tDiag;
		if (d.cmds)
			DebugLog("POGO R: cmds=%d presses=%d releases=%d dets=%d landed=%d seen=%d noshot=%d sims=%d planMs=%.1f planMax=%.2f",
				d.cmds, d.presses, d.releases, d.dets, d.landed, d.seen, d.noshot, d.sims, d.planMs, d.planMaxMs);
		s_tDiag = {};
	}

	gmb::V GV(const Vec3& v) { return { v.x, v.y, v.z }; }
	Vec3 VG(const gmb::V& v) { return { v.x, v.y, v.z }; }
	float Gravity()
	{
		static auto sv_gravity = H::ConVars.FindVar("sv_gravity");
		return sv_gravity ? sv_gravity->GetFloat() : 800.f;
	}

	// rocket: velocity we leave the blast with: up + along the view, sideways off the view line costs double
	constexpr float kSideCost = 2.f;
	float Score(const gmb::Body& me, const gmb::V& push, const Vec3& vFwd)
	{
		const gmb::V v = me.vel + push;
		const float flFwd = v.x * vFwd.x + v.y * vFwd.y, flSide = v.x * -vFwd.y + v.y * vFwd.x;
		return v.z + flFwd - kSideCost * fabsf(flSide);
	}

	// our flight from (o, v) = this cmd's predicted end (+ pushes the prediction doesn't show yet),
	// assuming you keep the keys + yaw you hold this cmd: air = per-tick gravity + AirAccelerate (30u
	// cap, gamemovement.cpp:1705), walls slide, ground = Friction + WalkMove (tf_gamemovement.cpp:1751),
	// CategorizePosition's 2u probe at vz <= 250 (:2358). iPushK >= 0: a det in that cmd, vPush from
	// the next tick on (its PostThink). Turning: your yaw change last cmd keeps going, -5% a cmd.
	// Stops early (rest filled with the last state): airborne start -> at touchdown, grounded start ->
	// after 8 ticks. In clear air one hull trace a tick covers the move + the 2u probe.
	// ponytail: no low-wishspeed accel boost / back-speed clamp / surface friction.
	constexpr float kTurnDecay = 0.95f;
	void OurPath(CTFPlayer* pLocal, const CUserCmd* pCmd, float flYawRate, Vec3 o, Vec3 v, int iPushK, const Vec3& vPush, gmb::Body* q, bool* pGround)
	{
		static auto sv_airaccelerate = H::ConVars.FindVar("sv_airaccelerate");
		static auto sv_accelerate = H::ConVars.FindVar("sv_accelerate");
		static auto sv_friction = H::ConVars.FindVar("sv_friction");
		static auto sv_stopspeed = H::ConVars.FindVar("sv_stopspeed");
		const float g = Gravity(), dt = TICK_INTERVAL;
		const float flAirAccel = sv_airaccelerate ? sv_airaccelerate->GetFloat() : 10.f;
		const float flAccel = sv_accelerate ? sv_accelerate->GetFloat() : 10.f;
		const float flFriction = sv_friction ? sv_friction->GetFloat() : 4.f;
		const float flStop = sv_stopspeed ? sv_stopspeed->GetFloat() : 100.f;
		const float flMax = pLocal->m_flMaxspeed();
		const Vec3 vMins = pLocal->m_vecMins(), vMaxs = pLocal->m_vecMaxs();
		bool bGround = pLocal->m_hGroundEntity() && v.z <= 250.f;   // a push in flight lifts you
		const bool bStartGround = bGround;
		if (bGround) v.z = 0.f;

		float flYaw = pCmd->viewangles.y;
		Vec3 vWishDir;
		float flWishRaw = 0.f;
		auto Wish = [&]()
		{
			Vec3 vF, vR, vU; Math::AngleVectors({ 0.f, flYaw, 0.f }, &vF, &vR, &vU);
			vWishDir = { vF.x * pCmd->forwardmove + vR.x * pCmd->sidemove, vF.y * pCmd->forwardmove + vR.y * pCmd->sidemove, 0.f };
			flWishRaw = vWishDir.Length();
			if (flWishRaw > 0.f)
				vWishDir = vWishDir * (1.f / flWishRaw);
		};
		Wish();
		const float flWishSpeed = (std::min)(flWishRaw, flMax);
		const float flWishGround = (std::min)(flWishRaw * (pLocal->IsDucking() ? 0.33333333f : 1.f), flMax);

		CTraceFilterWorldAndPropsOnly tFilter = {}; tFilter.pSkip = pLocal;
		for (int k = 0; k < kPath; k++)
		{
			if (k && fabsf(flYawRate) > 0.05f)
				flYaw += flYawRate, flYawRate *= kTurnDecay, Wish();
			q[k] = { GV(o), GV(v), vMaxs.x, vMaxs.z - vMins.z };
			pGround[k] = bGround;
			if (bStartGround ? k >= 8 : k > 0 && bGround)
			{
				for (int j = k + 1; j < kPath; j++)
					q[j] = q[k], pGround[j] = pGround[k];
				return;
			}
			if (k == iPushK)
			{
				v = v + vPush;
				if (vPush.z > 250.f)
					bGround = false;
			}

			if (bGround)
			{
				const float flSpeed = v.Length();
				if (flSpeed >= 0.1f)
					v = v * ((std::max)(flSpeed - (std::max)(flSpeed, flStop) * flFriction * dt, 0.f) / flSpeed);
				const float flAdd = flWishGround - v.Dot(vWishDir);
				if (flWishGround > 0.f && flAdd > 0.f)
					v = v + vWishDir * (std::min)(flAccel * flWishGround * dt, flAdd);
				const float flNew = v.Length();
				if (flNew > flMax)
					v = v * (flMax / flNew);
			}
			else if (flWishSpeed > 0.f)
			{
				const float flAdd = (std::min)(flWishSpeed, 30.f) - v.Dot(vWishDir);
				if (flAdd > 0.f)
					v = v + vWishDir * (std::min)(flAirAccel * flWishSpeed * dt, flAdd);
			}
			Vec3 vEnd = o + v * dt;
			if (!bGround)
			{
				vEnd.z -= 0.5f * g * dt * dt;
				CGameTrace tAir = {};
				SDK::TraceHull(o, vEnd - Vec3(0.f, 0.f, 2.f), vMins, vMaxs, MASK_PLAYERSOLID, &tFilter, &tAir);
				if (!tAir.DidHit())
				{
					o = vEnd, v.z -= g * dt;
					continue;
				}
			}
			CGameTrace tTrace = {};
			SDK::TraceHull(o, vEnd, vMins, vMaxs, MASK_PLAYERSOLID, &tFilter, &tTrace);
			o = tTrace.endpos;
			if (!bGround)
				v.z -= g * dt;
			if (tTrace.DidHit())
			{
				if (tTrace.plane.normal.z > 0.7f)
					bGround = true, v.z = 0.f;
				else
					v = v - tTrace.plane.normal * v.Dot(tTrace.plane.normal);
			}
			else if (bGround || v.z <= 250.f)
			{
				CGameTrace tDown = {};
				SDK::TraceHull(o, o - Vec3(0.f, 0.f, 2.f), vMins, vMaxs, MASK_PLAYERSOLID, &tFilter, &tDown);
				bGround = tDown.DidHit() && tDown.plane.normal.z >= 0.7f;
				if (bGround)
					v.z = 0.f;
			}
		}
	}

	int TouchTick(const bool* g)
	{
		for (int k = 1; k < kPath; k++)
			if (g[k])
				return k;
		return -1;
	}

	// ---- demo sticky ----
	int ArmTicks(CTFWeaponBase* pWeapon)
	{
		static auto tf_grenadelauncher_livetime = H::ConVars.FindVar("tf_grenadelauncher_livetime");
		const float flLive = SDK::AttribHookValue(tf_grenadelauncher_livetime ? tf_grenadelauncher_livetime->GetFloat() : 0.8f, "sticky_arm_time", pWeapon);
		// first tick strictly past it: the server denies at (curtime - created) < live in floats
		// (pipebomblauncher.cpp:551), so a live time of whole ticks (0.6 s = 40) is a coin flip at 40
		return int(floorf(flLive / TICK_INTERVAL + 0.01f)) + 1;
	}

	// one sticky flight, released vShift off our current spot. flSpeed > 0 overrides the launch
	// speed (planning a charge we haven't held yet); <= 0 = the launcher's real charge right now.
	// vOut[m - 1] = after m steps; a world hit freezes it there (stuck). false = sky / prop / player
	// within the first nNeed steps (later: frozen there too, only the det tick matters). pStart = spawn.
	bool StickyPath(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, const Vec3& vAng, const Vec3& vShift, float flSpeed, int iFlags, int n,
		std::vector<Vec3>& vOut, Vec3* pStart = nullptr, int nNeed = -1)
	{
		if (nNeed < 0)
			nNeed = n;
		s_tDiag.sims++;
		vOut.clear();
		ProjectileInfo tInfo = {};
		if (!F::ProjSim.GetInfo(pLocal, pWeapon, vAng, tInfo, iFlags))
			return false;
		tInfo.m_vPos += vShift;
		if (flSpeed > 0.f)
			tInfo.m_flVelocity = flSpeed;
		if (pStart)
			*pStart = tInfo.m_vPos;
		if (!F::ProjSim.Initialize(tInfo))
			return false;
		CGameTrace tTrace = {};
		CTraceFilterCollideable tFilter = {}; tFilter.pSkip = pLocal; tFilter.iPlayer = PLAYER_NONE;
		int nMask = MASK_SOLID;
		F::ProjSim.SetupTrace(tFilter, nMask, pWeapon);
		while (int(vOut.size()) < n)
		{
			const Vec3 vOld = F::ProjSim.GetOrigin();
			F::ProjSim.RunTick(tInfo, false);
			SDK::TraceHull(vOld, F::ProjSim.GetOrigin(), tInfo.m_vHull * -1, tInfo.m_vHull, nMask, &tFilter, &tTrace);
			if (!tTrace.DidHit())
			{
				vOut.push_back(F::ProjSim.GetOrigin());
				continue;
			}
			if ((tTrace.surface.flags & SURF_SKY) || tTrace.m_pEnt && tTrace.m_pEnt->entindex())
			{
				if (int(vOut.size()) < nNeed)
					return false;
				vOut.resize(n, vOut.empty() ? vOld : vOut.back());
				break;
			}
			vOut.resize(n, tTrace.endpos + tTrace.plane.normal);   // stuck
		}
		return true;
	}

	// ---- demo air pogo state ----
	std::vector<apg::Out> s_vOut;          // our stickies in flight, oldest first
	struct Pend { int iCmd, iTick; gmb::V vPush; bool bTrusted; };
	std::vector<Pend> s_vPend;             // dets sent whose push our prediction doesn't show yet
	int    s_iUserDetCmd = 0;              // your own M2 (the jump): its push isn't ours to guess, wait it out
	float  s_flDragK = 0.f;                // launch speed the drag eats over a flight, fraction (press sim)
	float  s_flAckLag = 6.f;               // cmds from a det until its push shows (EMA off the pending list)
	float  s_flZRef = -1e9f;               // altitude hold: the chain's first det
	gmb::V s_vModelVel;                    // last cmd's guess at this cmd's velocity -> `push landed err=`
	int    s_iModelTick = 0;
	int    s_iNextPlan = 0, s_iNextRelease = 0;
	bool   s_bFloorCharge = false;         // the charge held is for a floor sticky (PressFloor)
	bool   s_bNoShotLogged = false, s_bHpLogged = false;
	float  s_flLastYaw = 0.f;
	apg::LagVote s_tLag;                   // steps short at the det, learned off ObserveOut
	int    s_iLagGuess = -1;               // the guess it restarts from: 2 with anti-cheat compat, else 1

	// out of the chain (landed / bind off). The stickies stay tracked: still ours, still blown by our
	// next det; ObserveOut / the path end drop them once gone
	void ResetAir()
	{
		s_flZRef = -1e9f;
		s_iNextPlan = s_iNextRelease = 0;
		s_bNoShotLogged = s_bHpLogged = false;
	}

	apg::World MakeWorld(CTFPlayer* pLocal, CTFWeaponBase* pWeapon)
	{
		apg::World w;
		w.g = Gravity(), w.dt = TICK_INTERVAL;
		w.arm = ArmTicks(pWeapon);
		w.dmg = pWeapon->GetDamage(false) > 0.f ? pWeapon->GetDamage(false) : 120.f;
		w.range = SDK::AttribHookValue(1.f, "mult_projectile_range", pWeapon);
		w.chargeTime = SDK::AttribHookValue(4.f, "stickybomb_charge_rate", pWeapon);
		w.hold = kHold;
		w.eye = GV(pLocal->GetShootPos() - pLocal->m_vecOrigin());
		w.ackLag = std::clamp(int(lroundf(s_flAckLag)), 1, 40);
		w.zRef = s_flZRef;
		// psilent chokes the release: 1 step short; anti-cheat compat holds the next cmd too: 2
		// (bs_math.h:467). Toggled = start over from the new guess
		const int iGuess = Vars::Misc::Game::AntiCheatCompatibility.Value ? 2 : 1;
		if (iGuess != s_iLagGuess)
			s_iLagGuess = iGuess, s_tLag.Reset(iGuess);
		w.lag = s_tLag.Get();
		return w;
	}

	// the server's own stickies: the snapshot that acked our cmd at tickbase iAckTick carries each
	// one's origin (m_vecNetworkOrigin, whole units: tf_weaponbase_grenadeproj.cpp:68) one VPhysics
	// step after that cmd ran. Matched to ours by nearest to where its path says it is. Not in 3 new
	// snapshots = gone (shot, airblasted, your own det): dropped, else our next det would bank a push
	// the server never gives -- and aim the next sticky off it.
	void ObserveOut(int iAckTick)
	{
		auto& vGroup = H::Entities.GetGroup(EntityEnum::LocalStickies);
		for (size_t i = 0; i < s_vOut.size();)
		{
			apg::Out& o = s_vOut[i];
			const int m = iAckTick - o.R - o.lag + 1 + o.shift;
			if (m < 2 || m > int(o.path.size()) || iAckTick == o.lastAck)
			{
				i++;
				continue;
			}
			o.lastAck = iAckTick;
			const gmb::V vPred = o.path[m - 1] + o.off;
			float flBest = o.seen ? 16.f : 40.f;   // unseen: up to ~2 steps off
			gmb::V vObs;
			bool bFound = false;
			for (auto pEnt : vGroup)
			{
				const gmb::V vNet = GV(pEnt->As<CTFGrenadePipebombProjectile>()->m_vecOrigin());
				const float d = (vNet - vPred).Len();
				if (d < flBest)
					flBest = d, vObs = vNet, bFound = true;
			}
			if (!bFound)
			{
				if (++o.missed >= 3)
				{
					DebugLog("POGO: sticky gone (released %d cmds ago, seen=%d)", iAckTick - o.R, int(o.seen));
					s_vOut.erase(s_vOut.begin() + i);
					continue;
				}
				i++;
				continue;
			}
			o.missed = 0;
			const bool bFirst = !o.seen;
			apg::Observe(o, iAckTick, vObs, TICK_INTERVAL);
			if (bFirst && o.seen)
			{
				s_tLag.Add(o.lag - o.shift);
				s_tDiag.seen++, DebugLog("POGO: seen m=%d shift=%d off=%.1f -> lag %d (planned %d)", m, o.shift, o.off.Len(), s_tLag.Get(), o.lag);
			}
			i++;
		}
	}

	// press-time drag reading: the planned launch flown in ProjSim (NoRandomAngles, the charge it
	// plans) vs the same launch without drag. The speed it lost along the launch / the launch.
	void CalibrateDrag(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, const apg::Plan& pl, const gmb::Body* qp, const apg::World& w)
	{
		float p, y;
		if (!gmb::StickyAnglesFor(pl.u, pl.S, p, y))
			return;
		const int steps = pl.T - w.lag;
		std::vector<Vec3> vPath;
		Vec3 vStart;
		if (steps < 2 || !StickyPath(pLocal, pWeapon, { p, y, 0.f }, VG(qp[pl.r].org) - pLocal->m_vecOrigin(), pl.S,
			ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::NoRandomAngles, steps, vPath, &vStart)
			|| int(vPath.size()) < steps || vPath[steps - 1] == vPath[steps - 2])
			return;   // stuck = no reading
		const float t = float(steps) * w.dt;
		const gmb::V uL = gmb::StickyLaunchVel(pl.S, p, y);
		const float L = uL.Len();
		const gmb::V e = GV(vPath[steps - 1]) - (GV(vStart) + uL * t + gmb::V{ 0.f, 0.f, -0.5f * w.g * t * t });
		const float flLost = -(e.x * uL.x + e.y * uL.y + e.z * uL.z) / (L * t);
		s_flDragK += 0.5f * (std::clamp(flLost / L, -0.05f, 0.3f) - s_flDragK);
	}

	// the release: the charge is real now (ProjSim reads m_flChargeBeginTime), only the aim is free.
	// 3 passes: aim along the plan's launch, fly it (exact seed: no spread skips this cmd), shift by
	// the miss at the det. false = no flight gets near the spot (wall / sky in the way): hold on.
	bool Release(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd, const apg::Plan& pl, int cc, int N, const apg::World& w)
	{
		ProjectileInfo tInfo = {};
		const int steps = pl.T - w.lag;
		if (steps < 1 || !F::ProjSim.GetInfo(pLocal, pWeapon, pCmd->viewangles, tInfo, ProjSimEnum::Trace | ProjSimEnum::InitCheck))
			return false;
		const float S = tInfo.m_flVelocity;
		gmb::V u = pl.u;
		float flBest = 1e9f;
		Vec3 vAng;
		std::vector<Vec3> vPath, vBest;
		for (int it = 0; it < 3 && flBest > 1.f; it++)
		{
			float p, y;
			if (!gmb::StickyAnglesFor(u, S, p, y)
				|| !StickyPath(pLocal, pWeapon, { p, y, 0.f }, {}, 0.f, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::PredictCmdNum,
					steps + apg::kWin + 8, vPath, nullptr, steps))
				break;
			const gmb::V miss = GV(vPath[steps - 1]) - pl.spot;
			if (miss.Len() < flBest)
				flBest = miss.Len(), vAng = { p, y, 0.f }, vBest = vPath;
			u = u - miss * (1.f / (float(steps) * TICK_INTERVAL));
		}
		if (vBest.empty() || flBest > 3.f * apg::kMaxMiss)
		{
			DebugLog("POGO: release held: best flight %.0fu off its spot", flBest);
			return false;
		}
		apg::Out o;
		o.R = N, o.lag = w.lag;
		o.path.reserve(vBest.size());
		for (const Vec3& p : vBest)
			o.path.push_back(GV(p));
		s_vOut.push_back(std::move(o));

		pCmd->buttons &= ~IN_ATTACK;
		SDK::FixMovement(pCmd, vAng);
		pCmd->viewangles = vAng;
		G::PSilentAngles = true;
		s_tDiag.releases++;
		const Vec3 v = pLocal->m_vecVelocity();
		DebugLog("POGO: release cc=%d S=%.0f (plan %.0f) T=%d miss=%.1f (plan %.1f) ang=%.0f/%.0f push=%.0f/%.0f/%.0f want=%.0f/%.0f/%.0f h=%.0f vz=%.0f",
			cc, S, pl.S, pl.T, flBest, pl.miss, vAng.x, vAng.y, pl.push.x, pl.push.y, pl.push.z, pl.want.x, pl.want.y, pl.want.z, v.Length2D(), v.z);
		return true;
	}

	// floor sticky release: apg::FloorAim from the eye, then ProjSim (real spawn, exact seed) to where it
	// really sticks, shift the aim by that miss, 3 passes. It must stick before its det and within 24u.
	bool ReleaseFloorShot(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd, const apg::Plan& pl, int cc, int N, const apg::World& w)
	{
		ProjectileInfo tInfo = {};
		const int steps = pl.T - w.lag;
		if (steps < 2 || !F::ProjSim.GetInfo(pLocal, pWeapon, pCmd->viewangles, tInfo, ProjSimEnum::Trace | ProjSimEnum::InitCheck))
			return false;
		const float S = tInfo.m_flVelocity;
		const gmb::V vFrom = GV(pLocal->GetShootPos());
		gmb::V aim = pl.spot;
		float flBest = 1e9f;
		Vec3 vAng;
		int iStuckBest = -1;
		std::vector<Vec3> vPath, vBest;
		for (int it = 0; it < 3 && flBest > 4.f; it++)
		{
			float p, y;
			int st;
			if (!apg::FloorAim(vFrom, aim, S, w, p, y, st)
				|| !StickyPath(pLocal, pWeapon, { p, y, 0.f }, {}, 0.f, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::PredictCmdNum,
					steps + apg::kWin + 8, vPath, nullptr, steps))
				break;
			int iStuck = -1;   // StickyPath freezes a world hit: first step that doesn't move
			for (int i = 0; i + 1 < steps; i++)
				if (vPath[i] == vPath[i + 1])
				{
					iStuck = i;
					break;
				}
			if (iStuck < 0)
				break;   // still flying at the det: no floor there
			const gmb::V miss = GV(vPath[iStuck]) - pl.spot;
			if (miss.Len() < flBest)
				flBest = miss.Len(), vAng = { p, y, 0.f }, vBest = vPath, iStuckBest = iStuck;
			aim = aim - gmb::V{ miss.x, miss.y, 0.f };
		}
		if (vBest.empty() || flBest > 24.f)
		{
			DebugLog("POGO: floor release held: best sticks %.0fu off its spot", flBest);
			return false;
		}
		apg::Out o;
		o.R = N, o.lag = w.lag, o.floor = true;
		o.path.reserve(vBest.size());
		for (const Vec3& p : vBest)
			o.path.push_back(GV(p));
		s_vOut.push_back(std::move(o));

		pCmd->buttons &= ~IN_ATTACK;
		SDK::FixMovement(pCmd, vAng);
		pCmd->viewangles = vAng;
		G::PSilentAngles = true;
		s_tDiag.releases++;
		const Vec3 v = pLocal->m_vecVelocity();
		DebugLog("POGO: release floor cc=%d S=%.0f T=%d sticks@%d miss=%.1f ang=%.0f/%.0f push=%.0f/%.0f/%.0f h=%.0f vz=%.0f",
			cc, S, pl.T, iStuckBest + 1, flBest, vAng.x, vAng.y, pl.push.x, pl.push.y, pl.push.z, v.Length2D(), v.z);
		return true;
	}

	void DemoPogo(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd, const Vec3& vFwd, float flYawRate)
	{
		Diag& d = s_tDiag;
		d.cmds++;
		const int N = pLocal->m_nTickBase();
		const float dt = TICK_INTERVAL;
		auto pLauncher = pWeapon->As<CTFPipebombLauncher>();
		const bool bCharging = pLauncher->m_flChargeBeginTime() > 0.f;

		// dets the server acked: its state (= our prediction now) carries the real push
		const int iAck = I::ClientState->last_command_ack;
		bool bLanded = false;
		int iLandLag = 0;
		gmb::V vLandPush, vStill;
		for (size_t i = 0; i < s_vPend.size();)
		{
			if (iAck < s_vPend[i].iCmd)
			{
				vStill = vStill + s_vPend[i++].vPush;
				continue;
			}
			bLanded = true, iLandLag = N - s_vPend[i].iTick, vLandPush = s_vPend[i].vPush;
			if (iLandLag <= 40)   // longer = a lag spike / a det from before a pause, not the ping
				s_flAckLag += 0.3f * (float(iLandLag) - s_flAckLag);
			s_vPend.erase(s_vPend.begin() + i);
		}
		if (bLanded && s_iModelTick == N)
		{
			// what we flew with (last cmd's model, the push guessed) vs what the server did
			const gmb::V e = GV(pLocal->m_vecVelocity()) + vStill - s_vModelVel;
			d.landed++;
			DebugLog("POGO: push landed after %d cmds want=%.0f/%.0f/%.0f err=%.0f/%.0f/%.0f", iLandLag, vLandPush.x, vLandPush.y, vLandPush.z, e.x, e.y, e.z);
		}

		// ground = the prediction says so AND no det of ours in flight lifts you (a det fired low: the
		// prediction lands before the push shows while the server flies on -- treated as ground, the
		// chain would drop its crouch, its charge and its altitude ref mid-air)
		if (pLocal->m_hGroundEntity() && pLocal->m_vecVelocity().z + vStill.z <= 250.f)
		{
			if (G::OriginalCmd.buttons & IN_ATTACK2)
				s_iUserDetCmd = pCmd->command_number;
			ResetAir();
			return;   // your own jump: buttons untouched
		}

		// the air is ours: the attack keys, crouched. Re-predict this cmd crouched (pLocal = the us
		// the server will move: 62 hull, eye 45)
		g_bPogoOwnsCmd = true;
		pCmd->buttons &= ~(IN_ATTACK | IN_ATTACK2);
		if (!(pCmd->buttons & IN_DUCK))
		{
			pCmd->buttons |= IN_DUCK;
			F::EnginePrediction.End(pLocal, pCmd);
			F::EnginePrediction.Start(pLocal, pCmd);
		}
		bool bHold = bCharging;   // a charge (ours or yours at takeover) stays held until the plan lets go
		auto Done = [&]() { if (bHold) pCmd->buttons |= IN_ATTACK; };
		if (iAck < s_iUserDetCmd)
			return Done();   // your jump's det in flight: our flight is off by its push until it shows

		apg::World w = MakeWorld(pLocal, pWeapon);
		Vec3 o = pLocal->m_vecOrigin(), v = pLocal->m_vecVelocity();
		bool bGuess = false;
		int rMinPend = 0;
		for (const Pend& p : s_vPend)
		{
			o = o + VG(p.vPush) * (float(N - p.iTick) * dt), v = v + VG(p.vPush);
			if (!p.bTrusted)
				bGuess = true, rMinPend = (std::max)(rMinPend, p.iTick + w.ackLag - N);
		}
		static gmb::Body q[kPath], q2[kPath];
		static bool g[kPath], g2[kPath];
		OurPath(pLocal, pCmd, flYawRate, o, v, -1, {}, q, g);
		const int touch = TouchTick(g);
		s_vModelVel = q[1].vel, s_iModelTick = N + 1;
		const gmb::V fwd = { vFwd.x, vFwd.y, 0.f };

		ObserveOut(N - (pCmd->command_number - iAck));
		for (size_t i = 0; i < s_vOut.size();)
			if (N - s_vOut[i].R - apg::kStepLag > int(s_vOut[i].path.size()))
				DebugLog("POGO: sticky never blew (released %d cmds ago)", N - s_vOut[i].R), s_vOut.erase(s_vOut.begin() + i);
			else
				i++;

		// ---- det ----
		gmb::V vDetP;
		const int detK = apg::BestDet(q, kPath, touch, s_vOut.data(), int(s_vOut.size()), N, fwd, w, &vDetP);
		const bool bTrustDet = detK >= 0 && apg::Trusted(s_vOut.data(), int(s_vOut.size()), N + detK, w);
		if (detK == 0)
		{
			const bool bNoSelf = SDK::AttribHookValue(0.f, "no_self_blast_dmg", pWeapon) != 0.f;
			if (!bNoSelf && float(pLocal->m_iHealth()) <= w.dmg * 0.75f)
			{
				if (!s_bHpLogged)
					s_bHpLogged = true, DebugLog("POGO: no det, it would kill you (hp %d)", pLocal->m_iHealth());
				return Done();
			}
			pCmd->buttons |= IN_ATTACK2;
			s_vPend.push_back({ pCmd->command_number, N, vDetP, bTrustDet });
			if (s_flZRef < -1e8f)
				s_flZRef = w.zRef = q[0].org.z;
			const gmb::V vA = q[0].vel + vDetP, vW = apg::Want(q[0], fwd, w);
			int iSeen = 0, iShift = 0, iM = 0;
			for (const apg::Out& a : s_vOut)
				if (apg::Armed(a, N, w))
					iSeen += a.seen, iShift = a.shift, iM = N - a.R;
			DebugLog("POGO: det m=%d push=%.0f/%.0f/%.0f v %.0f/%.0f -> %.0f/%.0f want %.0f/%.0f seen=%d shift=%d z=%.0f",
				iM, vDetP.x, vDetP.y, vDetP.z, sqrtf(q[0].vel.x * q[0].vel.x + q[0].vel.y * q[0].vel.y), q[0].vel.z,
				sqrtf(vA.x * vA.x + vA.y * vA.y), vA.z, sqrtf(vW.x * vW.x + vW.y * vW.y), vW.z, iSeen, iShift, q[0].org.z - s_flZRef);
			s_vOut.erase(std::remove_if(s_vOut.begin(), s_vOut.end(), [&](const apg::Out& a) { return apg::Armed(a, N, w); }), s_vOut.end());
			d.dets++;
		}

		// ---- next sticky ----
		const bool bCanFire = pWeapon->m_iClip1() > 0 && (G::CanPrimaryAttack || G::Reloading);
		if (!bCharging && !(bCanFire && s_vOut.size() < 2 && N >= s_iNextPlan))
			return Done();
		// our flight with the planned det's push (re-traced: the push moves where you hit walls)
		const gmb::Body* qp = q;
		int touchP = touch;
		if (detK >= 0)
		{
			OurPath(pLocal, pCmd, flYawRate, o, v, detK, VG(vDetP), q2, g2);
			qp = q2, touchP = TouchTick(g2);
		}
		const auto t0 = std::chrono::steady_clock::now();
		auto Time = [&]()
		{
			const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
			d.planMs += ms, d.planMaxMs = (std::max)(d.planMaxMs, ms);
			return ms;
		};
		apg::Plan pl;
		if (bCharging)
		{
			const int cc = N - TIME_TO_TICKS(pLauncher->m_flChargeBeginTime());
			if (cc >= kHold && N >= s_iNextRelease
				&& (s_bFloorCharge ? apg::ReleaseFloor(qp, kPath, touchP, cc, detK, bGuess, fwd, w, pl)
					: apg::ReleaseNow(qp, kPath, touchP, cc, detK, bGuess, fwd, w, s_flDragK, pl)))
			{
				if (s_bFloorCharge ? ReleaseFloorShot(pLocal, pWeapon, pCmd, pl, cc, N, w) : Release(pLocal, pWeapon, pCmd, pl, cc, N, w))
					bHold = false;
				else
					s_iNextRelease = N + kRetry;   // up to 3 flights a try: not every cmd
			}
			Time();
			return Done();
		}

		const int rMin = (std::max)(detK >= 0 ? detK + 1 + (bTrustDet ? 0 : w.ackLag) : 0, rMinPend);
		int iPress = apg::PressNow(qp, kPath, touchP, detK, rMin, fwd, w, s_flDragK, pl);
		if (iPress < 0)   // too slow to ride along: a floor sticky ahead, det before you touch
			iPress = apg::PressFloor(qp, kPath, touchP, rMin, fwd, w, pl);
		if (iPress < 0)
		{
			Time();
			s_iNextPlan = N + kRetry;
			d.noshot++;
			if (!s_bNoShotLogged)
				s_bNoShotLogged = true, DebugLog("POGO: no shot (h=%.0f vz=%.0f touch=%d det@%d): you land before a sticky could arm (0.8 s)",
					pLocal->m_vecVelocity().Length2D(), pLocal->m_vecVelocity().z, touch, detK);
			return Done();
		}
		s_bNoShotLogged = false;
		if (iPress == 0)
			return Time(), Done();
		s_bFloorCharge = pl.floor;
		if (!pl.floor)
			CalibrateDrag(pLocal, pWeapon, pl, qp, w);
		bHold = true;
		d.presses++;
		DebugLog("POGO: press %s r=%d charge=%d S=%.0f T=%d det@%d touch=%d trust=%d drag=%.3f ackLag=%d ms=%.2f", pl.floor ? "floor" : "air",
			pl.r, pl.charge, pl.S, pl.T, detK, touchP, int(bTrustDet), s_flDragK, w.ackLag, Time());
		return Done();
	}

	// ---- soldier rocket pogo (Atlas-TF2 auto_rocketjmp land_shot, scored + our flight sim) ----
	// Air + bind held: crouch, find the cmd you touch down on, and fire the cmd the rocket's impact
	// lands its blast on the LAST airborne cmd (scale 10, not the grounded 5, no landing = no fall
	// damage). Candidate spots on the floor 0..48 behind you along the view; 3 passes of aim ->
	// ProjSim -> shift by the miss. lead = 1 while reloading (press aborts the reload).
	// ponytail: kRkLate = server cmd-batch slack; +1 if "bounce" never shows on clean fires.
	constexpr int kRkLate = 0;
	int   s_iRkHold = 0;       // reload abort: fire next cmd at s_vRkAng
	Vec3  s_vRkAng = {};
	int   s_iRkFired = 0;      // tick of the last pogo rocket (outcome log + duck hold)
	bool  s_bRkLate = false;   // "too late" logged this fall

	bool RocketWeapon(CTFWeaponBase* pWeapon)
	{
		switch (pWeapon->GetWeaponID())
		{
		case TF_WEAPON_ROCKETLAUNCHER:
		case TF_WEAPON_ROCKETLAUNCHER_DIRECTHIT:
		case TF_WEAPON_PARTICLE_CANNON:
			return pWeapon->m_iItemDefinitionIndex() != Soldier_m_TheBeggarsBazooka;   // loads on IN_ATTACK
		}
		return false;
	}

	void RocketPogo(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd, const gmb::Body* q, const bool* g, const Vec3& vFwd)
	{
		const int iTick = pLocal->m_nTickBase();
		auto Fire = [&](const Vec3& vAng)
		{
			pCmd->buttons |= IN_ATTACK;
			pCmd->buttons &= ~IN_ATTACK2;
			SDK::FixMovement(pCmd, vAng);
			pCmd->viewangles = vAng;
			G::PSilentAngles = true;
		};
		if (s_iRkHold)
		{
			s_iRkHold = 0;
			Fire(s_vRkAng);
			return;
		}

		if (s_iRkFired)
		{
			const int n = iTick - s_iRkFired;
			if (!pLocal->m_hGroundEntity() && pLocal->m_vecVelocity().z > 50.f)   // we were falling: any climb = the push
				DebugLog("POGO RK: bounce after %d cmds vz=%.0f", n, pLocal->m_vecVelocity().z), s_iRkFired = 0;
			else if (n > TIME_TO_TICKS(kPushWait))
				DebugLog("POGO RK: no bounce (late / blocked / denied)"), s_iRkFired = 0;
		}

		const bool bAir = !g[0];
		if (bAir || s_iRkFired)
			pCmd->buttons |= IN_DUCK;
		if (!bAir)
		{
			s_bRkLate = false;
			return;
		}
		if (s_iRkFired)
			return;
		if (pLocal->m_vecMaxs().z - pLocal->m_vecMins().z > 70.f)
			return;   // duck lands next cmd: OurPath still flies the standing hull
		const int lead = G::CanPrimaryAttack ? 0 : G::Reloading ? 1 : -1;
		if (lead < 0 || pWeapon->m_iClip1() <= 0)
			return;

		const int touch = TouchTick(g);
		if (touch < 2 + lead)
			return;
		const gmb::Body& me0 = q[touch - 1];
		const float flFloor = q[touch].org.z;

		const float flDmg = pWeapon->GetDamage(false) > 0.f ? pWeapon->GetDamage(false) : 90.f;
		const float flMult = SDK::AttribHookValue(1.f, "mult_dmgself_push_force", pWeapon);
		// ponytail: no self-damage model (gunboats, falloff) -- add if it refuses at safe hp
		if (pWeapon->m_iItemDefinitionIndex() != Soldier_m_RocketJumper && float(pLocal->m_iHealth()) <= flDmg)
			return;

		const Vec3 vShift = { q[lead].org.x - q[0].org.x, q[lead].org.y - q[0].org.y, q[lead].org.z - q[0].org.z };
		const Vec3 vShoot = pLocal->GetShootPos() + vShift;
		auto Sim = [&](const Vec3& vAng, Vec3& vHit) -> int
		{
			ProjectileInfo tInfo = {};
			if (!F::ProjSim.GetInfo(pLocal, pWeapon, vAng, tInfo, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::NoRandomAngles))
				return 0;
			tInfo.m_vPos += vShift;
			if (!F::ProjSim.Initialize(tInfo))
				return 0;
			CGameTrace tTrace = {};
			CTraceFilterCollideable tFilter = {}; tFilter.pSkip = pLocal; tFilter.iPlayer = PLAYER_NONE;
			int nMask = MASK_SOLID;
			F::ProjSim.SetupTrace(tFilter, nMask, pWeapon);
			for (int s = 1; s <= kFlight && lead + s < touch + 1; s++)
			{
				const Vec3 vOld = F::ProjSim.GetOrigin();
				F::ProjSim.RunTick(tInfo, false);
				SDK::TraceHull(vOld, F::ProjSim.GetOrigin(), tInfo.m_vHull * -1, tInfo.m_vHull, nMask, &tFilter, &tTrace);
				if (!tTrace.DidHit())
					continue;
				if (tTrace.surface.flags & SURF_SKY)
					return 0;
				vHit = tTrace.endpos + tTrace.plane.normal;   // Explode pulls it 1u off the surface
				return s;
			}
			return 0;
		};

		float flBest = -1e9f;
		Vec3 vBestAng;
		int iBestS = 0, iMinS = 1 << 30;
		bool bEarly = false;
		gmb::V vBestPush;
		for (float flBack : { 0.f, 12.f, 24.f, 36.f, 48.f })
		{
			const Vec3 vTarget = { me0.org.x - vFwd.x * flBack, me0.org.y - vFwd.y * flBack, flFloor };
			Vec3 vAim = vTarget, vAng, vHit;
			int s = 0;
			for (int iPass = 0; iPass < 3; iPass++)
			{
				vAng = Math::CalcAngle(vShoot, vAim);
				s = Sim(vAng, vHit);
				if (!s)
					break;
				// way early on the first straight shot: no candidate fits this cmd, skip the 14 other sims
				if (!iPass && flBack == 0.f && lead + kRkLate + s < touch - 4)
					return;
				vAim = vAim - Vec3(vHit.x - vTarget.x, vHit.y - vTarget.y, 0.f);
			}
			if (!s)
				continue;
			iMinS = (std::min)(iMinS, s);
			const int iWhen = gmb::PogoTiming(lead + kRkLate, s, touch);
			bEarly |= iWhen < 0;
			if (iWhen)
				continue;
			const gmb::Body& me = q[lead + kRkLate + s];
			const gmb::V vPush = gmb::SelfRocketPush(GV(vHit), me, flDmg, me.hullZ < 70.f, flMult);
			if (vPush.z < kMinPush || me.vel.z + vPush.z <= 0.f)
				continue;
			const float flScore = Score(me, vPush, vFwd);
			if (flScore > flBest)
				flBest = flScore, vBestAng = vAng, iBestS = s, vBestPush = vPush;
		}
		if (flBest <= -1e9f)
		{
			if (!bEarly && !s_bRkLate && touch <= 12)
				s_bRkLate = true, DebugLog("POGO RK: no shot, touch=%d minS=%d lead=%d", touch, iMinS, lead);
			return;
		}

		const gmb::Body& me = q[lead + kRkLate + iBestS];
		DebugLog("POGO RK: fire ang=%.0f/%.0f touch=%d s=%d lead=%d push=%.0f/%.0f/%.0f vz %.0f -> %.0f", vBestAng.x, vBestAng.y,
			touch, iBestS, lead, vBestPush.x, vBestPush.y, vBestPush.z, me.vel.z, me.vel.z + vBestPush.z);
		s_iRkFired = iTick;
		if (lead)
		{
			pCmd->buttons |= IN_ATTACK;   // abort the reload; the rocket leaves next cmd
			s_iRkHold = 1, s_vRkAng = vBestAng;
		}
		else
			Fire(vBestAng);
	}
}

void AutoPogo_Run(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd)
{
	g_bPogoOwnsCmd = false;
	const bool bRocket = pWeapon && RocketWeapon(pWeapon);
	if (!g_autoPogo || !MovementKeyOK(g_autoPogoKey, g_autoPogoMode) || !pWeapon || !bRocket && pWeapon->GetWeaponID() != TF_WEAPON_PIPEBOMBLAUNCHER
		|| !pLocal->IsAlive() || pLocal->IsAGhost() || I::EngineVGui->IsGameUIVisible())
	{
		// bind off: buttons are yours (a charge we held lets go on your own key, as a normal tap would)
		if (G::OriginalCmd.buttons & IN_ATTACK2)
			s_iUserDetCmd = pCmd->command_number;
		ResetAir();
		s_vPend.clear();   // its pushes land in the prediction within a ping; a stale one would skew ackLag
		s_iRkHold = 0, s_iRkFired = 0, s_bRkLate = false;
		s_flLastYaw = G::OriginalCmd.viewangles.y;
		if (!pLocal->IsAlive() || pWeapon && pWeapon->GetWeaponID() != TF_WEAPON_PIPEBOMBLAUNCHER)
			s_vOut.clear();   // dead / swapped: they fizzle (pipebomblauncher.cpp:483)
		DiagFlush();
		return;
	}

	const Vec3 vView = G::OriginalCmd.viewangles;   // where you look (before any silent aim)
	Vec3 vFwd; Math::AngleVectors({ 0.f, vView.y, 0.f }, &vFwd);
	const float flYawRate = std::clamp(Math::NormalizeAngle(vView.y - s_flLastYaw), -15.f, 15.f);   // a flick isn't a turn
	s_flLastYaw = vView.y;

	if (!bRocket)
		return DemoPogo(pLocal, pWeapon, pCmd, vFwd, flYawRate);
	static gmb::Body q[kPath];
	static bool g[kPath];
	OurPath(pLocal, pCmd, flYawRate, pLocal->m_vecOrigin(), pLocal->m_vecVelocity(), -1, {}, q, g);
	RocketPogo(pLocal, pWeapon, pCmd, q, g, vFwd);
}
