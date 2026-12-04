#include "../sdk/sdk.h"
#include "../aimbot/aim_global.h"
#include "../sim/projsim.h"
#include "../../movement/goomba_pure.h"
#include <chrono>

// Auto pogo, own bind. Sticky launcher = demo AIR pogo, rocket launcher = soldier pogo.
//
// Demo air pogo (12-04 rewrite #2): pogo off your own stickies mid-air, no floor needed.
// A sticky gets fwd*S + up*200 and NOT your velocity (tf_weaponbase_gun.cpp:687); S = 900..2400
// by charge (pipebomblauncher.cpp:355). Gravity pulls you both the same, so relative to you a
// sticky flies a straight line at (its launch velocity - yours): charge + aim it to match your
// velocity and it rides along with you, arms, and blows right under you.
//  air    -- hold crouch (55 hull). No sticky out: PlanAir solves charge ticks + angles so the
//            sticky sits kAirBelow under / kAirBack behind your feet at the det tick (arm .. arm
//            + kDetWin): closed form (gmb::StickyLaunchFor, no sims while you're too slow), then
//            2 ProjSim passes for the drag. Press = the charge ticks, release re-aims with the
//            real charge + exact seed and keeps the sticky's path.
//  det    -- path spot vs this cmd's flight (OurPath): best armed tick before touchdown
//            (gmb::DetNow). Blast runs in the det cmd's PostThink after its movement = q[0].
//            Armed = tickbase since the release >= arm (pipebomblauncher.cpp:551). Push shows in
//            our vz ~ping later; then the next link fires at once (you're fast right after a push).
//  ground -- starter: plant a sticky kBack behind your feet, armed + within kLaunchReach ->
//            crouch jump, det next cmd.
// Needs ~920 u/s relative speed (900 floor + the 200 up): slow at the top of an arc = wait, logged.
// Self blast = fixed 146 radius + base damage (gmb::SelfStickyPush).
// Runs INSIDE engine prediction (hooks.cpp Ticks.Start): pLocal = after this cmd.

extern bool g_autoPogo;
extern int  g_autoPogoKey, g_autoPogoMode;
bool MovementKeyOK(int key, int mode);
void DebugLog(const char* fmt, ...);

namespace
{
	constexpr int   kPath = 132;        // our flight, 2 s
	constexpr int   kFlight = 132;      // rocket sim cap
	constexpr float kMinPush = 150.f;   // up push below this = hp for nothing
	// press held this many cmds, released on the next. 2, not 1: anti-cheat compatibility
	// (hooks.cpp:680) re-adds IN_ATTACK after a 1-cmd press and ate the planned release.
	constexpr int   kHold = 2;
	constexpr float kPushWait = 0.5f;   // det -> push shows in our vz within this, or it was denied
	// ponytail: kBack / kLaunchReach are feel knobs, tune from the log
	constexpr float kBack = 32.f;       // ground plant this far behind your feet
	constexpr float kLaunchReach = 90.f;// ground: armed sticky this close to your feet -> launch
	constexpr int   kRetry = 4;         // failed aim: retry this many cmds later

	int   s_iHold = 0;                  // > 0: press charging, cmds left before the release
	Vec3  s_vAng = {};                  // release angle
	Vec3  s_vPlanHit = {};              // planned impact (press) / where the sticky should be (out)
	int   s_iRelease = 0;               // tickbase of our out sticky's release (0 = none out)
	bool  s_bWaitPush = false;
	int   s_iLastDet = 0;
	float s_flDetVz = 0.f, s_flKickZ = 0.f;
	int   s_iJumpTick = 0;              // launch: cmd that sent IN_JUMP|IN_DUCK, det on the next
	int   s_iDuckHold = 0;
	float s_flLastYaw = 0.f;
	int   s_iNextPlan = 0;
	bool  s_bSkipLogged = false;        // "no air shot" logged this slow stretch

	struct Diag { int cmds = 0, fired = 0, planFail = 0, tooSlow = 0, dets = 0, launches = 0, sims = 0; float planMs = 0.f, planMaxMs = 0.f; } s_tDiag;
	void DiagFlush()
	{
		const Diag& d = s_tDiag;
		if (d.cmds)
			DebugLog("POGO R: cmds=%d fired=%d planFail=%d tooSlow=%d dets=%d launches=%d sims=%d planMs=%.1f planMax=%.2f",
				d.cmds, d.fired, d.planFail, d.tooSlow, d.dets, d.launches, d.sims, d.planMs, d.planMaxMs);
		s_tDiag = {};
	}

	gmb::V GV(const Vec3& v) { return { v.x, v.y, v.z }; }
	float Gravity()
	{
		static auto sv_gravity = H::ConVars.FindVar("sv_gravity");
		return sv_gravity ? sv_gravity->GetFloat() : 800.f;
	}

	// velocity we leave the blast with: up + along the view, sideways off the view line costs double
	constexpr float kSideCost = 2.f;
	float Score(const gmb::Body& me, const gmb::V& push, const Vec3& vFwd)
	{
		const gmb::V v = me.vel + push;
		const float flFwd = v.x * vFwd.x + v.y * vFwd.y, flSide = v.x * -vFwd.y + v.y * vFwd.x;
		return v.z + flFwd - kSideCost * fabsf(flSide);
	}

	// our flight, assuming you keep the keys + yaw you hold this cmd: air = per-tick gravity +
	// AirAccelerate (30u cap, gamemovement.cpp:1705), walls slide, ground = Friction + WalkMove
	// (tf_gamemovement.cpp:1751), CategorizePosition's 2u probe at vz <= 250 (:2358).
	// Turning: your yaw change last cmd keeps going, decaying 5% a cmd.
	// Stops early (rest filled with the last state): airborne start -> at touchdown, grounded
	// start -> after 8 ticks. Nothing reads further, and every tick is a hull trace or two.
	// ponytail: no low-wishspeed accel boost / back-speed clamp / surface friction.
	constexpr float kTurnDecay = 0.95f;
	void OurPath(CTFPlayer* pLocal, const CUserCmd* pCmd, float flYawRate, gmb::Body* q, bool* pGround)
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
		Vec3 o = pLocal->m_vecOrigin(), v = pLocal->m_vecVelocity();
		bool bGround = pLocal->m_hGroundEntity();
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
				vEnd.z -= 0.5f * g * dt * dt;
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
		return int(ceilf(flLive / TICK_INTERVAL - 0.01f));
	}

	// one sticky flight, released vShift off our current spot. flSpeed > 0 overrides the launch
	// speed (planning a charge we haven't held yet); <= 0 = the launcher's real charge right now.
	// vOut[m - 1] = after m steps; a world hit freezes it there (stuck). false = sky / prop / player.
	bool StickyPath(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, const Vec3& vAng, const Vec3& vShift, float flSpeed, int iFlags, int n,
		std::vector<Vec3>& vOut)
	{
		s_tDiag.sims++;
		vOut.clear();
		ProjectileInfo tInfo = {};
		if (!F::ProjSim.GetInfo(pLocal, pWeapon, vAng, tInfo, iFlags))
			return false;
		tInfo.m_vPos += vShift;
		if (flSpeed > 0.f)
			tInfo.m_flVelocity = flSpeed;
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
				return false;
			vOut.resize(n, tTrace.endpos + tTrace.plane.normal);   // stuck
		}
		return true;
	}

	// ---- air pogo aim ----
	// Where the sticky should sit when it blows: kAirBelow under your feet, kAirBack behind along
	// your 2D velocity -> dist to origin ~29 < 50, so the push hits the 1000 cap (ducked 55 hull)
	// and points ~23 deg off vertical: up + on.
	// ponytail: kAirBack / kAirBelow are feel knobs. kAirBack 0 = straight up.
	constexpr float kAirBack = 24.f, kAirBelow = 16.f;
	Vec3 AirSpot(const gmb::Body& b, const Vec3& vFwd)
	{
		const float flSp = sqrtf(b.vel.x * b.vel.x + b.vel.y * b.vel.y);
		const float dx = flSp > 50.f ? b.vel.x / flSp : vFwd.x, dy = flSp > 50.f ? b.vel.y / flSp : vFwd.y;
		return { b.org.x - dx * kAirBack, b.org.y - dy * kAirBack, b.org.z - kAirBelow };
	}
	// launch velocity that puts a sticky from vSrc at vTgt T ticks later. Gravity hits us both the
	// same, so drag-free it is a straight line + the drop it will take (test: "gravity cancels").
	gmb::V NeedVel(const Vec3& vSrc, const Vec3& vTgt, int T)
	{
		const float t = TICKS_TO_TIME(T);
		return { (vTgt.x - vSrc.x) / t, (vTgt.y - vSrc.y) / t, (vTgt.z - vSrc.z) / t + 0.5f * Gravity() * t };
	}

	struct AirPlan { int r = 0, T = 0; Vec3 vAng; float flSpeed = 0.f, flMiss = 1e9f; };
	constexpr int   kDetWin = 24;       // det may wait this long past arm for a better tick
	constexpr float kAirMiss = 24.f;    // planned sticky this close to the spot at the det tick or no shot

	// press-time plan: release r cmds from now (= charge ticks), det T ticks after the release.
	// Closed form first (no sims while you're too slow -- the usual case), then 2 ProjSim passes
	// for the drag: shift the wanted velocity by the miss / T and re-solve charge + angles.
	bool PlanAir(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, const gmb::Body* q, int touch, const Vec3& vFwd, AirPlan& out)
	{
		const int iArm = ArmTicks(pWeapon);
		const float flRange = SDK::AttribHookValue(1.f, "mult_projectile_range", pWeapon);
		const float flChargeTime = SDK::AttribHookValue(4.f, "stickybomb_charge_rate", pWeapon);
		const int iLimit = touch > 0 ? touch : kPath;   // det before touchdown
		const Vec3 vEye = pLocal->GetShootPos() - pLocal->m_vecOrigin();
		auto Src = [&](int r) { return Vec3(q[r].org.x, q[r].org.y, q[r].org.z) + vEye; };
		auto Shift = [&](int r) { return Vec3(q[r].org.x - q[0].org.x, q[r].org.y - q[0].org.y, q[r].org.z - q[0].org.z); };

		for (int T = iArm; T <= iArm + kDetWin; T += 8)
		{
			// charge ticks depend on the speed, the speed on where we are at the release: iterate
			int r = kHold;
			float S = 0.f, p = 0.f, y = 0.f;
			bool bOk = false;
			for (int it = 0; it < 3 && r + T < iLimit; it++)
			{
				if (!gmb::StickyLaunchFor(NeedVel(Src(r), AirSpot(q[r + T], vFwd), T), 900.f * flRange, 2400.f * flRange, S, p, y))
					break;
				const int rNew = (std::max)(kHold, gmb::StickyChargeTicks(S / flRange, flChargeTime, TICK_INTERVAL));
				if (rNew == r) { bOk = true; break; }
				r = rNew;
			}
			if (!bOk || r + T >= iLimit)
				continue;

			// drag: the sim flies short of the line, ask for that much more
			std::vector<Vec3> vPath;
			gmb::V u = NeedVel(Src(r), AirSpot(q[r + T], vFwd), T);
			for (int it = 0; it < 3; it++)
			{
				if (!StickyPath(pLocal, pWeapon, { p, y, 0.f }, Shift(r), S, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::NoRandomAngles, T, vPath))
					break;
				const Vec3 vMiss = vPath[T - 1] - AirSpot(q[r + T], vFwd);
				out = { r, T, { p, y, 0.f }, S, vMiss.Length() };
				if (out.flMiss < 4.f || it == 2)
					break;
				u = u - GV(vMiss) * (1.f / TICKS_TO_TIME(T));
				if (!gmb::StickyLaunchFor(u, 900.f * flRange, 2400.f * flRange, S, p, y))
					break;
				const int rNew = (std::max)(kHold, gmb::StickyChargeTicks(S / flRange, flChargeTime, TICK_INTERVAL));
				if (rNew + T >= iLimit)
					break;
				r = rNew;
			}
			if (out.flMiss <= kAirMiss)
				return true;
		}
		return false;
	}

	// our out sticky's path (set at the release, exact seed) + its release tick
	std::vector<Vec3> s_vAirPath;
	int s_iAirT = 0;                    // planned det tick after the release (log)
	bool s_bAir = false;                // the out sticky is an air pogo one (path known) vs a ground plant

	// ground plant aim: pitch bisection on range at the floor spot (8u-ish stuck accuracy in the
	// old logs), 2 passes for the sideways muzzle offset. ~12 sims.
	bool PlantAim(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, const Vec3& vShift, const Vec3& vTarget, Vec3& vAngOut, Vec3& vHitOut)
	{
		const Vec3 vShoot = pLocal->GetShootPos() + vShift;
		const float flWant = (vTarget - vShoot).Length2D();
		Vec3 vAimPt = vTarget;
		float flBest = 1e9f;
		std::vector<Vec3> vPath;
		for (int iPass = 0; iPass < 2; iPass++)
		{
			const float flYaw = Math::CalcAngle(vShoot, vAimPt).y;
			Vec3 vDir; Math::AngleVectors({ 0.f, flYaw, 0.f }, &vDir);
			float lo = -45.f, hi = 89.f;
			for (int i = 0; i < 6; i++)
			{
				const float mid = 0.5f * (lo + hi);
				const bool bHit = StickyPath(pLocal, pWeapon, { mid, flYaw, 0.f }, vShift, 0.f, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::NoRandomAngles, 40, vPath)
					&& vPath.size() >= 2 && vPath[39] == vPath[38];   // frozen = stuck within 40
				const Vec3 vHit = bHit ? vPath.back() : Vec3();
				const float flGot = bHit ? (vHit.x - vShoot.x) * vDir.x + (vHit.y - vShoot.y) * vDir.y : 1e9f;
				const float flMiss = bHit ? (vHit - vTarget).Length() : 1e9f;
				if (flMiss < flBest)
					flBest = flMiss, vAngOut = { mid, flYaw, 0.f }, vHitOut = vHit;
				if (flGot > flWant) lo = mid; else hi = mid;
			}
			if (flBest < 8.f || flBest >= 1e9f)
				break;
			vAimPt = vAimPt - Vec3(vHitOut.x - vTarget.x, vHitOut.y - vTarget.y, 0.f);
		}
		return flBest <= 40.f;
	}

	// a ground plant: nearest touched local sticky within 64 of where it should be (real spot)
	bool PlantSticky(Vec3& vOut)
	{
		float flNear = 64.f;
		bool bFound = false;
		for (auto pEnt : H::Entities.GetGroup(EntityEnum::LocalStickies))
		{
			auto pBomb = pEnt->As<CTFGrenadePipebombProjectile>();
			const float d = pBomb->GetAbsOrigin().DistTo(s_vPlanHit);
			if (!pBomb->m_bTouched() || d > flNear)
				continue;
			flNear = d, vOut = pBomb->GetAbsOrigin(), bFound = true;
		}
		return bFound;
	}

	void DemoPogo(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd, const gmb::Body* q, const bool* g, const Vec3& vFwd)
	{
		Diag& d = s_tDiag;
		const int iTick = pLocal->m_nTickBase();
		const int iArm = ArmTicks(pWeapon);
		const float flDmg = pWeapon->GetDamage(false) > 0.f ? pWeapon->GetDamage(false) : 120.f;
		const float flGrav = Gravity();
		const bool bAir = !g[0];
		if (!bAir)
			s_bSkipLogged = false;

		// crouch in the air + until a det's push shows (prediction still flies the pre-det arc)
		if (bAir || s_bWaitPush)
			pCmd->buttons |= IN_DUCK;

		auto Det = [&](const gmb::V& vPush, const gmb::Body& me, const char* szWhy)
		{
			pCmd->buttons |= IN_ATTACK2;
			d.dets++;
			s_bWaitPush = true, s_iLastDet = iTick, s_flDetVz = me.vel.z, s_flKickZ = vPush.z;
			const gmb::V v = me.vel + vPush;
			DebugLog("POGO: det%s m=%d (plan %d, arm %d) push=%.0f/%.0f/%.0f vz %.0f -> %.0f fwd=%.0f side=%.0f", szWhy, iTick - s_iRelease, s_iAirT, iArm,
				vPush.x, vPush.y, vPush.z, me.vel.z, v.z, v.x * vFwd.x + v.y * vFwd.y, v.x * -vFwd.y + v.y * vFwd.x);
			s_iRelease = 0;   // det blows every sticky
		};

		// ---- press -> release ----
		if (s_iHold)
		{
			if (--s_iHold > 0)
			{
				pCmd->buttons |= IN_ATTACK;
				return;
			}
			// release: the charge is real now (ProjSim reads m_flChargeBeginTime), so only the
			// direction is free. Re-aim from where we really are, exact seed (PredictCmdNum), 2 passes.
			Vec3 vAng = s_vAng;
			if (s_bAir)
			{
				const Vec3 vSrc = pLocal->GetShootPos();
				const int T = s_iAirT;
				gmb::V u = NeedVel(vSrc, AirSpot(q[T], vFwd), T);
				float S = 0.f, flMiss = 1e9f;
				{
					ProjectileInfo tInfo = {};
					if (F::ProjSim.GetInfo(pLocal, pWeapon, vAng, tInfo, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::NoRandomAngles))
						S = tInfo.m_flVelocity;
				}
				std::vector<Vec3> vPath;
				for (int it = 0; it < 3 && S > 0.f; it++)
				{
					float p, y;
					if (!gmb::StickyAnglesFor(u, S, p, y))
						break;
					if (!StickyPath(pLocal, pWeapon, { p, y, 0.f }, {}, 0.f, ProjSimEnum::Trace | ProjSimEnum::InitCheck | ProjSimEnum::PredictCmdNum, T + kDetWin, vPath))
						break;
					const Vec3 vMiss = vPath[T - 1] - AirSpot(q[T], vFwd);
					if (vMiss.Length() < flMiss)
						flMiss = vMiss.Length(), vAng = { p, y, 0.f }, s_vAirPath = vPath;
					u = u - GV(vMiss) * (1.f / TICKS_TO_TIME(T));
				}
				DebugLog("POGO: air release S=%.0f ang=%.0f/%.0f det@%d miss=%.0f", S, vAng.x, vAng.y, T, flMiss);
				if (flMiss > 2.f * kAirMiss)
					s_vAirPath.clear();   // re-aim fell apart: the det won't trust a path
			}
			pCmd->buttons &= ~IN_ATTACK;
			SDK::FixMovement(pCmd, vAng);
			pCmd->viewangles = vAng;
			G::PSilentAngles = true;
			s_iRelease = iTick;
			d.fired++;
			return;
		}

		if (s_iRelease && iTick - s_iRelease > TIME_TO_TICKS(4.f))
			s_iRelease = 0;

		// ---- push bookkeeping: the blast is server-only, wait until it shows in our vz ----
		if (s_bWaitPush)
		{
			const int n = iTick - s_iLastDet;
			const float flNoPush = pLocal->m_hGroundEntity() ? 0.f : s_flDetVz - flGrav * TICKS_TO_TIME(n);
			if (pLocal->m_vecVelocity().z > flNoPush + 0.5f * s_flKickZ)
				s_bWaitPush = false, DebugLog("POGO: push arrived after %d cmds", n);
			else if (n > TIME_TO_TICKS(kPushWait))
				s_bWaitPush = false, DebugLog("POGO: push never showed (det denied / blocked?)");
			return;
		}

		// ---- launch det: cmd J+1 after the crouch jump ----
		if (s_iJumpTick)
		{
			pCmd->buttons |= IN_DUCK;
			Vec3 vS;
			if (bAir && PlantSticky(vS))
			{
				// J+1's prediction ran before our IN_DUCK: airborne but unducked. The server air-ducks
				// at once (tf_gamemovement.cpp:3267): feet +20, 62 hull
				gmb::Body me = q[0];
				me.org.z += 20.f, me.hullZ = 62.f;
				Det(gmb::SelfStickyPush(GV(vS), me, flDmg, true), me, " (launch)");
				s_iJumpTick = 0, s_iDuckHold = 3;
			}
			else if (iTick - s_iJumpTick > 3)
				s_iJumpTick = 0, DebugLog("POGO: launch jump never left the ground");
			return;
		}
		if (s_iDuckHold > 0)
			s_iDuckHold--, pCmd->buttons |= IN_DUCK;

		// ---- det ----
		if (s_iRelease)
		{
			const int m0 = iTick - s_iRelease;
			if (s_bAir)
			{
				// mid-air sticky: its spot from the release sim (the client copy lags by interp),
				// you from this cmd's flight. Best armed tick before touchdown / the end of the path.
				if (s_vAirPath.empty() || m0 >= int(s_vAirPath.size()))
				{
					DebugLog("POGO: air sticky never blew (m=%d)", m0);
					s_iRelease = 0;
				}
				else if (bAir)
				{
					const int touch = TouchTick(g);
					const int n = (std::min)(touch > 0 ? touch : kPath, int(s_vAirPath.size()) - m0);
					static float flScore[kPath];
					for (int k = 0; k < n; k++)
					{
						flScore[k] = -1e9f;
						if (m0 + k < iArm)
							continue;
						const gmb::V push = gmb::SelfStickyPush(GV(s_vAirPath[m0 + k - 1]), q[k], flDmg, q[k].hullZ < 70.f);
						if (push.z >= kMinPush && q[k].vel.z + push.z > 0.f)
							flScore[k] = Score(q[k], push, vFwd);
					}
					if (m0 >= iArm && gmb::DetNow(flScore, n))
						Det(gmb::SelfStickyPush(GV(s_vAirPath[m0 - 1]), q[0], flDmg, q[0].hullZ < 70.f), q[0], "");
				}
				return;
			}
			// ground plant: launch off it once armed + within reach
			Vec3 vS;
			if (PlantSticky(vS))
			{
				if (!bAir && m0 + 1 >= iArm && (vS - pLocal->m_vecOrigin()).Length() < kLaunchReach)
				{
					if (pLocal->IsDucking())
						pCmd->buttons &= ~IN_DUCK;   // fully ducked can't jump (tf_gamemovement.cpp:1221)
					else if (G::LastUserCmd && (G::LastUserCmd->buttons & IN_JUMP))
						pCmd->buttons &= ~IN_JUMP;   // jump latch (:1235): release one cmd
					else
					{
						pCmd->buttons |= IN_JUMP | IN_DUCK;
						s_iJumpTick = iTick, d.launches++;
					}
				}
				if (m0 < iArm + TIME_TO_TICKS(1.f))
					return;
			}
			else if (m0 < iArm)
				return;
			s_iRelease = 0;   // walked off / never stuck: shoot again
		}

		// ---- fire ----
		if (pWeapon->m_iClip1() <= 0 || !(G::CanPrimaryAttack || G::Reloading) || pWeapon->As<CTFPipebombLauncher>()->m_flChargeBeginTime() > 0.f)
			return;
		if (iTick < s_iNextPlan && iTick >= s_iNextPlan - kRetry)
			return;
		const auto t0 = std::chrono::steady_clock::now();
		auto Time = [&]()
		{
			const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
			d.planMs += ms, d.planMaxMs = (std::max)(d.planMaxMs, ms);
			return ms;
		};

		if (bAir)
		{
			if (q[0].hullZ > 70.f)
				return;   // duck finishes next cmd: the flight still has the standing hull
			AirPlan tPlan;
			if (!PlanAir(pLocal, pWeapon, q, TouchTick(g), vFwd, tPlan))
			{
				Time();
				s_iNextPlan = iTick + kRetry;   // a drag pass that missed costs ~12 sims: not every cmd
				if (!s_bSkipLogged)
				{
					const Vec3 v = pLocal->m_vecVelocity();
					s_bSkipLogged = true, d.tooSlow++;
					DebugLog("POGO: no air shot (speed %.0f, need ~920 relative; touch=%d)", v.Length(), TouchTick(g));
				}
				return;
			}
			s_bSkipLogged = false;
			DebugLog("POGO: air press charge=%d S=%.0f det@%d miss=%.0f ms=%.2f", tPlan.r, tPlan.flSpeed, tPlan.T, tPlan.flMiss, Time());
			s_vAng = tPlan.vAng, s_iAirT = tPlan.T, s_bAir = true;
			s_iHold = tPlan.r;
		}
		else
		{
			const Vec3 vTarget = { q[0].org.x - vFwd.x * kBack, q[0].org.y - vFwd.y * kBack, q[0].org.z };
			const Vec3 vShift = { q[kHold].org.x - q[0].org.x, q[kHold].org.y - q[0].org.y, q[kHold].org.z - q[0].org.z };
			Vec3 vAng, vHit;
			if (!PlantAim(pLocal, pWeapon, vShift, vTarget, vAng, vHit))
			{
				Time();
				d.planFail++;
				s_iNextPlan = iTick + kRetry;
				return;
			}
			DebugLog("POGO: plant ang=%.0f/%.0f ms=%.2f", vAng.x, vAng.y, Time());
			s_vAng = vAng, s_vPlanHit = vHit, s_bAir = false, s_iAirT = 0;
			s_iHold = kHold;
		}
		pCmd->buttons |= IN_ATTACK;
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
	const bool bRocket = pWeapon && RocketWeapon(pWeapon);
	if (!g_autoPogo || !MovementKeyOK(g_autoPogoKey, g_autoPogoMode) || !pWeapon || !bRocket && pWeapon->GetWeaponID() != TF_WEAPON_PIPEBOMBLAUNCHER
		|| !pLocal->IsAlive() || pLocal->IsAGhost() || I::EngineVGui->IsGameUIVisible())
	{
		if (s_iHold)
			pCmd->buttons &= ~IN_ATTACK;   // bind let go mid-press: fires with your view, as a normal tap would
		s_iHold = 0, s_iJumpTick = 0, s_iDuckHold = 0, s_bWaitPush = false;
		s_iRkHold = 0, s_iRkFired = 0, s_bRkLate = false;
		s_flLastYaw = G::OriginalCmd.viewangles.y;
		if (!pLocal->IsAlive() || pWeapon && pWeapon->GetWeaponID() != TF_WEAPON_PIPEBOMBLAUNCHER)
			s_iRelease = 0;   // dead / swapped: that sticky isn't ours to time any more
		DiagFlush();
		return;
	}
	s_tDiag.cmds += !bRocket;   // "POGO R:" = the sticky line

	const Vec3 vView = G::OriginalCmd.viewangles;   // where you look (before any silent aim)
	Vec3 vFwd; Math::AngleVectors({ 0.f, vView.y, 0.f }, &vFwd);
	const float flYawRate = std::clamp(Math::NormalizeAngle(vView.y - s_flLastYaw), -15.f, 15.f);   // a flick isn't a turn
	s_flLastYaw = vView.y;

	static gmb::Body q[kPath];
	static bool g[kPath];
	OurPath(pLocal, pCmd, flYawRate, q, g);
	if (bRocket)
		RocketPogo(pLocal, pWeapon, pCmd, q, g, vFwd);
	else
		DemoPogo(pLocal, pWeapon, pCmd, q, g, vFwd);
}
