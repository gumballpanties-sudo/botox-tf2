#include "nospread.h"

#include "nospread_projectile.h"
#include "nospread_hitscan.h"

extern bool g_bPogoOwnsCmd;   // autopogo.cpp: the release sims fly the exact seeded spread, don't undo it

bool CNoSpread::ShouldRun(CTFPlayer* pLocal, CTFWeaponBase* pWeapon)
{
	if (!Vars::Aimbot::General::NoSpread.Value || g_bPogoOwnsCmd
		|| !pWeapon || !pLocal->CanAttack())
		return false;

	return true;
}

void CNoSpread::Run(CTFPlayer* pLocal, CTFWeaponBase* pWeapon, CUserCmd* pCmd)
{
	if (!ShouldRun(pLocal, pWeapon))
		return;

	F::NoSpreadHitscan.Run(pLocal, pWeapon, pCmd);
	F::NoSpreadProjectile.Run(pLocal, pWeapon, pCmd);
}