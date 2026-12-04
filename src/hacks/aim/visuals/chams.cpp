// Player chams + player glow (10-31 rework).
//
// Structure: botox CS:GO hacks/chams/chams.h (material table, ignorez "xqz" variant per slot,
// layer lists drawn in order through the original DrawModelExecute) + Amalgam
// Features/Visuals/{Materials,Chams} (materials from KeyValues through
// IMaterialSystem::CreateMaterial, colour through IVRenderView modulation/blend + $envmaptint/
// $phongtint, override + colour state saved before and restored after every model).
//
// Lives in the aim tree because it needs the aim SDK (IMaterial, KeyValues, CTFPlayer);
// dih's DrawModelExecute hook (visuals.cpp) reaches it through chams_api.h.
//
// Material refcount (the "botox_glow/glow has bad reference count 0" console spam): the old
// code FindMaterial'd its materials without IncrementReferenceCount and then DecRef'd them on
// every level change. Here every material we hold gets exactly one IncrementReferenceCount
// when created/found and exactly one DecrementReferenceCount when released.
#include "../sdk/sdk.h"
#include "../../visuals/chams_api.h"
#include "../../visuals/chams_layers.h"
#include "../../visuals/lsd_chams.h"   // LsdChams_Begin/End: the "lsd" layer
#include "../../visuals/player_stencil.h"   // botox player stencil / internal glow / full-res glow (d3d9 pass)
#include "../../visuals/esp_preview.h"  // EspPreview::Drawing/GhostStream: the preview chams branch below
#include "../../menu/cfg/vars_esp.h"            // g_esx* stencil + inner glow vars (primitives only)
#include "../../menu/cfg/vars_btchams.h"   // g_chamsBacktrack*
#include "../aimbot/backtrack.h"
#include "../../esp/esp_fx.h"   // EspFx_NowMs: one clock for the sound stamp (game thread) and the draw
#include <cmath>
#include <cstring>

void DebugLog(const char* fmt, ...);   // dllmain.cpp
bool Aim_Active();                     // aim.cpp: false = I::/S:: never initialised, chams stays off

extern void* g_matSystem;     // IMaterialSystem (dih, thread.cpp)
extern void* g_modelRender;   // IVModelRender  (dih, thread.cpp)

// ---- settings (dllmain.cpp, saved by config.cpp) ----
extern bool  g_chamsEnable;              // botox "enable enemy chams"
extern bool  g_chamsTeam;                // teammates (TF2 extra, same visible/occluded lists)
extern bool  g_chamsLocalEnable;         // botox "enable local chams"
extern bool  g_chamsRagdolls;
extern float g_chamsSoundDuration;
extern bool  g_chamsSoundFade;
extern float g_chamsSoundMinVolume;
extern float g_chamsSoundMaxDistance;
extern float g_chamsTwoToneThreshold;    // botox m_chams_two_tone_threshold: camera light, cos of facing angle
extern float g_chamsTwoToneEdge;         // botox m_chams_two_tone_edge: cut softness
extern float g_chamsGlassRefract;        // botox m_chams_glass_refract: refraction depth, world units
extern float g_chamsGlassBump;           // botox m_chams_glass_bump: model normal map strength, 0 = smooth
extern char  g_chamsVisibleCfg[ChamsLayers::kCfgLen];
extern char  g_chamsOccludedCfg[ChamsLayers::kCfgLen];
extern char  g_chamsSoundCfg[ChamsLayers::kCfgLen];
extern char  g_chamsTeamVisibleCfg[ChamsLayers::kCfgLen];
extern char  g_chamsTeamOccludedCfg[ChamsLayers::kCfgLen];
extern char  g_chamsWeaponCfg[ChamsLayers::kCfgLen];
extern char  g_chamsArmsCfg[ChamsLayers::kCfgLen];
extern char  g_chamsUberCfg[ChamsLayers::kCfgLen];        // TF2 extra: enemy visible list while ubered / bonked
extern char  g_chamsCloakCfg[ChamsLayers::kCfgLen];       // TF2 extra: enemy visible list while cloaked
extern char  g_chamsTeamUberCfg[ChamsLayers::kCfgLen];    // same pair, teammates
extern char  g_chamsTeamCloakCfg[ChamsLayers::kCfgLen];

extern bool  g_espEnable;                // botox m_players: stencil / inner / full-res glow need it
bool Esp_On();                           // g_espEnable + esp keybind (esp_vars.h); preview keeps plain g_espEnable
extern bool  g_glowEnable;               // botox "player glow"
extern float g_glowVisColor[4];
extern float g_glowInvisColor[4];
extern int   g_glowStyle;                // 0 soft glow, 1 outline
extern bool  g_glowWave;                 // botox "accent wave" on the halo: timed sweep per player
extern float g_glowWaveColor[4];
extern float g_glowWaveSpeed;
extern float g_glowWaveStrength;
extern float g_glowSize;                 // 1..10 soft blur / 1..6 outline px
extern bool  g_espBuildings, g_espBldTeam, g_espBldTeamOwnOnly;   // esp_vars.h: which buildings the esp rows draw

namespace
{
	// ---- vtable slots, each verified against Amalgam x64 TF2 (Aletherium-main/Amalgam/src) ----
	// IMaterialSystem: SDK/Definitions/Interfaces/IMaterialSystem.h:425-426, CreateMaterial is the
	// slot right before FindMaterial; FindMaterial 71 is flipmath.h matFindMaterial (live in this tree).
	constexpr int kMatSysCreateMaterial = 70;
	constexpr int kMatSysFindMaterial   = 71;
	// IVModelRender: SDK/Definitions/Interfaces/IVModelRender.h: DrawModel 0, ForcedMaterialOverride 1,
	// DrawModelExecute 19 (dih's hook slot), GetMaterialOverride 25.
	constexpr int kMdlForcedMaterialOverride = 1;
	constexpr int kMdlGetMaterialOverride    = 25;
	// ModelRenderInfo_t (public/engine/ivmodelrender.h, x64): flags +0x40 (entity_index +0x44 is what
	// visuals.cpp already reads). Depth-only passes must never get chams (botox studio_depth_pass_flags).
	constexpr int kInfoFlags = 0x40;
	constexpr int kDepthPassFlags = 0x08000000 /*STUDIO_SSAODEPTHTEXTURE*/ | 0x40000000 /*STUDIO_SHADOWDEPTHTEXTURE*/;

	// IMaterialVar, Amalgam SDK/Definitions/Main/IMaterialVar.h declaration order through the
	// SetVecValue overload group (MSVC lays an overload group out as a block, so the group is
	// declared exactly as the engine header has it). Amalgam Materials.cpp:271 calls the 3-float
	// SetVecValue on TF2 x64 through this same declaration. aim/sdk/defs.h only forward-declares it.
	class ChamsMatVar
	{
	public:
		virtual void* GetTextureValue() = 0;
		virtual const char* GetName() const = 0;
		virtual unsigned short GetNameAsSymbol() const = 0;
		virtual void SetFloatValue(float val) = 0;
		virtual void SetIntValue(int val) = 0;
		virtual void SetStringValue(char const* val) = 0;
		virtual char const* GetStringValue() const = 0;
		virtual void SetFourCCValue(unsigned long type, void* pData) = 0;
		virtual void GetFourCCValue(unsigned long* type, void** ppData) = 0;
		virtual void SetVecValue(float const* val, int numcomps) = 0;
		virtual void SetVecValue(float x, float y) = 0;
		virtual void SetVecValue(float x, float y, float z) = 0;
		virtual void SetVecValue(float x, float y, float z, float w) = 0;
	};

	template <typename R, typename... A>
	R VCallAt(void* p, int idx, A... a)
	{
		return reinterpret_cast<R(__fastcall*)(void*, A...)>((*reinterpret_cast<void***>(p))[idx])(p, a...);
	}

	void ForceMaterial(IMaterial* pMat, int iType = 0 /*OVERRIDE_NORMAL*/)
	{
		if (o_ForcedMaterialOverride) o_ForcedMaterialOverride(g_modelRender, pMat, iType);   // past our own hook
		else VCallAt<void>(g_modelRender, kMdlForcedMaterialOverride, pMat, iType);
	}

	// ---- material table (botox impl_t::m_materials[index][ignorez]) ----
	// No IMaterialVar* kept here: a material reload rebuilds the var array (the IncRef keeps the
	// IMaterial, not its vars), and a held var then crashes in SetVecValue (crash.log 11-09
	// DrawLayers / GlowPasses_SEH, garbage vtable). FindVar at use, like visuals.cpp does.
	struct Mat
	{
		IMaterial*   pMat = nullptr;
	};
	Mat  s_mats[ChamsLayers::Count][2];
	int  s_buildIndex = 1;                 // next material to build (Original = 0 needs none)
	int  s_lastBuildFrame = -1;
	bool s_built = false;
	bool s_loggedBuilt = false;

	ChamsMatVar* FindVar(IMaterial* p, const char* name)
	{
		bool bFound = false;
		auto pVar = p->FindVar(name, &bFound, false);
		return bFound ? reinterpret_cast<ChamsMatVar*>(pVar) : nullptr;
	}

	// Amalgam CMaterials::Create + botox from_keyvalues: KeyValues -> CreateMaterial -> one IncRef.
	// KeyValues sigs (defs.cpp) checked against the installed engine.dll 10-31: both unique, and
	// LoadFromBuffer(char*) calls the CUtlBuffer overload that references "#include"/"#base".
	IMaterial* CreateFromVMT(const char* name, const char* vmt)
	{
		// KeyValues ctor + LoadFromBuffer are aim signatures (defs.cpp), resolved in Aim_Init.
		// Not loaded / ctor sig missed = uninit KeyValues (crash.log 11-10 20:03, read 0x0 on the
		// inject PollThread via Glow_LevelInit). LoadFromBuffer missing = Call returns false below.
		if (!Aim_Active() || !KeyValues::Available()) return nullptr;
		auto kv = new KeyValues(name);
		if (!kv->LoadFromBuffer(name, vmt))
		{
			DebugLog("chams: KeyValues::LoadFromBuffer failed for %s", name);
			delete kv;
			return nullptr;
		}
		// CreateMaterial takes ownership of kv (the material keeps it), botox/Amalgam both rely on it.
		auto pMat = VCallAt<IMaterial*>(g_matSystem, kMatSysCreateMaterial, name, kv);
		if (!pMat || pMat->IsErrorMaterial())
		{
			DebugLog("chams: CreateMaterial failed for %s (%p)", name, (void*)pMat);
			return nullptr;
		}
		pMat->IncrementReferenceCount();
		return pMat;
	}

	// botox make_variants: the depth/fog flags are appended per variant, never inside `body`
	// (FindKey returns the first match -- a duplicate would win).
	void MakeVariants(int index, const char* name, const char* shader, const char* body)
	{
		static const char* const kFlags[2] = {
			"\t\"$ignorez\" \"0\"\n\t\"$znearer\" \"0\"\n\t\"$nofog\" \"0\"\n",
			"\t\"$ignorez\" \"1\"\n\t\"$znearer\" \"1\"\n\t\"$nofog\" \"1\"\n" };
		for (int v = 0; v < 2; ++v)
		{
			char sName[64], sVMT[1024];
			sprintf_s(sName, "botox_chams_%s%s", name, v ? "_xqz" : "");
			sprintf_s(sVMT, "\"%s\"\n{\n%s\t\"$model\" \"1\"\n%s}\n", shader, body, kFlags[v]);
			s_mats[index][v].pMat = CreateFromVMT(sName, sVMT);
		}
	}

	// Shader chams carriers (11-11, Atlas-TF2 style): the look is fx_cham_ps[index], swapped in by the DIP detour
	// (lsd_chams.cpp DrawCham), so every slot is the same plain vertexlit white -- a shader that exists at every
	// graphics setting and brings normals + the ambient cube. The old envmap / phong / bump materials changed
	// look (or went flat white) with mat_phong / mat_specular / shader detail. Damascus keeps its texture (s0).
	void BuildOne(int index)
	{
		using namespace ChamsLayers;
		if (index == Lsd)   // botox case 11 carrier: flat white, the DIP detour swaps in the lsd shaders
			MakeVariants(Lsd, "lsd", "UnlitGeneric", "\t\"$basetexture\" \"vgui/white\"\n");
		else if (IsShader(index))
			MakeVariants(index, kNames[index], "VertexLitGeneric",
				index == Damascus ? "\t\"$basetexture\" \"models/player/shared/ice_player\"\n"
				: index == Wireframe || index == Network ? "\t\"$basetexture\" \"white\"\n\t\"$wireframe\" \"1\"\n"
				: "\t\"$basetexture\" \"white\"\n");
	}

	// botox create(): one material per frame on the render path (never off-thread), so the first
	// enable costs no visible hitch.
	void BuildStep()
	{
		if (s_built || !g_matSystem) return;
		const int frame = I::GlobalVars ? I::GlobalVars->framecount : s_lastBuildFrame + 1;
		if (frame == s_lastBuildFrame) return;
		s_lastBuildFrame = frame;

		BuildOne(s_buildIndex);
		if (++s_buildIndex >= ChamsLayers::Count)
		{
			s_built = true;
			if (!s_loggedBuilt)
			{
				int n = 0;
				for (auto& v : s_mats) for (auto& m : v) n += m.pMat != nullptr;
				DebugLog("chams: materials built (%d/%d variants)", n, 2 * (ChamsLayers::Count - 3));   // original + two tone + glass have none
				s_loggedBuilt = true;
			}
		}
	}

	IMaterial* GetMat(int index, bool ignorez)
	{
		if (index <= ChamsLayers::Original || index >= ChamsLayers::Count) return nullptr;
		BuildStep();
		return s_mats[index][ignorez ? 1 : 0].pMat;
	}

	// ---- colour (Amalgam CMaterials::SetColor + botox apply_color) ----
	void SetModulation(const float c[4], float alphaScale)
	{
		I::RenderView->SetColorModulation(c);
		I::RenderView->SetBlend(c[3] * alphaScale);
	}

	// one model draw through the original DrawModelExecute, optionally on other bones
	struct DrawCtx
	{
		ChamsDrawFn fn; void* rcx; const void* pState; const void* pInfo; const void* pBones;
		IMaterial* pOrigMat; int iOrigType;   // the override the engine had up (uber material), "original" keeps it
		void Draw(const void* pOtherBones = nullptr) const { fn(rcx, pState, pInfo, pOtherBones ? pOtherBones : pBones); }
	};

	// botox draw_layers: each slot is one full model draw under its material + colour.
	// Returns true when at least one draw happened.
	bool DrawLayers(const ChamsLayers::List& l, bool ignorez, float alphaScale, const DrawCtx& ctx, const void* pBones = nullptr)
	{
		bool bDrew = false;
		for (int i = 0; i < l.used; ++i)
		{
			const int index = l.slots[i];
			const float* c = l.colors[i];
			if (index == ChamsLayers::Original)
			{
				SetModulation(c, alphaScale);
				ForceMaterial(ctx.pOrigMat, ctx.iOrigType);
				if (c[3] * alphaScale > 0.f) { ctx.Draw(pBones); bDrew = true; }
				continue;
			}
			if (index == ChamsLayers::TwoTone)
			{
				const float* d = l.darks[i];
				const float light[4] = { c[0], c[1], c[2], c[3] * alphaScale };
				const float dark[4]  = { d[0], d[1], d[2], d[3] * alphaScale };
				const float alpha = light[3] > dark[3] ? light[3] : dark[3];
				if (alpha <= 0.f) continue;
				// own materials keep the model's normal maps + lighting constants bound; blend < 1 = engine draws translucent,
				// any colour under 255 counts (DIP blends per pixel with the picked alphas, blend value itself unused)
				const bool bTranslucent = light[3] < 1.f || dark[3] < 1.f;
				static const float kWhite[4] = { 1.f, 1.f, 1.f, 1.f };
				ForceMaterial(nullptr);
				SetModulation(kWhite, bTranslucent ? (alpha < 0.99f ? alpha : 0.99f) : 1.f);
				TwoToneChams_Begin(light, dark, g_chamsTwoToneThreshold, g_chamsTwoToneEdge, ignorez);
				ctx.Draw(pBones);
				TwoToneChams_End();
				bDrew = true;
				continue;
			}
			if (index == ChamsLayers::Glass)
			{
				const float tint[4] = { c[0], c[1], c[2], c[3] * alphaScale };
				if (tint[3] <= 0.f) continue;
				// own materials = engine binds the normal map; blend < 1 = engine draws translucent (two tone)
				static const float kWhite[4] = { 1.f, 1.f, 1.f, 1.f };
				ForceMaterial(nullptr);
				SetModulation(kWhite, tint[3] < 1.f ? (tint[3] < 0.99f ? tint[3] : 0.99f) : 1.f);
				GlassChams_Begin(tint, g_chamsGlassRefract, g_chamsGlassBump, ignorez);
				ctx.Draw(pBones);
				GlassChams_End();
				bDrew = true;
				continue;
			}
			IMaterial* pMat = GetMat(index, ignorez);
			if (!pMat) continue;
			SetModulation(c, alphaScale);
			ForceMaterial(pMat);
			const float flTime = I::GlobalVars ? I::GlobalVars->realtime : 0.f;
			if (index == ChamsLayers::Lsd)
			{
				LsdChams_Begin(flTime, c[3] * alphaScale);
				ctx.Draw(pBones);
				LsdChams_End();
			}
			else
			{
				const float color[4] = { c[0], c[1], c[2], c[3] * alphaScale };
				ShaderChams_Begin(index, color, flTime, ignorez);
				ctx.Draw(pBones);
				ShaderChams_End();
			}
			bDrew = true;
		}
		ForceMaterial(nullptr);
		return bDrew;
	}

	// ---- config lists: cfg string (config.cpp STR) -> parsed list, re-parsed only on change ----
	struct CfgList
	{
		const char* pCfg;
		char seen[ChamsLayers::kCfgLen] = { '\x01' };   // never equal to any real cfg on first sync
		ChamsLayers::List list = {};
		const ChamsLayers::List& Get()
		{
			if (strcmp(seen, pCfg) != 0)
			{
				ChamsLayers::Parse(pCfg, list);
				strcpy_s(seen, pCfg);
			}
			return list;
		}
	};
	CfgList s_visible{ g_chamsVisibleCfg }, s_occluded{ g_chamsOccludedCfg }, s_backtrack{ g_chamsBacktrackCfg },
	        s_sound{ g_chamsSoundCfg }, s_teamVisible{ g_chamsTeamVisibleCfg }, s_teamOccluded{ g_chamsTeamOccludedCfg },
	        s_weapon{ g_chamsWeaponCfg }, s_arms{ g_chamsArmsCfg },
	        s_uber{ g_chamsUberCfg }, s_cloak{ g_chamsCloakCfg },
	        s_teamUber{ g_chamsTeamUberCfg }, s_teamCloak{ g_chamsTeamCloakCfg };

	// ---- backtrack ghosts: botox draw_model_execute.cpp:240-340 draw_backtrack_records ----
	float s_btFade[65] = {};   // botox ImAnimationHelper per model + entity: 0..1, 2 * dt * (+-2)

	bool HasSlot(const ChamsLayers::List& l, int index)
	{
		for (int i = 0; i < l.used; ++i)
			if (l.slots[i] == index) return true;
		return false;
	}

	void DrawBacktrack(CTFPlayer* pPlayer, int entIdx, const ChamsLayers::List& l, const DrawCtx& ctx)
	{
		if (entIdx <= 0 || entIdx > 64)
			return;

		float& flFade = s_btFade[entIdx];
		auto Animate = [&](bool bIn) { flFade = std::clamp(flFade + 2.f * I::GlobalVars->absoluteframetime * (bIn ? 2.f : -2.f), 0.f, 1.f); return flFade; };
		auto DrawRecord = [&](const TickRecord* r, float flAlpha) { if (r && flAlpha > 0.f) DrawLayers(l, g_chamsBacktrackXqz, flAlpha, ctx, r->m_aBones); };

		// records are network pose, the model is interpolated behind it: newer ones would draw in front
		const float flModel = F::Backtrack.ModelTime();
		const Vec3 vLive = pPlayer->GetAbsOrigin();

		switch (g_chamsBacktrackType)
		{
		case 0:
			if (auto pOldest = F::Backtrack.OldestRecord(pPlayer); pOldest && pOldest->m_flSimTime <= flModel)
				DrawRecord(pOldest, Animate(pOldest->m_vOrigin.DistToSqr(vLive) > 9.f));
			break;
		case 1:
		{
			auto pOldest = F::Backtrack.OldestRecord(pPlayer);
			auto pList = F::Backtrack.GetRecords(entIdx);
			if (!pOldest || !pList)
				break;

			const float flAlpha = Animate(pOldest->m_vOrigin.DistToSqr(vLive) > 9.f);

			static const TickRecord* aRanked[CBacktrack::kMaxRecords];
			int nRanked = 0;
			for (int i = 0; i < F::Backtrack.Count(); i++)
				if (pList[i].m_flSimTime <= flModel && F::Backtrack.Usable(pPlayer, pList[i].m_flSimTime))
					aRanked[nRanked++] = &pList[i];
			std::sort(aRanked, aRanked + nRanked, [](const TickRecord* a, const TickRecord* b) { return a->m_flSimTime > b->m_flSimTime; });

			// ghost cap thins, never shortens: newest + oldest always, rest evenly spaced, oldest drawn first
			const int iMax = std::clamp(g_chamsBacktrackMaxGhosts, 2, CBacktrack::kMaxRecords);
			const int iDrawn = nRanked < iMax ? nRanked : iMax;
			for (int pick = iDrawn - 1; pick >= 0; --pick)
			{
				const int i = iDrawn > 1 ? int(float(pick) * float(nRanked - 1) / float(iDrawn - 1) + 0.5f) : 0;
				const float flTick = g_chamsBacktrackGradient && nRanked > 1 ? 1.f - float(i) / float(nRanked - 1) : 1.f;
				DrawRecord(aRanked[i], flAlpha * flTick);
			}
			break;
		}
		case 2:
			// botox draws g_ctx.m_record on every enemy model (other models on the target's bones);
			// here only on the player that owns it. Fades in while attack is held.
			if (F::Backtrack.m_pTarget && F::Backtrack.Owns(entIdx, F::Backtrack.m_pTarget) && G::LastUserCmd)
				DrawRecord(F::Backtrack.m_pTarget, Animate(G::LastUserCmd->buttons & IN_ATTACK));
			break;
		}
	}

	// set while Chams_RenderCloaked force-draws a fully cloaked spy (m_flInvisibility zeroed for the draw)
	CBaseEntity* s_cloakForced = nullptr;

	// ---- sound chams stamps (botox sound_esp m_last_sound / m_origin) ----
	float s_soundMs[65] = {};
	float s_soundOrigin[65][3] = {};

	float SoundAlphaFor(int entIdx, const Vec3& vLocal)
	{
		if (entIdx <= 0 || entIdx > 64 || s_soundMs[entIdx] <= 0.f) return 0.f;
		if (g_chamsSoundMaxDistance > 0.f)
		{
			const float* o = s_soundOrigin[entIdx];
			const Vec3 vSound(o[0], o[1], o[2]);
			if ((vSound - vLocal).Length() > g_chamsSoundMaxDistance) return 0.f;
		}
		return ChamsLayers::SoundAlpha((EspFx_NowMs() - s_soundMs[entIdx]) / 1000.f, g_chamsSoundDuration, g_chamsSoundFade);
	}

	// ---- entity classification ----
	// Amalgam CBaseEntity::IsWearable set (+ CTFWearableItem, CEconWearable): canteen and the
	// engineer PDA expansions are wearables too
	bool IsWearableClass(ETFClassID id)
	{
		switch (id)
		{
		case ETFClassID::CTFWearable: case ETFClassID::CTFWearableItem: case ETFClassID::CTFWearableDemoShield:
		case ETFClassID::CTFWearableRazorback: case ETFClassID::CTFWearableRobotArm: case ETFClassID::CTFWearableLevelableItem:
		case ETFClassID::CTFWearableCampaignItem: case ETFClassID::CEconWearable: case ETFClassID::CTFPowerupBottle:
		case ETFClassID::CTFWeaponPDAExpansion_Dispenser: case ETFClassID::CTFWeaponPDAExpansion_Teleporter:
			return true;
		default:
			return false;
		}
	}

	// hats and the gun a player holds draw as their own entities; they take the owner's chams.
	// Owner must also be the move parent (attached): a rocket is owned by its shooter, and its
	// model sits under models/weapons/ too, but it flies free.
	CTFPlayer* OwnerPlayer(CBaseEntity* pEnt, const char* modelName)
	{
		const bool bWeaponModel = modelName && (strstr(modelName, "/weapons/") || strstr(modelName, "/c_models/"));
		if (!IsWearableClass(pEnt->GetClassID()) && !bWeaponModel)
			return nullptr;
		// c_baseentity.cpp: RecvPropInt(RECVINFO_NAME(m_hNetworkMoveParent, moveparent)) -- same handle encoding as m_hOwnerEntity
		static const int nMoveParentOff = U::NetVars.GetNetVar("CBaseEntity", "moveparent");
		if (nMoveParentOff <= 0)
			return nullptr;
		const unsigned uMoveParent = *reinterpret_cast<unsigned*>(reinterpret_cast<uintptr_t>(pEnt) + nMoveParentOff);
		const unsigned uOwner = *reinterpret_cast<unsigned*>(&pEnt->m_hOwnerEntity());
		if (uMoveParent != uOwner)
			return nullptr;
		auto pOwner = I::ClientEntityList->GetClientEntityFromHandle(pEnt->m_hOwnerEntity());
		if (!pOwner) return nullptr;
		auto pOwnerEnt = pOwner->As<CBaseEntity>();
		return pOwnerEnt->IsPlayer() ? pOwnerEnt->As<CTFPlayer>() : nullptr;
	}

	bool s_loggedDraw = false, s_loggedAttach = false, s_loggedCloak = false;
}

void Chams_ReleaseMaterials()
{
	// Amalgam CMaterials::Remove: one DecRef per IncRef, then let the engine drop it so the next
	// map's CreateMaterial with the same name is not a duplicate.
	for (int i = 0; i < ChamsLayers::Count; ++i)
	{
		for (int v = 0; v < 2; ++v)
		{
			Mat& m = s_mats[i][v];
			if (m.pMat)
			{
				m.pMat->DecrementReferenceCount();
				m.pMat->DeleteIfUnreferenced();
			}
			m = Mat{};
		}
	}
	s_built = false;
	s_buildIndex = 1;
	s_lastBuildFrame = -1;
	for (auto& t : s_soundMs) t = 0.f;
}

// esp.cpp's sound gate + sound arrows (botox g_sound_esp m_last_sound / m_origin): false = never heard
bool Chams_SoundStamp(int entindex, float& ms, float* origin)
{
	if (entindex <= 0 || entindex > 64 || s_soundMs[entindex] <= 0.f)
		return false;
	ms = s_soundMs[entindex];
	origin[0] = s_soundOrigin[entindex][0]; origin[1] = s_soundOrigin[entindex][1]; origin[2] = s_soundOrigin[entindex][2];
	return true;
}

void Chams_OnSound(int entindex, float volume, const float* origin)
{
	if (entindex <= 0 || entindex > 64 || !origin || volume < g_chamsSoundMinVolume)
		return;
	s_soundOrigin[entindex][0] = origin[0];
	s_soundOrigin[entindex][1] = origin[1];
	s_soundOrigin[entindex][2] = origin[2];
	s_soundMs[entindex] = EspFx_NowMs();
}

bool Chams_BacktrackActive()
{
	return g_chamsEnable && s_backtrack.Get().used;
}

bool Chams_AnyActive()
{
	if (EspPreview::Drawing()) return true;   // the preview model always takes the chams branch: it stamps the stencil
	if (g_espEnable && g_glowEnable) return true;
	if (g_chamsEnable && (s_visible.Get().used || s_occluded.Get().used || s_backtrack.Get().used || s_sound.Get().used)) return true;
	if (g_chamsTeam && (s_teamVisible.Get().used || s_teamOccluded.Get().used)) return true;
	if (g_chamsEnable && (s_uber.Get().used || s_cloak.Get().used)) return true;
	if (g_chamsTeam && (s_teamUber.Get().used || s_teamCloak.Get().used)) return true;
	if (g_chamsLocalEnable && (s_weapon.Get().used || s_arms.Get().used)) return true;
	return false;
}

bool Chams_DrawModel(ChamsDrawFn fnOriginal, void* rcx, const void* pState, const void* pInfo, const void* pBones,
                     int entIdx, const char* modelName, int vmKind)
{
	if (!Aim_Active() || !g_modelRender || !g_matSystem || !pInfo || !pBones || !I::RenderView)
		return false;
	if (*reinterpret_cast<const int*>(reinterpret_cast<const uint8_t*>(pInfo) + kInfoFlags) & kDepthPassFlags)
		return false;

	// someone else's override is live (TF2's own glow outline pass, a depth pass): leave it alone.
	// Except TF2's uber material: an ubered player's hats + gun draw under it (tf_item_wearable.cpp /
	// tf_weaponbase.cpp InternalDrawModel), so without this they never got chams. Restore puts it back.
	IMaterial* pOrigMat = nullptr; int iOrigType = 0;
	VCallAt<void>(g_modelRender, kMdlGetMaterialOverride, &pOrigMat, &iOrigType);
	if (pOrigMat)
	{
		const char* sOrig = pOrigMat->GetName();
		if (!sOrig || !strstr(sOrig, "invulnfx"))
			return false;
	}

	// ---- esp preview: EspPreview::Paint() draws a fake CBaseFlex into its own target, same hook,
	// pInfo's entity_index is not real. Unlike the live path below (no stencil -- Glow_Render marks
	// the real scene separately, after the fact), the preview model draws once, so it has to stamp
	// its own stencil ref 2 here for Glow_RenderPreview (chams.cpp "player glow" section) to read
	// back off the preview target's depth-stencil. Menu has no local player: must return before pLocal.
	if (EspPreview::Drawing())
	{
		const DrawCtx ctx{ fnOriginal, rcx, pState, pInfo, pBones, pOrigMat, iOrigType };

		float aOrigColor[3] = { 1.f, 1.f, 1.f };
		I::RenderView->GetColorModulation(aOrigColor);
		const float flOrigBlend = I::RenderView->GetBlend();
		auto Restore = [&]()
		{
			ForceMaterial(pOrigMat, iOrigType);
			I::RenderView->SetColorModulation(aOrigColor);
			I::RenderView->SetBlend(flOrigBlend);
		};

		// IMatRenderContext stencil slots 117 enable / 118 fail / 119 zfail / 120 pass / 121 cmp /
		// 122 ref / 123 testmask / 124 writemask (verified, named kMatSysGetRenderContext etc. in the
		// "player glow" section below -- literal 98 here only because that section's named constants
		// are declared after this function in the file). GetRenderContext hands back a ref-counted
		// context we must Release (1) ourselves -- unlike Glow_Render's own rc, covered separately there.
		void* rc = VCallAt<void*>(g_matSystem, 98 /*GetRenderContext*/);
		auto PreviewStencil = [&](int cmp, int pass)
		{
			if (!rc) return;
			VCallAt<void>(rc, 117, true);
			VCallAt<void>(rc, 121, cmp);
			VCallAt<void>(rc, 122, 2);
			VCallAt<void>(rc, 123, 0xFFu);
			VCallAt<void>(rc, 124, 0xFFu);
			VCallAt<void>(rc, 118, 1 /*keep*/);
			VCallAt<void>(rc, 119, 1 /*keep*/);
			VCallAt<void>(rc, 120, pass);
		};

		PreviewStencil(8 /*always*/, 3 /*replace*/);

		if (!g_chamsEnable)
			ctx.Draw();
		else
		{
			// live order minus backtrack (moved to the end, after the stencil switch below):
			// sound at alpha 1 if it has layers, occluded (ignorez), visible (or a plain draw)
			if (s_sound.Get().used) DrawLayers(s_sound.Get(), true, 1.f, ctx);
			if (s_occluded.Get().used) DrawLayers(s_occluded.Get(), true, 1.f, ctx);

			bool bDrewModel = false;
			if (s_visible.Get().used) bDrewModel = DrawLayers(s_visible.Get(), false, 1.f, ctx);
			if (!bDrewModel) ctx.Draw();

			if (s_backtrack.Get().used)
			{
				// ghosts always behind the model: stencil != 2, never written
				PreviewStencil(6 /*notequal*/, 1 /*keep*/);

				// ModelRenderInfo_t::pModel (+0x20, fbbones.h kMriModel) -> studiohdr_t, bones = the
				// live pose this draw already got (pBones): EspPreview's stream, not a real backtrack
				auto pModel = *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(pInfo) + 0x20);
				auto pHdr = pModel && I::ModelInfoClient ? I::ModelInfoClient->GetStudiomodel(reinterpret_cast<const model_t*>(pModel)) : nullptr;
				const int nBones = pHdr ? std::clamp(pHdr->numbones, 0, (int)MAXSTUDIOBONES) : 0;
				const auto* pSrc = reinterpret_cast<const matrix3x4*>(pBones);
				// one buffer per ghost: a queued studio draw may read its bones after the next ghost is built
				static matrix3x4 s_previewGhost[CBacktrack::kMaxRecords][MAXSTUDIOBONES];
				int nGhost = 0;

				const EspPreview::Stream stream = EspPreview::GhostStream();
				const int records = stream.records;

				auto DrawGhost = [&](int i, float alpha)
				{
					if (alpha <= 0.f || nBones <= 0 || nGhost >= CBacktrack::kMaxRecords) return;
					matrix3x4* ghost = s_previewGhost[nGhost++];
					const float shift = static_cast<float>(i + 1) * stream.step;
					memcpy(ghost, pSrc, sizeof(matrix3x4) * nBones);
					for (int b = 0; b < nBones; ++b) ghost[b][1][3] -= shift;   // world -y = screen right
					DrawLayers(s_backtrack.Get(), g_chamsBacktrackXqz, alpha, ctx, ghost);
				};

				if (records > 0)
				{
					if (g_chamsBacktrackType == 1)
					{
						// botox DrawBacktrack case 1: cap thins, never shortens -- newest + oldest
						// always, rest evenly spaced, oldest drawn first
						const int iMax = std::clamp(g_chamsBacktrackMaxGhosts, 2, records);
						const int iDrawn = records < iMax ? records : iMax;
						for (int pick = iDrawn - 1; pick >= 0; --pick)
						{
							const int i = iDrawn > 1 ? int(float(pick) * float(records - 1) / float(iDrawn - 1) + 0.5f) : 0;
							const float flTick = g_chamsBacktrackGradient && records > 1 ? 1.f - float(i) / float(records - 1) : 1.f;
							DrawGhost(i, flTick);
						}
					}
					else
						DrawGhost(records - 1, 1.f);   // type 0 / 2: oldest record only
				}
			}
		}

		if (rc) { VCallAt<void>(rc, 117, false); VCallAt<void>(rc, 1 /*Release*/); }
		Restore();
		return true;
	}

	auto pLocal = H::Entities.GetLocal();
	if (!pLocal)
		return false;

	const DrawCtx ctx{ fnOriginal, rcx, pState, pInfo, pBones, pOrigMat, iOrigType };

	float aOrigColor[3] = { 1.f, 1.f, 1.f };
	I::RenderView->GetColorModulation(aOrigColor);
	const float flOrigBlend = I::RenderView->GetBlend();
	auto Restore = [&]()
	{
		ForceMaterial(pOrigMat, iOrigType);
		I::RenderView->SetColorModulation(aOrigColor);
		I::RenderView->SetBlend(flOrigBlend);
	};

	// ---- local: viewmodel weapon / arms (c_ arms + classic v_ viewmodels, one list) ----
	if (vmKind)
	{
		if (!g_chamsLocalEnable)
			return false;
		const ChamsLayers::List& l = vmKind == 2 ? s_weapon.Get() : s_arms.Get();
		if (!l.used)
			return false;
		DrawLayers(l, false, flOrigBlend, ctx);   // keeps the transparent-viewmodel blend
		Restore();
		return true;
	}

	if (entIdx <= 0)
		return false;
	auto pClient = I::ClientEntityList->GetClientEntity(entIdx);
	if (!pClient)
		return false;
	auto pEnt = pClient->As<CBaseEntity>();

	CTFPlayer* pPlayer = nullptr;
	bool bAttachment = false, bRagdoll = false;
	int iTeam = 0;
	if (pEnt->IsPlayer())
	{
		pPlayer = pEnt->As<CTFPlayer>();
		iTeam = pPlayer->m_iTeamNum();
	}
	else if (pEnt->GetClassID() == ETFClassID::CTFRagdoll)
	{
		if (!g_chamsRagdolls)
			return false;
		static const int nTeamOff = U::NetVars.GetNetVar("CTFRagdoll", "m_iTeam");   // c_tf_player.cpp RecvPropInt(m_iTeam)
		if (nTeamOff <= 0)
			return false;
		iTeam = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(pEnt) + nTeamOff);
		bRagdoll = true;
	}
	else if ((pPlayer = OwnerPlayer(pEnt, modelName)))
	{
		bAttachment = true;
		iTeam = pPlayer->m_iTeamNum();
	}
	else
		return false;

	if (pPlayer == pLocal)
		return false;
	const bool bEnemy = iTeam != pLocal->m_iTeamNum();
	if (bRagdoll && !bEnemy)
		return false;   // botox: enemy ragdolls only

	// TF2 extra: ubered / cloaked swap the visible list. pPlayer is the owner for hats + the held
	// gun, so they follow the body. Cloaked wins (it changes what you see more than uber does).
	const bool bForced = pEnt == s_cloakForced;   // Chams_RenderCloaked: invisibility zeroed for this draw
	const float flInvis = !pPlayer ? 0.f : bForced ? 1.f : pPlayer->GetEffectiveInvisibilityLevel();
	const ChamsLayers::List& lCloak = bEnemy ? s_cloak.Get() : s_teamCloak.Get();
	const ChamsLayers::List& lUber  = bEnemy ? s_uber.Get()  : s_teamUber.Get();
	const ChamsLayers::List* pStateList = flInvis > 0.f && lCloak.used ? &lCloak
		: pPlayer && pPlayer->IsInvulnerable() && lUber.used ? &lUber : nullptr;
	// fully cloaked, no cloaked list: the engine hides the body (c_tf_player.cpp DrawModel), and chams
	// on the hats/gun would float them in the air -- let the engine's own invisible draw happen
	if (flInvis >= 1.f && !pStateList)
		return false;

	const bool bChams = bEnemy ? g_chamsEnable : g_chamsTeam;
	const ChamsLayers::List& lVisible  = pStateList ? *pStateList : bEnemy ? s_visible.Get() : s_teamVisible.Get();
	const ChamsLayers::List& lOccluded = bEnemy ? s_occluded.Get() : s_teamOccluded.Get();
	const bool bLivePlayer = pPlayer && !bAttachment;
	const float flSound = bChams && bEnemy && bLivePlayer && s_sound.Get().used ? SoundAlphaFor(entIdx, pLocal->m_vecOrigin()) : 0.f;
	const bool bDrawVisible = bChams && lVisible.used;
	const bool bDrawOccluded = bChams && lOccluded.used;
	const bool bBacktrack = bChams && bEnemy && bLivePlayer && s_backtrack.Get().used;
	// botox: translucent two tone ghosts lay depth, so they draw after the live model (blend over it, not cut it)
	const bool bBacktrackLate = bBacktrack && !g_chamsBacktrackXqz && HasSlot(s_backtrack.Get(), ChamsLayers::TwoTone);

	if (!bDrawVisible && !bDrawOccluded && !bBacktrack && flSound <= 0.f)
		return bForced;   // forced: true = draw nothing, false would let the hook reveal the spy

	// botox order: sound, backtrack, occluded (all ignorez first), then the model itself
	if (flSound > 0.f)  DrawLayers(s_sound.Get(), true, flSound, ctx);
	if (bBacktrack && !bBacktrackLate) DrawBacktrack(pPlayer, entIdx, s_backtrack.Get(), ctx);
	if (bDrawOccluded)  DrawLayers(lOccluded, true, 1.f, ctx);

	bool bDrewModel = false;
	if (bDrawVisible)
		bDrewModel = DrawLayers(lVisible, false, 1.f, ctx);
	if (!bDrewModel && !bForced)   // forced: the engine would never have drawn this body
	{
		Restore();
		ctx.Draw();
	}

	if (bBacktrackLate) DrawBacktrack(pPlayer, entIdx, s_backtrack.Get(), ctx);

	Restore();

	if (bAttachment && !s_loggedAttach)
	{
		s_loggedAttach = true;
		DebugLog("chams: first hat/weapon chams draw (ent %d, %s, owner %d)", entIdx, modelName ? modelName : "?", pPlayer->entindex());
	}
	if (pStateList && !s_loggedCloak)
	{
		s_loggedCloak = true;
		DebugLog("chams: first %s chams draw (ent %d, forced %d)", pStateList == &lCloak ? "cloaked" : "ubered", entIdx, (int)bForced);
	}
	if (!s_loggedDraw)
	{
		s_loggedDraw = true;
		DebugLog("chams: first chams draw (ent %d, %s, vis %d occ %d)", entIdx, bEnemy ? "enemy" : "team",
			lVisible.used, lOccluded.used);
	}
	return true;
}

namespace
{
	// no C++ unwinding inside: __try (C2712)
	__declspec(noinline) void DrawCloakedSEH(CTFPlayer* pPlayer)
	{
		const float flInvis = pPlayer->m_flInvisibility();
		__try
		{
			s_cloakForced = pPlayer;
			pPlayer->m_flInvisibility() = 0.f;
			pPlayer->DrawModel(0x1 /*STUDIO_RENDER*/);
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			DebugLog("chams: exception in the cloaked draw (ent %d)", pPlayer->entindex());
		}
		pPlayer->m_flInvisibility() = flInvis;
		s_cloakForced = nullptr;
	}
}

// Fully cloaked spies never reach DrawModelExecute (c_tf_player.cpp C_TFPlayer::DrawModel returns 0
// at invisibility >= 1), so the cloaked list draws them here. Amalgam Glow::DrawModel's trick:
// invisibility zeroed for one DrawModel, which comes back through h_DrawModelExecute ->
// Chams_DrawModel (s_cloakForced). Partly cloaked spies are drawn by the engine and swap lists there.
void Chams_RenderCloaked()
{
	const bool bEnemyOn = g_chamsEnable && s_cloak.Get().used, bTeamOn = g_chamsTeam && s_teamCloak.Get().used;
	if (!bEnemyOn && !bTeamOn)
		return;
	if (!Aim_Active() || !g_modelRender || !g_matSystem || !I::RenderView || !I::ClientEntityList)
		return;
	auto pLocal = H::Entities.GetLocal();
	if (!pLocal)
		return;
	for (auto pEntity : H::Entities.GetGroup(EntityEnum::PlayerAll))
	{
		auto pPlayer = pEntity->As<CTFPlayer>();
		if (!pPlayer || pPlayer == pLocal || pPlayer->IsDormant() || !pPlayer->IsAlive() || !pPlayer->ShouldDraw())
			continue;
		if (!(pPlayer->m_iTeamNum() != pLocal->m_iTeamNum() ? bEnemyOn : bTeamOn))   // that team's own cloaked list
			continue;
		if (pPlayer->GetEffectiveInvisibilityLevel() < 1.f || !SDK::IsOnScreen(pPlayer, false))
			continue;
		DrawCloakedSEH(pPlayer);
	}
}

// ==== player glow ====================================================================
// Amalgam Features/Visuals/Glow (CGlow::SetupBegin/Mid/End + RenderMain) on the slot recipe
// fpsoverlay vmglow.cpp proved in this TF2 build:
//   pass 1  every glowing model drawn invisible (blend 0, dev/glow_color) -> stencil 1 on its pixels
//   pass 2  same models drawn in the glow colour into rb1 (ignorez material: through walls)
//   blur    rb1 -> rb2 (BlurFilterX) -> rb1 (BlurFilterY, $bloomamount = blur)
//   halo    rb1 added onto the screen where stencil == 0: pixel-shifted copies (stencil width),
//           plus one straight copy when blurred
// IMatRenderContext slots (session_facts, screenfx.cpp:555): SetRenderTarget 6, GetRenderTarget 7,
// ClearBuffers 12, ClearColor4ub 73, DrawScreenSpaceRectangle 103, SetStencilEnable 117,
// Fail 118, ZFail 119, Pass 120, CompareFunction 121, ReferenceValue 122, TestMask 123, WriteMask 124.
// PushRenderTargetAndViewport (105) CRASHES this build (MSVC overload group) -> Get/SetRenderTarget;
// never Get/SetViewport (stale queued state). IMaterialSystem: GetBackBufferDimensions 31,
// Begin/EndRenderTargetAllocation 82/83, CreateNamedRenderTargetTextureEx 85. ITexture IncRef 10, DecRef 11.
// Menu: style soft = stencil 1 + blur size/3, outline = stencil size px, no blur. This halo is the
// only glow renderer: the old hand-over to player_stencil.cpp's full-res glow (sticky "live" flag,
// needed the esp master on) left frames with neither drawn. The same stencil pass still marks
// visible pixels 2 for the player stencil / internal glow mask.
// RTs are RT_SIZE_FULL_FRAME_BUFFER (Amalgam CGlow::Initialize): the material system remakes them
// on a resolution change, so a resize no longer kills the glow until the next map.
namespace
{
	constexpr int kRcSetRT = 6, kRcGetRT = 7, kRcClearBuffers = 12, kRcClearColor4ub = 73, kRcOverrideDepthEnable = 74, kRcDrawSSRect = 103;
	constexpr int kRcStencilEnable = 117, kRcStencilFail = 118, kRcStencilZFail = 119, kRcStencilPass = 120,
	              kRcStencilCmp = 121, kRcStencilRef = 122, kRcStencilTestMask = 123, kRcStencilWriteMask = 124;
	constexpr int kMatSysBackBufferDims = 31, kMatSysGetBackBufferFormat = 32, kMatSysBeginRTAlloc = 82,
	              kMatSysEndRTAlloc = 83, kMatSysCreateNamedRTEx = 85, kMatSysGetRenderContext = 98;
	constexpr int kTexIncRef = 10, kTexDecRef = 11;
	// Aletherium-main/Amalgam/src/SDK/Definitions/Main/ITexture.h declaration order: GetName 0 ..
	// IncrementReferenceCount 10, DecrementReferenceCount 11 (matches kTexIncRef/kTexDecRef above),
	// SetTextureRegenerator 12, Download 13, GetApproximateVidMemBytes 14, IsError 15. No overload
	// groups above it (AddRef/Release are plain non-virtual inline wrappers), so the slot is exact.
	constexpr int kTexIsError = 15;
	// public/materialsystem/imaterialsystem.h StencilComparisonFunction_t / StencilOperation_t
	constexpr int kStencilEqual = 3, kStencilAlways = 8, kOpKeep = 1, kOpReplace = 3;
	constexpr int kStudioRender = 0x1, kStudioNoShadows = 0x80;   // public/model_types.h

	void*         s_glowRB1 = nullptr, *s_glowRB2 = nullptr;      // ITexture*
	IMaterial*    s_glowMatColor = nullptr, *s_glowMatHalo = nullptr, *s_glowMatBlurX = nullptr, *s_glowMatBlurY = nullptr;
	bool          s_glowBloom = false;      // blury has $bloomamount (found at init; the var itself is looked up per pass)
	bool          s_glowReady = false;
	volatile bool s_glowRendering = false;
	bool          s_glowLoggedDraw = false;

	// esp preview targets + its own halo/blur materials (chams_api.h Glow_PreviewTarget / Glow_RenderPreview).
	// Made once by Glow_PreviewInit (main thread): they must survive GlowRelease() (called on every map's
	// live-glow rebuild); a reinject makes them again under the same names, like rb1/rb2.
	void*         s_previewTarget = nullptr, *s_previewRB1 = nullptr, *s_previewRB2 = nullptr;   // ITexture*
	IMaterial*    s_previewMatHalo = nullptr, *s_previewMatBlurX = nullptr, *s_previewMatBlurY = nullptr;
	bool          s_previewBloom = false;

	struct GlowItem { CBaseEntity* pEnt; float c[4]; };
	std::vector<GlowItem> s_glowItems;

	// mat_dxlevel only changes on restart: fixed for the session
	bool Glow_Dx8() { return I::EngineClient && I::EngineClient->GetDXSupportLevel() < 90; }

	void GlowBackBuffer(int& w, int& h)
	{
		w = h = 0;
		if (g_matSystem) VCallAt<void>(g_matSystem, kMatSysBackBufferDims, &w, &h);
	}

	void GlowStencil(void* rc, bool bOn, int iCmp, int iRef, unsigned uTest, unsigned uWrite, int iFail, int iZFail, int iPass)
	{
		VCallAt<void>(rc, kRcStencilEnable, bOn);
		VCallAt<void>(rc, kRcStencilCmp, iCmp);
		VCallAt<void>(rc, kRcStencilRef, iRef);
		VCallAt<void>(rc, kRcStencilTestMask, uTest);
		VCallAt<void>(rc, kRcStencilWriteMask, uWrite);
		VCallAt<void>(rc, kRcStencilFail, iFail);
		VCallAt<void>(rc, kRcStencilZFail, iZFail);
		VCallAt<void>(rc, kRcStencilPass, iPass);
	}

	void GlowSSRect(void* rc, IMaterial* pMat, int dx, int dy, int w, int h)
	{
		using F = void(__fastcall*)(void*, void*, int, int, int, int, float, float, float, float, int, int, void*, int, int);
		((F)(*reinterpret_cast<void***>(rc))[kRcDrawSSRect])(rc, pMat, dx, dy, w, h, 0.f, 0.f, float(w - 1), float(h - 1), w, h, nullptr, 1, 1);
	}

	void GlowDrawAll(bool bColour)
	{
		s_glowRendering = true;
		for (auto& it : s_glowItems)
		{
			if (bColour)
			{
				I::RenderView->SetColorModulation(it.c);
				I::RenderView->SetBlend(it.c[3]);
			}
			if (it.pEnt->IsPlayer())
			{
				// Amalgam CGlow::DrawModel: a cloaked spy still gets a full silhouette
				auto pPlayer = it.pEnt->As<CTFPlayer>();
				const float flInvis = pPlayer->m_flInvisibility();
				pPlayer->m_flInvisibility() = 0.f;
				it.pEnt->DrawModel(kStudioRender | kStudioNoShadows);
				pPlayer->m_flInvisibility() = flInvis;
			}
			else
				it.pEnt->DrawModel(kStudioRender | kStudioNoShadows);
		}
		s_glowRendering = false;
	}

	// no C++ unwinding inside: __try (C2712)
	// bHalo = the material system glow (pass 2 + blur + halo); bVisMark = also mark the pixels the
	// player is visible on with stencil 2 (z-tested, invisible draw) for player_stencil.cpp's mask.
	// pRB1/pRB2 + the halo/blur materials are parameters (not the module statics) so Glow_RenderPreview
	// can run the exact same passes against the preview target's own RTs/materials.
	// false = faulted: the CALLER decides what goes off (a preview fault used to drop the live s_glowReady).
	__declspec(noinline) bool GlowPasses_SEH(void* rc, int w, int h, int iStencil, float flBlur, bool bHalo, bool bVisMark,
	                                          void* pRB1, void* pRB2, IMaterial* pMatHalo, IMaterial* pMatBlurX, IMaterial* pMatBlurY)
	{
		__try
		{
			float aColor[3] = { 1.f, 1.f, 1.f };
			I::RenderView->GetColorModulation(aColor);
			const float flBlend = I::RenderView->GetBlend();
			IMaterial* pOrigMat = nullptr; int iOrigType = 0;
			VCallAt<void>(g_modelRender, kMdlGetMaterialOverride, &pOrigMat, &iOrigType);
			const float aWhite[3] = { 1.f, 1.f, 1.f };

			// SetupBegin: silhouette -> stencil 1, nothing visible (blend 0)
			ForceMaterial(s_glowMatColor);
			I::RenderView->SetBlend(0.f);
			I::RenderView->SetColorModulation(aWhite);
			GlowStencil(rc, true, kStencilAlways, 1, 0x0, 0xFF, kOpKeep, kOpReplace, kOpReplace);
			GlowDrawAll(false);
			if (bVisMark)
			{
				// botox mask: red = stencil 2..127 (visible), green = 1 (occluded). Depth-tested: only
				// the pixels nothing covers pass, and those become 2. Same dev/glow_color + blend 0 as pass 1
				// (the one draw proven invisible here, dx8 included) with the depth test forced on and the
				// write off: sdk2013 glow_outline_effect.cpp:170 OverrideDepthEnable(true, false), its own
				// z-tested ref-2 pass. Was the Flat chams carrier: since the 11-11 shader-carrier rework that
				// is an opaque VertexLitGeneric for the DIP swap, blend 0 did nothing there and every glow
				// model painted flat white (dx8).
				VCallAt<void>(rc, kRcOverrideDepthEnable, true, false);
				GlowStencil(rc, true, kStencilAlways, 2, 0x0, 0xFF, kOpKeep, kOpKeep, kOpReplace);
				GlowDrawAll(false);
				VCallAt<void>(rc, kRcOverrideDepthEnable, false, false);
			}
			if (!bHalo)
			{
				VCallAt<void>(rc, kRcStencilEnable, false);
				I::RenderView->SetColorModulation(aColor);
				I::RenderView->SetBlend(flBlend);
				ForceMaterial(pOrigMat, iOrigType);
				return true;
			}

			// SetupMid: coloured models into rb1
			VCallAt<void>(rc, kRcStencilEnable, false);
			void* pSavedRT = VCallAt<void*>(rc, kRcGetRT);
			VCallAt<void>(rc, kRcSetRT, pRB1);
			VCallAt<void>(rc, kRcClearColor4ub, (unsigned char)0, (unsigned char)0, (unsigned char)0, (unsigned char)0);
			VCallAt<void>(rc, kRcClearBuffers, true, false, false);
			GlowDrawAll(true);
			VCallAt<void>(rc, kRcSetRT, pSavedRT);

			// SetupEnd
			ChamsMatVar* pBloom = flBlur > 0.f && pMatBlurY ? FindVar(pMatBlurY, "$bloomamount") : nullptr;   // fresh: see Mat
			if (pBloom)
			{
				pBloom->SetFloatValue(flBlur);
				VCallAt<void>(rc, kRcSetRT, pRB2);
				GlowSSRect(rc, pMatBlurX, 0, 0, w, h);
				VCallAt<void>(rc, kRcSetRT, pRB1);
				GlowSSRect(rc, pMatBlurY, 0, 0, w, h);
				VCallAt<void>(rc, kRcSetRT, pSavedRT);
			}

			GlowStencil(rc, true, kStencilEqual, 0, 0xFF, 0x0, kOpKeep, kOpKeep, kOpKeep);
			I::RenderView->SetBlend(1.f);
			I::RenderView->SetColorModulation(aWhite);
			if (iStencil > 0)
			{
				const int iSide = (iStencil + 1) / 2, iCorner = iStencil / 2;
				GlowSSRect(rc, pMatHalo, -iSide, 0, w, h);
				GlowSSRect(rc, pMatHalo, 0, -iSide, w, h);
				GlowSSRect(rc, pMatHalo, iSide, 0, w, h);
				GlowSSRect(rc, pMatHalo, 0, iSide, w, h);
				if (iCorner)
				{
					GlowSSRect(rc, pMatHalo, -iCorner, -iCorner, w, h);
					GlowSSRect(rc, pMatHalo, iCorner, iCorner, w, h);
					GlowSSRect(rc, pMatHalo, iCorner, -iCorner, w, h);
					GlowSSRect(rc, pMatHalo, -iCorner, iCorner, w, h);
				}
			}
			if (flBlur > 0.f)
				GlowSSRect(rc, pMatHalo, 0, 0, w, h);
			VCallAt<void>(rc, kRcStencilEnable, false);

			I::RenderView->SetColorModulation(aColor);
			I::RenderView->SetBlend(flBlend);
			ForceMaterial(pOrigMat, iOrigType);
			return true;
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			s_glowRendering = false;
			return false;
		}
	}

	void GlowRelease()
	{
		s_glowReady = false;
		auto Drop = [](IMaterial*& p) { if (p) { p->DecrementReferenceCount(); p->DeleteIfUnreferenced(); p = nullptr; } };
		Drop(s_glowMatHalo); Drop(s_glowMatBlurX); Drop(s_glowMatBlurY);
		if (s_glowMatColor) { s_glowMatColor->DecrementReferenceCount(); s_glowMatColor = nullptr; }   // engine's, never deleted
		s_glowBloom = false;
		if (s_glowRB1) { VCallAt<void>(s_glowRB1, kTexDecRef); s_glowRB1 = nullptr; }
		if (s_glowRB2) { VCallAt<void>(s_glowRB2, kTexDecRef); s_glowRB2 = nullptr; }
	}
}

namespace
{
	void Rgba(float out[4], const float* c) { for (int k = 0; k < 4; k++) out[k] = c[k]; }

	// stencil outline accent wave (botox m_players_stencil_wave): c12 / c13. real time keeps moving in
	// pause; phase kept in 0..1 so float precision never runs out
	void OutlineWaveParams(PlayerStencilSettings& st)
	{
		st.outlineWave[0] = st.outlineWave[1] = st.outlineWave[2] = st.outlineWave[3] = 0.f;
		if (!g_esxStencilWave) return;
		const float now = I::GlobalVars ? I::GlobalVars->realtime : 0.f;
		const float phase = fmodf(now * g_esxStencilWaveSpeed, 1.f);
		st.outlineWave[0] = 1.f;
		st.outlineWave[1] = phase < 0.f ? phase + 1.f : phase;
		st.outlineWave[2] = 1.f / std::clamp(g_esxStencilWaveSize, 0.05f, 4.f);
		st.outlineWave[3] = std::clamp(g_esxStencilWaveStrength, 0.f, 1.f);
		Rgba(st.outlineWaveColor, g_esxStencilWaveColor);
		const float angle = g_esxStencilWaveAngle * 0.017453293f;   // c14.zw
		st.waveAngle[2] = cosf(angle);
		st.waveAngle[3] = sinf(angle);
	}

	// wave anchor boxes (botox player_stencil run()): ndc hull bounds of every glow player, wave phase
	// offset by entindex so they don't flash together. A corner behind the camera = no box for that player
	// bPlayersOnly false = every item (building glow: s_glowItems holds the buildings then)
	void StencilBoxes(PlayerStencilSettings& st, bool bGlowAnchor, bool bOutlineAnchor, bool bPlayersOnly = true)
	{
		st.waveAnchor[0] = st.waveAnchor[1] = st.waveAnchor[2] = 0.f;
		if (!bGlowAnchor && !bOutlineAnchor) return;
		const VMatrix& m = I::EngineClient->WorldToScreenMatrix();
		int n = 0;
		for (auto& it : s_glowItems)
		{
			if (n >= PlayerStencilSettings::kMaxBoxes) break;
			if (bPlayersOnly && !it.pEnt->IsPlayer()) continue;
			const Vec3 o = it.pEnt->GetAbsOrigin(), mn = it.pEnt->m_vecMins(), mx = it.pEnt->m_vecMaxs();
			float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
			bool ok = true;
			for (int i = 0; i < 8 && ok; i++)
			{
				const Vec3 p = { o.x + ((i & 1) ? mx.x : mn.x), o.y + ((i & 2) ? mx.y : mn.y), o.z + ((i & 4) ? mx.z : mn.z) };
				const float w = m[3][0] * p.x + m[3][1] * p.y + m[3][2] * p.z + m[3][3];
				if (w < 1.f) { ok = false; break; }
				const float x = (m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3]) / w;
				const float y = (m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3]) / w;
				lo[0] = std::min(lo[0], x); lo[1] = std::min(lo[1], y);
				hi[0] = std::max(hi[0], x); hi[1] = std::max(hi[1], y);
			}
			if (!ok) continue;
			float* b = st.boxes[n];
			b[0] = lo[0]; b[1] = lo[1]; b[2] = hi[0]; b[3] = hi[1];
			st.boxPhase[n][0] = (float)it.pEnt->entindex() * 0.17f;
			n++;
		}
		st.waveAnchor[0] = bGlowAnchor ? 1.f : 0.f;
		st.waveAnchor[1] = (float)n;
		st.waveAnchor[2] = bOutlineAnchor ? 1.f : 0.f;
	}

	// preview twin: one box over the given capsules' ends (already ndc), phase 0
	void PreviewBox(PlayerStencilSettings& st, bool bGlowAnchor, bool bOutlineAnchor)
	{
		st.waveAnchor[0] = st.waveAnchor[1] = st.waveAnchor[2] = 0.f;
		if ((!bGlowAnchor && !bOutlineAnchor) || st.nCapsules <= 0) return;
		float* b = st.boxes[0];
		b[0] = b[1] = 1e9f; b[2] = b[3] = -1e9f;
		for (int i = 0; i < st.nCapsules; i++)
			for (const float* p : { st.capsules[i].a, st.capsules[i].b })
			{
				b[0] = std::min(b[0], p[0]); b[1] = std::min(b[1], p[1]);
				b[2] = std::max(b[2], p[0]); b[3] = std::max(b[3], p[1]);
			}
		st.boxPhase[0][0] = 0.f;
		st.waveAnchor[0] = bGlowAnchor ? 1.f : 0.f;
		st.waveAnchor[1] = 1.f;
		st.waveAnchor[2] = bOutlineAnchor ? 1.f : 0.f;
	}

	// botox player_stencil after_glow(): settings off the menu vars, capsules off the hitboxes
	void StencilSubmit(bool bOutline, bool bInner)
	{
		static PlayerStencilSettings st;   // ~19 KB: not on the stack
		st.outline = bOutline; st.glow = false; st.inner = bInner;   // glow = the halo pass above
		Rgba(st.innerVisible, g_esxInnerGlowVisColor);
		Rgba(st.innerInvisible, g_esxInnerGlowInvisColor);
		st.innerReach[0] = std::clamp(g_esxInnerGlowIntensity, 0.25f, 4.f);
		st.innerReach[2] = std::clamp(g_esxInnerGlowSize, 2.f, 30.f);
		st.innerBones = bInner && g_esxInnerGlowBones;
		st.nCapsules = 0;
		if (st.innerBones)
		{
			// TF2 hitboxes are boxes: segment down the long axis, radius = mean of the two short half-extents
			const VMatrix& m = I::EngineClient->WorldToScreenMatrix();
			const float focal = sqrtf(m[1][0] * m[1][0] + m[1][1] * m[1][1] + m[1][2] * m[1][2]);
			const float width = std::clamp(g_esxInnerGlowBoneWidth, 10.f, 150.f) / 100.f;
			auto project = [&](const Vec3& p, float ndc[2], float& w) {
				w = m[3][0] * p.x + m[3][1] * p.y + m[3][2] * p.z + m[3][3];
				if (w < 1.f) return false;
				ndc[0] = (m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3]) / w;
				ndc[1] = (m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3]) / w;
				return true;
			};
			matrix3x4 aBones[MAXSTUDIOBONES];
			for (auto& it : s_glowItems)
			{
				if (!it.pEnt->IsPlayer()) continue;   // hats / weapon ride their owner's capsules
				auto pPlayer = it.pEnt->As<CTFPlayer>();
				const auto pModel = pPlayer->GetModel();
				const auto pHdr = pModel ? I::ModelInfoClient->GetStudiomodel(pModel) : nullptr;
				auto pSet = pHdr ? pHdr->pHitboxSet(0) : nullptr;
				if (!pSet || !pPlayer->SetupBones(aBones, MAXSTUDIOBONES, BONE_USED_BY_HITBOX, I::GlobalVars->curtime))
					continue;
				for (int i = 0; i < pSet->numhitboxes && st.nCapsules < PlayerStencilSettings::kMaxCapsules; i++)
				{
					auto pBox = pSet->pHitbox(i);
					if (!pBox || pBox->bone < 0 || pBox->bone >= MAXSTUDIOBONES) continue;
					const Vec3 c = (pBox->bbmin + pBox->bbmax) * 0.5f, e = (pBox->bbmax - pBox->bbmin) * 0.5f;
					const int ax = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
					const float ext[3] = { e.x, e.y, e.z };
					const float radius = (ext[(ax + 1) % 3] + ext[(ax + 2) % 3]) * 0.5f;
					if (radius <= 0.f) continue;
					Vec3 a = c, b = c;
					(&a.x)[ax] -= std::max(ext[ax] - radius, 0.f);   // capsule ends: the box minus its rounded caps
					(&b.x)[ax] += std::max(ext[ax] - radius, 0.f);
					Vec3 wa, wb;
					Math::VectorTransform(a, aBones[pBox->bone], wa);
					Math::VectorTransform(b, aBones[pBox->bone], wb);
					PlayerStencilCapsule& cap = st.capsules[st.nCapsules];
					float fa = 0.f, fb = 0.f;
					if (!project(wa, cap.a, fa) || !project(wb, cap.b, fb)) continue;
					cap.sigma[0] = radius * width * focal / fa;
					cap.sigma[1] = radius * width * focal / fb;
					st.nCapsules++;
				}
			}
		}

		Rgba(st.visible, g_esxStencilVisColor);
		Rgba(st.invisible, g_esxStencilInvisColor);
		st.thickness = std::clamp(g_esxStencilThickness, 0.5f, 8.f);
		OutlineWaveParams(st);
		StencilBoxes(st, false /*glow = halo, per player already*/, g_esxStencilWave && g_esxStencilWavePlayer);
		PlayerStencil_Submit(st);
	}

	// StencilSubmit's preview twin: capsules off the GIVEN bones/hdr (EspPreview's fake model,
	// no CTFPlayer/SetupBones) projected with the GIVEN world-to-projection (EspPreview's own
	// camera, not WorldToScreenMatrix()). Submitted to player_stencil.cpp's second ("preview")
	// target set so it never fights the live, screen-sized one over a rebuild every frame.
	void StencilSubmitPreview(bool bOutline, bool bInner, const float (*w2p)[4], const void* pBonesVoid, int nBones, const void* pHdrVoid)
	{
		static PlayerStencilSettings st;
		st.outline = bOutline; st.glow = false; st.inner = bInner;
		Rgba(st.innerVisible, g_esxInnerGlowVisColor);
		Rgba(st.innerInvisible, g_esxInnerGlowInvisColor);
		st.innerReach[0] = std::clamp(g_esxInnerGlowIntensity, 0.25f, 4.f);
		// fx_stencil.hlsl's gauss() loop ([loop] for i<=32) reads c7.z as its own iteration bound:
		// doubled for the 2x target, capped at 31 so it never asks the loop to run past its hard
		// limit. Capsule sigma below is NOT doubled: it is in NDC units and the shader already
		// scales it by the bound viewport's own half-height (ps_capsule has no loop at all).
		st.innerReach[2] = std::min(std::clamp(g_esxInnerGlowSize, 2.f, 30.f) * 2.f, 31.f);
		st.innerBones = bInner && g_esxInnerGlowBones;
		st.nCapsules = 0;

		const auto* pHdr = static_cast<const studiohdr_t*>(pHdrVoid);
		const auto* pBones = static_cast<const matrix3x4*>(pBonesVoid);

		if (st.innerBones && pHdr && pBones && nBones > 0 && w2p)
		{
			const float focal = sqrtf(w2p[1][0] * w2p[1][0] + w2p[1][1] * w2p[1][1] + w2p[1][2] * w2p[1][2]);
			const float width = std::clamp(g_esxInnerGlowBoneWidth, 10.f, 150.f) / 100.f;
			auto project = [&](const Vec3& p, float ndc[2], float& w) {
				w = w2p[3][0] * p.x + w2p[3][1] * p.y + w2p[3][2] * p.z + w2p[3][3];
				if (w < 1.f) return false;
				ndc[0] = (w2p[0][0] * p.x + w2p[0][1] * p.y + w2p[0][2] * p.z + w2p[0][3]) / w;
				ndc[1] = (w2p[1][0] * p.x + w2p[1][1] * p.y + w2p[1][2] * p.z + w2p[1][3]) / w;
				return true;
			};
			auto pSet = pHdr->pHitboxSet(0);
			if (pSet)
			{
				for (int i = 0; i < pSet->numhitboxes && st.nCapsules < PlayerStencilSettings::kMaxCapsules; i++)
				{
					auto pBox = pSet->pHitbox(i);
					if (!pBox || pBox->bone < 0 || pBox->bone >= nBones) continue;
					const Vec3 c = (pBox->bbmin + pBox->bbmax) * 0.5f, e = (pBox->bbmax - pBox->bbmin) * 0.5f;
					const int ax = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
					const float ext[3] = { e.x, e.y, e.z };
					const float radius = (ext[(ax + 1) % 3] + ext[(ax + 2) % 3]) * 0.5f;
					if (radius <= 0.f) continue;
					Vec3 a = c, b = c;
					(&a.x)[ax] -= std::max(ext[ax] - radius, 0.f);
					(&b.x)[ax] += std::max(ext[ax] - radius, 0.f);
					Vec3 wa, wb;
					Math::VectorTransform(a, pBones[pBox->bone], wa);
					Math::VectorTransform(b, pBones[pBox->bone], wb);
					PlayerStencilCapsule& cap = st.capsules[st.nCapsules];
					float fa = 0.f, fb = 0.f;
					if (!project(wa, cap.a, fa) || !project(wb, cap.b, fb)) continue;
					cap.sigma[0] = radius * width * focal / fa;
					cap.sigma[1] = radius * width * focal / fb;
					st.nCapsules++;
				}
			}
		}

		Rgba(st.visible, g_esxStencilVisColor);
		Rgba(st.invisible, g_esxStencilInvisColor);
		// c0.z in ps_rows/ps_columns: a texel-space constant against the MASK texture's own
		// resolution (not NDC), so it needs the same x2 + 31 cap as innerReach above.
		st.thickness = std::min(std::clamp(g_esxStencilThickness, 0.5f, 8.f) * 2.f, 31.f);
		OutlineWaveParams(st);
		PreviewBox(st, false, g_esxStencilWave && g_esxStencilWavePlayer);
		PlayerStencil_Submit(st, true /*preview instance*/);
	}
}

ForcedMaterialOverride_t o_ForcedMaterialOverride = nullptr;

void __fastcall h_ForcedMaterialOverride(void* rcx, void* pMat, int iType)
{
	if (s_glowRendering) return;   // Amalgam IVModelRender_ForcedMaterialOverride hook
	o_ForcedMaterialOverride(rcx, pMat, iType);
}

bool Glow_Rendering() { return s_glowRendering; }

void Glow_LevelUnload() {}

// CViewRender::LevelInit (flipworld.cpp hook) + once at inject (thread.cpp PollThread, Amalgam
// CCore::Load style) so a mid-map inject glows without a map reload.
// The RTs and materials live across maps (fpsoverlay vmglow) and follow the frame buffer size.
// esp preview targets + its own halo/blur materials, once, MAIN THREAD ONLY: flipworld.cpp LevelInit
// (map load) or the preview's own first open out of a map (esp_preview.cpp Init) -- never the inject
// PollThread. Not part of the live glow's lifetime (GlowRelease never drops them).
void Glow_PreviewInit()
{
	if (!Aim_Active() || !g_matSystem) return;   // glow is the aim half's: no aim, no RTs to make
	// the preview glow draws its silhouettes with the live dev/glow_color: a mid-session inject has none yet
	// (GlowRelease drops this one ref like its own, the next Glow_LevelInit finds it again)
	if (!s_glowMatColor)
	{
		s_glowMatColor = VCallAt<IMaterial*>(g_matSystem, kMatSysFindMaterial, "dev/glow_color", "Other textures", false, (const char*)nullptr);
		if (s_glowMatColor && !s_glowMatColor->IsErrorMaterial()) s_glowMatColor->IncrementReferenceCount();
		else s_glowMatColor = nullptr;
	}
	if (s_previewTarget) return;
	{
		using CreateRT_t = void*(__fastcall*)(void*, const char*, int, int, int, int, int, unsigned, unsigned);
		using Fmt_t      = int(__fastcall*)(void*);
		auto fnCreate = (CreateRT_t)(*reinterpret_cast<void***>(g_matSystem))[kMatSysCreateNamedRTEx];
		const int bbFmt = ((Fmt_t)(*reinterpret_cast<void***>(g_matSystem))[kMatSysGetBackBufferFormat])(g_matSystem);
		constexpr int pw = int(EspPreview::kWidth * EspPreview::kRtScale), ph = int(EspPreview::kHeight * EspPreview::kRtScale);

		auto IsMissing = [](void* tex) { return !tex || VCallAt<bool>(tex, kTexIsError); };
		auto FindOrCreate = [&](const char* name, void*& out)
		{
			// no FindTexture first: off the main thread (inject PollThread) an unknown name takes the disk load
			// path and faults in materialsystem (crash.log 11-09 14:25, +0x15DA0). Same name again = the live rb1/rb2 way.
			out = fnCreate(g_matSystem, name, pw, ph, 0 /*RT_SIZE_NO_CHANGE*/, bbFmt, 1 /*MATERIAL_RT_DEPTH_SEPARATE*/, 0xCu /*CLAMPS|CLAMPT*/, 1u /*HDR*/);
		};

		VCallAt<void>(g_matSystem, kMatSysBeginRTAlloc);
		FindOrCreate("botox_esp_preview", s_previewTarget);
		FindOrCreate("botox_esp_preview_rb1", s_previewRB1);
		FindOrCreate("botox_esp_preview_rb2", s_previewRB2);
		VCallAt<void>(g_matSystem, kMatSysEndRTAlloc);

		if (IsMissing(s_previewTarget) || IsMissing(s_previewRB1) || IsMissing(s_previewRB2))
		{
			DebugLog("preview: render target creation FAILED (%p %p %p)", s_previewTarget, s_previewRB1, s_previewRB2);
			s_previewTarget = s_previewRB1 = s_previewRB2 = nullptr;
		}
		else
		{
			VCallAt<void>(s_previewTarget, kTexIncRef);
			VCallAt<void>(s_previewRB1, kTexIncRef);
			VCallAt<void>(s_previewRB2, kTexIncRef);

			s_previewMatHalo = CreateFromVMT("botox_glow_halo_preview", "\"UnlitGeneric\"\n{\n\t\"$basetexture\" \"botox_esp_preview_rb1\"\n\t\"$additive\" \"1\"\n}\n");
			if (!Glow_Dx8())
			{
				s_previewMatBlurX = CreateFromVMT("botox_glow_blurx_preview", "\"BlurFilterX\"\n{\n\t\"$basetexture\" \"botox_esp_preview_rb1\"\n}\n");
				s_previewMatBlurY = CreateFromVMT("botox_glow_blury_preview", "\"BlurFilterY\"\n{\n\t\"$basetexture\" \"botox_esp_preview_rb2\"\n}\n");
				s_previewBloom = s_previewMatBlurY && FindVar(s_previewMatBlurY, "$bloomamount");
			}
			DebugLog("preview: render targets %dx%d ok, halo=%p blurx=%p blury=%p bloom=%d",
				pw, ph, (void*)s_previewMatHalo, (void*)s_previewMatBlurX, (void*)s_previewMatBlurY, (int)s_previewBloom);
		}
	}
}

void Glow_LevelInit()
{
	if (!Aim_Active() || !g_matSystem) return;   // glow is the aim half's (Glow_Render gates the same way)
	// no Glow_PreviewInit here: this also runs on the inject PollThread, and 3 more RTs + 3 materials made
	// off the main thread raced the main menu's model panel draw (crash.log 11-09 14:55, materialsystem
	// +0x4F3B1 reading 0x20 under h_PaintTraverse). flipworld.cpp LevelInit / EspPreview make them instead.
	if (s_glowReady) return;
	int w, h; GlowBackBuffer(w, h);
	if (w <= 0 || h <= 0) return;
	GlowRelease();

	// RT_SIZE_FULL_FRAME_BUFFER 4 (Amalgam), IMAGE_FORMAT_RGB888 2, shared depth 0,
	// CLAMPS|CLAMPT|EIGHTBITALPHA 0x200C, CREATERENDERTARGETFLAGS_HDR 1. One Begin/End block for both:
	// 85 outside a block calls End itself, and End is a full device release/reacquire.
	using CreateRT_t = void*(__fastcall*)(void*, const char*, int, int, int, int, int, unsigned, unsigned);
	auto fnCreate = (CreateRT_t)(*reinterpret_cast<void***>(g_matSystem))[kMatSysCreateNamedRTEx];
	VCallAt<void>(g_matSystem, kMatSysBeginRTAlloc);
	s_glowRB1 = fnCreate(g_matSystem, "botox_glow_rb1", w, h, 4, 2, 0, 0x200Cu, 1u);
	s_glowRB2 = fnCreate(g_matSystem, "botox_glow_rb2", w, h, 4, 2, 0, 0x200Cu, 1u);
	VCallAt<void>(g_matSystem, kMatSysEndRTAlloc);
	if (!s_glowRB1 || !s_glowRB2)
	{
		DebugLog("glow: render target creation FAILED (%p %p)", s_glowRB1, s_glowRB2);
		GlowRelease();
		return;
	}
	VCallAt<void>(s_glowRB1, kTexIncRef);
	VCallAt<void>(s_glowRB2, kTexIncRef);

	// Amalgam CGlow::Initialize materials, through CreateFromVMT (KeyValues -> CreateMaterial, one IncRef)
		s_glowMatColor = VCallAt<IMaterial*>(g_matSystem, kMatSysFindMaterial, "dev/glow_color", "Other textures", false, (const char*)nullptr);
	if (s_glowMatColor && !s_glowMatColor->IsErrorMaterial()) s_glowMatColor->IncrementReferenceCount();
	else s_glowMatColor = nullptr;
	s_glowMatHalo  = CreateFromVMT("botox_glow_halo",  "\"UnlitGeneric\"\n{\n\t\"$basetexture\" \"botox_glow_rb1\"\n\t\"$additive\" \"1\"\n}\n");
	// dx8: BlurFilterX/Y crash (Amalgam Glow.cpp:163, null deref on map load) -> never made; the
	// halo runs blur-less there (Glow_Render), UnlitGeneric + stencil + RTs are fine on dx8
	const bool bDx8 = Glow_Dx8();
	if (!bDx8)
	{
		s_glowMatBlurX = CreateFromVMT("botox_glow_blurx", "\"BlurFilterX\"\n{\n\t\"$basetexture\" \"botox_glow_rb1\"\n}\n");
		s_glowMatBlurY = CreateFromVMT("botox_glow_blury", "\"BlurFilterY\"\n{\n\t\"$basetexture\" \"botox_glow_rb2\"\n}\n");
		s_glowBloom = s_glowMatBlurY && FindVar(s_glowMatBlurY, "$bloomamount");
	}

	s_glowReady = s_glowMatColor && s_glowMatHalo && (bDx8 || (s_glowMatBlurX && s_glowMatBlurY && s_glowBloom));
	DebugLog("glow: level init %dx%d dx8=%d ok=%d rb1=%p rb2=%p color=%p halo=%p blurx=%p blury=%p bloom=%d",
		w, h, (int)bDx8, (int)s_glowReady, s_glowRB1, s_glowRB2, (void*)s_glowMatColor, (void*)s_glowMatHalo,
		(void*)s_glowMatBlurX, (void*)s_glowMatBlurY, (int)s_glowBloom);
	if (!s_glowReady) GlowRelease();
}

void* Glow_PreviewTarget() { return s_previewTarget; }

// DoPostScreenSpaceEffects, before the original (Amalgam CClientModeShared_DoPostScreenSpaceEffects):
// the 3D scene is done, viewmodel and HUD are not drawn yet.
void Glow_Render()
{
	// botox player_stencil enabled() / inner_enabled(): need the players esp on. Player glow too.
	const bool bEsp = Esp_On();
	const bool bGlow = bEsp && g_glowEnable;
	const bool bLive = bEsp && !PlayerStencil_Failed();
	const bool bOutline = bLive && g_esxStencil, bInner = bLive && g_esxInnerGlow;
	if (!bGlow && !bOutline && !bInner)
		return;
	if (!s_glowReady)
	{
		// Glow_LevelInit failed at inject (see its log line) or an exception dropped it: retried next map
		static bool s_logged = false;
		if (!s_logged) { s_logged = true; DebugLog("glow: enabled but not ready -- retried on the next map load"); }
		return;
	}
	if (!Aim_Active() || !g_matSystem || !g_modelRender
		|| !I::RenderView || !I::ClientEntityList || !I::EngineClient || !I::ModelInfoClient)
		return;
	auto pLocal = H::Entities.GetLocal();
	if (!pLocal)
		return;
	int w, h; GlowBackBuffer(w, h);
	if (w <= 0 || h <= 0)
		return;
	void* rc = VCallAt<void*>(g_matSystem, kMatSysGetRenderContext);
	if (!rc)
		return;

	// Amalgam CGlow::Store: enemy players on screen, colour by line of sight (visible / invisible)
	s_glowItems.clear();
	int aItemOfPlayer[128];
	for (auto& i : aItemOfPlayer) i = -1;
	const Vec3 vEye = pLocal->GetEyePosition();
	for (auto pEntity : H::Entities.GetGroup(EntityEnum::PlayerEnemy))
	{
		auto pPlayer = pEntity->As<CTFPlayer>();
		if (!pPlayer || pPlayer == pLocal || pPlayer->IsDormant() || !pPlayer->IsAlive() || !pPlayer->ShouldDraw())
			continue;
		if (!SDK::IsOnScreen(pPlayer, false))
			continue;
		const bool bVisible = SDK::VisPos(pLocal, pPlayer, vEye, pPlayer->GetCenter());
		GlowItem it{ pPlayer };
		const float* c = bVisible ? g_glowVisColor : g_glowInvisColor;
		for (int k = 0; k < 4; ++k) it.c[k] = c[k];
		const int idx = pPlayer->entindex();
		if (g_glowWave)   // halo = one colour per player: timed sweep, offset per player (botox glow_effect_spectator)
		{
			const float now = I::GlobalVars ? I::GlobalVars->realtime : 0.f;
			const float w = 0.5f + 0.5f * cosf(6.2831853f * (now * g_glowWaveSpeed - (float)idx * 0.17f));
			const float k = w * w * w * std::clamp(g_glowWaveStrength, 0.f, 1.f);
			for (int j = 0; j < 3; ++j) it.c[j] += (g_glowWaveColor[j] - it.c[j]) * k;
		}
		if (idx > 0 && idx < 128) aItemOfPlayer[idx] = (int)s_glowItems.size();
		s_glowItems.push_back(it);
	}
	if (s_glowItems.empty())
		return;

	// hats + the held weapon draw as their own entities: same colour as their owner (OwnerPlayer)
	const int nHighest = I::ClientEntityList->GetHighestEntityIndex();
	for (int i = 1; i <= nHighest && i < 2048; ++i)
	{
		auto pClient = I::ClientEntityList->GetClientEntity(i);
		if (!pClient) continue;
		auto pEnt = pClient->As<CBaseEntity>();
		if (pEnt->IsDormant() || pEnt->IsPlayer()) continue;
		const char* sModel = nullptr;
		if (auto pModel = pEnt->GetModel()) sModel = I::ModelInfoClient->GetModelName(pModel);
		auto pOwner = OwnerPlayer(pEnt, sModel);
		if (!pOwner) continue;
		const int o = pOwner->entindex();
		if (o <= 0 || o >= 128 || aItemOfPlayer[o] < 0 || !pEnt->ShouldDraw()) continue;
		GlowItem it = s_glowItems[aItemOfPlayer[o]];
		it.pEnt = pEnt;
		s_glowItems.push_back(it);
	}

	// soft: 1 px halo + blur (size 3 = Amalgam's blur 1); outline: size px halo, no blur.
	// dx8 has no blur materials (Glow_LevelInit): soft draws as outline there
	const bool bOutlineStyle = g_glowStyle == 1 || Glow_Dx8();
	const int iStencil = bOutlineStyle ? (int)std::clamp(g_glowSize + 0.5f, 1.f, 6.f) : 1;
	const float flBlur = bOutlineStyle ? 0.f : std::clamp(g_glowSize, 1.f, 10.f) / 3.f;

	const bool bMask = bOutline || bInner;
	if (!GlowPasses_SEH(rc, w, h, iStencil, flBlur, bGlow, bMask,
	                     s_glowRB1, s_glowRB2, s_glowMatHalo, s_glowMatBlurX, s_glowMatBlurY))
	{
		DebugLog("glow: exception in the glow pass, glow off until the next map");
		s_glowReady = false;
		return;
	}
	if (bMask)
		StencilSubmit(bOutline, bInner);

	if (!s_glowLoggedDraw)
	{
		s_glowLoggedDraw = true;
		DebugLog("glow: first glow pass (%d models, stencil %d, blur %.2f)", (int)s_glowItems.size(), iStencil, flBlur);
	}
}

// Called by EspPreview right after its chams draw, still inside Push3DView on the preview target
// (bound): Glow_Render for one item, the preview entity, g_glowVisColor (it is always "seen").
// pBones/nBones/pHdr/worldToProjection are the preview model's own (EspPreview's camera and bones,
// not WorldToScreenMatrix()/SetupBones -- there is no real player or screen behind this draw).
//
// Re-enters h_DrawModelExecute through pEnt->DrawModel() exactly like the live GlowDrawAll: that
// hook's `if (Glow_Rendering()) { draw plain; return; }` (visuals.cpp:1323, before the chams
// branch) already keeps this from re-running the preview chams branch on every glow sub-pass --
// the same guard that keeps the live glow from re-chamsing a player 3x a frame.
void Glow_RenderPreview(void* pEnt, void* pGun, const float (*worldToProjection)[4], const void* pBones, int nBones, const void* pHdr)
{
	if (!pEnt) return;
	const bool bGlow = g_espEnable && g_glowEnable;
	const bool bLive = g_espEnable && !PlayerStencil_Failed();
	const bool bOutline = bLive && g_esxStencil, bInner = bLive && g_esxInnerGlow;
	if (!bGlow && !bOutline && !bInner) return;
	if (!s_glowMatColor || !s_previewMatHalo) return;   // own targets/materials + the shared dev/glow_color; not the live s_glowReady
	if (!g_matSystem || !g_modelRender || !I::RenderView) return;

	void* rc = VCallAt<void*>(g_matSystem, kMatSysGetRenderContext);
	if (!rc) return;

	const int w = int(EspPreview::kWidth * EspPreview::kRtScale), h = int(EspPreview::kHeight * EspPreview::kRtScale);

	// Amalgam CGlow::Store, one item: swap the live item list out for just the preview entity so
	// GlowDrawAll (unmodified) draws only it. IsPlayer() is false for the fake CBaseFlex, so
	// GlowDrawAll already takes its "else: just DrawModel" branch (no invisibility dance needed).
	std::vector<GlowItem> saved;
	saved.swap(s_glowItems);
	s_glowItems.push_back(GlowItem{ reinterpret_cast<CBaseEntity*>(pEnt),
		{ g_glowVisColor[0], g_glowVisColor[1], g_glowVisColor[2], g_glowVisColor[3] } });
	if (pGun)   // live Glow_Render: the held weapon glows in its owner's colour
	{
		GlowItem it = s_glowItems[0];
		it.pEnt = reinterpret_cast<CBaseEntity*>(pGun);
		s_glowItems.push_back(it);
	}

	const bool bOutlineStyle = g_glowStyle == 1 || Glow_Dx8();
	const int iStencil = std::min((bOutlineStyle ? (int)std::clamp(g_glowSize + 0.5f, 1.f, 6.f) : 1) * 2, 31);
	// $bloomamount (BlurFilterX/Y.cpp:116, pixel shader constant 3) is a brightness multiplier on
	// the blurred result, not a tap radius: the taps themselves are spaced by 1/src_texture->
	// GetActualHeight(), read from the real render target at draw time, so they already widen on
	// the 2x preview target with no change here. Doubling flBlur would double brightness, not reach.
	const float flBlur = bOutlineStyle ? 0.f : std::clamp(g_glowSize, 1.f, 10.f) / 3.f;

	const bool bMask = bOutline || bInner;
	const bool ok = GlowPasses_SEH(rc, w, h, iStencil, flBlur, bGlow, bMask,
	                                s_previewRB1, s_previewRB2, s_previewMatHalo, s_previewMatBlurX, s_previewMatBlurY);

	s_glowItems.swap(saved);

	if (!ok)
	{
		// preview only: the live glow (s_glowReady) stays up
		DebugLog("preview: exception in the preview glow pass, preview glow off");
		s_previewMatHalo = nullptr;   // leaked on purpose, same as the ent: its state is unknown
		VCallAt<void>(rc, 1 /*Release*/);
		return;
	}
	if (bMask)
		StencilSubmitPreview(bOutline, bInner, worldToProjection, pBones, nBones, pHdr);

	VCallAt<void>(rc, 1 /*Release*/);
}

// ---- model glow (botox hacks/visuals/screen/model_glow.cpp): viewmodel glow / stencil + dropped weapon
// glow. The models stamp their own stencil refs, player_stencil.cpp's passes build glow + outline off them
// and zero them again right after the read. Refs live in the low 7 bits only, stamped and read through the
// 0x7f masks: bit 0x80 is the web surface's (websurface.cpp:1458 marks it in the post slot before both
// stamps, 2690 restores the pre-grade frame where it is set, after colour correction). 0x50..0x57: above
// the player / engine glow refs (1, 2), below vgui popups' low bits (254 & 0x7f down). Writer order, per
// frame: vgui stale -> web mark -> dropped stamp + read + clear -> Glow_Render players (1 / 2, halo == 0,
// player mask) -> engine glow (cart, intel: 1 / 2, halo == 0) -> DrawViewModels stamp -> ViewDrawFade read +
// clear -> tonemap occlusion (sdk2013 viewpostprocess.cpp:468, bit 0, sets it before it tests it) -> web restore.
namespace
{
	constexpr int kRefWeapon = 0x51, kRefArms = 0x52, kRefDroppedSeen = 0x54, kRefDroppedHidden = 0x55;
	constexpr int kRefBldSeen = 0x56, kRefBldHidden = 0x57;
	constexpr unsigned kRefBits = 0x7F;                                      // stamp write mask + fill test mask
	constexpr PlayerStencilClear kClear{ kModelBandTest, kModelBandRef, kRefBits };   // 0x50..0x57 in the low bits -> 0, 0x80 kept
	constexpr unsigned kCmpEqual = 3, kRed = 1, kGreen = 2;   // d3d9 D3DCMP_EQUAL / D3DCOLORWRITEENABLE_*

	bool s_vmWindow = false;       // DrawViewModels running: screenfx.cpp opens it after the post slot, ViewDrawFade shuts it
	int  s_vmStampedFrame = -1;    // frame a live viewmodel part stamped, -1 once its pass is queued
	bool s_droppedDead = false;    // the dropped stamp faulted: off for good, like Glow_Render's s_glowReady
	bool s_bldDead = false;        // same for the building stamp

	// stamp only when a pass will read and clear it: shaders built, the last model pass reached Draw, queue alive
	bool PipelineLive() { return PlayerStencil_Ready() && PlayerStencil_ModelLive(); }

	// once a frame while the feature is wanted: build the shaders / re-probe after a skipped pass. true = stamp
	bool PipelineFrame()
	{
		if (!PlayerStencil_Ready()) { PlayerStencil_Warm(); return false; }
		if (!PlayerStencil_ModelLive()) { PlayerStencil_Probe(); return false; }
		return true;
	}

	// ShaderStencilState_t's defaults, disabled (botox stamp( 0 ) = shader_stencil_state_t{ }): nothing of ours
	// (ref, masks, REPLACE) leaks to the next stencil user
	void StencilDefault(void* rc) { GlowStencil(rc, false, kStencilAlways, 0, 0xFFFFFFFFu, 0xFFFFFFFFu, kOpKeep, kOpKeep, kOpKeep); }

	bool VmGlowParts()    { return g_vmGlow && (g_vmGlowWeapon || g_vmGlowArms); }
	bool VmStencilParts() { return g_vmStencil && (g_vmStencilWeapon || g_vmStencilArms); }

	// part off = keeps its coverage (the other part's glow stops at it) but draws nothing
	void PartColor(float out[4], bool on, const float* c) { for (int k = 0; k < 4; k++) out[k] = on ? c[k] : 0.f; }

	// botox model_glow on_screen, through the view being drawn (WorldToScreenMatrix, StencilBoxes' matrix; not
	// SDK::IsOnScreen: H::Draw's matrix is refreshed at paint = last frame, 6 points, behind points dropped).
	// Box = a cube around the origin that holds the collision box in any rotation (no transform slot needed).
	// In front and inside [-1,1] = draw; across the eye plane (a gun at your feet) is kept; all behind is not
	bool OnScreen(CBaseEntity* pEnt)
	{
		const VMatrix& m = I::EngineClient->WorldToScreenMatrix();
		const Vec3 o = pEnt->GetAbsOrigin(), mn = pEnt->m_vecMins(), mx = pEnt->m_vecMaxs();
		const float r = sqrtf(std::max(mn.x * mn.x, mx.x * mx.x) + std::max(mn.y * mn.y, mx.y * mx.y) + std::max(mn.z * mn.z, mx.z * mx.z));
		float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
		bool front = false, behind = false;
		for (int i = 0; i < 8; i++)
		{
			const float p[3] = { o.x + ((i & 1) ? r : -r), o.y + ((i & 2) ? r : -r), o.z + ((i & 4) ? r : -r) };
			const float w = m[3][0] * p[0] + m[3][1] * p[1] + m[3][2] * p[2] + m[3][3];
			if (w < 0.1f) { behind = true; continue; }
			front = true;
			for (int a = 0; a < 2; a++)
			{
				const float ndc = (m[a][0] * p[0] + m[a][1] * p[1] + m[a][2] * p[2] + m[a][3]) / w;
				lo[a] = std::min(lo[a], ndc);
				hi[a] = std::max(hi[a], ndc);
			}
		}
		return front && (behind || (hi[0] >= -1.f && lo[0] <= 1.f && hi[1] >= -1.f && lo[1] <= 1.f));
	}

	// botox player_stencil apply_look: gradient start / reach / blend, accent wave, edge pulse, outline wave.
	// Every field it owns is written, so a static settings object never carries last frame's wave over
	void ApplyLook(PlayerStencilSettings& st, bool gradient, float gradientInner, bool normalBlend, float glowThickness,
	               bool wave, const float* waveColor, float waveSpeed, float waveSize, float waveStrength, float waveAngle,
	               bool pulse, float pulseSpeed, float pulseMin,
	               float outlineThickness, bool oWave, const float* oWaveColor, float oSpeed, float oSize, float oStrength, float oAngle)
	{
		if (!gradient)   // outer = inner: the pure falloff
		{
			Rgba(st.glowVisibleOuter, st.glowVisible);
			Rgba(st.glowInvisibleOuter, st.glowInvisible);
			Rgba(st.glowThirdOuter, st.glowThird);
		}
		const float start = 1.f - std::clamp(gradientInner, 0.f, 100.f) / 100.f;
		st.gradient[0] = start;
		st.gradient[1] = 1.f / std::max(1.f - start, 1e-3f);
		const bool additive = !normalBlend;
		st.gradient[2] = std::min(additive ? 15.f /*k_engine_glow_radius*/ : std::clamp(glowThickness, 2.f, 30.f), 31.f);
		st.gradient[3] = additive ? 1.f : 0.f;
		st.thickness = std::clamp(outlineThickness, 0.5f, 8.f);

		const float now = I::GlobalVars ? I::GlobalVars->realtime : 0.f;
		auto Wave = [&](float out[4], float color[4], float* angle, bool on, const float* c, float speed, float size, float strength, float deg) {
			out[0] = out[1] = out[2] = out[3] = 0.f;
			if (!on) return;
			const float phase = fmodf(now * speed, 1.f);
			out[0] = 1.f;
			out[1] = phase < 0.f ? phase + 1.f : phase;
			out[2] = 1.f / std::clamp(size, 0.05f, 4.f);
			out[3] = std::clamp(strength, 0.f, 1.f);
			Rgba(color, c);
			angle[0] = cosf(deg * 0.017453293f);
			angle[1] = sinf(deg * 0.017453293f);
		};
		Wave(st.wave, st.waveColor, &st.waveAngle[0], wave, waveColor, waveSpeed, waveSize, waveStrength, waveAngle);
		Wave(st.outlineWave, st.outlineWaveColor, &st.waveAngle[2], oWave, oWaveColor, oSpeed, oSize, oStrength, oAngle);

		if (pulse)
		{
			const float floor = std::clamp(pulseMin, 0.f, 100.f) / 100.f;
			const float k = floor + (1.f - floor) * (0.5f + 0.5f * sinf(6.2831853f * fmodf(now * pulseSpeed, 1.f)));
			for (float* c : { st.glowVisible, st.glowInvisible, st.glowThird, st.glowVisibleOuter, st.glowInvisibleOuter, st.glowThirdOuter })
				c[3] *= k;
			if (!additive)
				st.gradient[2] = std::max(2.f, st.gradient[2] * (0.6f + 0.4f * k));
		}
	}

	// the mask program + the per-player fields these sources never use
	void ModelSettings(PlayerStencilSettings& st, bool glow, bool outline, std::initializer_list<PlayerStencilFill> fills)
	{
		st.glow = glow; st.outline = outline; st.inner = st.innerBones = false;
		st.nCapsules = 0;
		st.waveAnchor[0] = st.waveAnchor[1] = st.waveAnchor[2] = st.waveAnchor[3] = 0.f;   // screen sweep, no player boxes
		st.nFills = 0;
		for (const PlayerStencilFill& f : fills)
			if (st.nFills < PlayerStencilSettings::kMaxFills) st.fills[st.nFills++] = f;
		st.clear = kClear;
		st.model = true;
	}

	// RenderGlowEffects' stencil pass (sdk2013 glow_outline_effect.cpp:165-245): glow_color forced, blend 0,
	// depth tested, no depth write. Whole silhouette hidden (z fail stamps too), then the depth passing px seen
	// everything the dropped stamp changes, back: depth override, stencil (defaults, off), colour, blend, material
	void DroppedRestore(void* rc, const float* aColor, float flBlend, IMaterial* pOrigMat, int iOrigType)
	{
		VCallAt<void>(rc, kRcOverrideDepthEnable, false, false);
		StencilDefault(rc);
		I::RenderView->SetColorModulation(aColor);
		I::RenderView->SetBlend(flBlend);
		ForceMaterial(pOrigMat, iOrigType);
	}

	// stamps s_glowItems: refHidden over the whole silhouette, then refSeen where depth passes
	__declspec(noinline) bool DroppedStamp_SEH(void* rc, int refSeen = kRefDroppedSeen, int refHidden = kRefDroppedHidden)
	{
		float aColor[3] = { 1.f, 1.f, 1.f };
		volatile float flBlend = 1.f;
		IMaterial* pOrigMat = nullptr; int iOrigType = 0;
		volatile bool bSaved = false;
		__try
		{
			I::RenderView->GetColorModulation(aColor);
			flBlend = I::RenderView->GetBlend();
			VCallAt<void>(g_modelRender, kMdlGetMaterialOverride, &pOrigMat, &iOrigType);
			bSaved = true;
			const float aWhite[3] = { 1.f, 1.f, 1.f };

			ForceMaterial(s_glowMatColor);
			I::RenderView->SetBlend(0.f);
			I::RenderView->SetColorModulation(aWhite);
			VCallAt<void>(rc, kRcOverrideDepthEnable, true, false);
			GlowStencil(rc, true, kStencilAlways, refHidden, 0x0, kRefBits, kOpKeep, kOpReplace, kOpReplace);
			GlowDrawAll(false);
			GlowStencil(rc, true, kStencilAlways, refSeen, 0x0, kRefBits, kOpKeep, kOpKeep, kOpReplace);
			GlowDrawAll(false);
			DroppedRestore(rc, aColor, flBlend, pOrigMat, iOrigType);
			return true;
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			s_glowRendering = false;
			// nothing forced may stay behind: freeze cam skips RenderGlowEffects (clientmode_tf.cpp:1625), nothing else resets it
			__try { DroppedRestore(rc, aColor, flBlend, bSaved ? pOrigMat : nullptr, bSaved ? iOrigType : 0); }
			__except (EXCEPTION_EXECUTE_HANDLER) {}
			return false;
		}
	}

	// Glow_LevelInit failed or never ran: the shared dev/glow_color, like Glow_PreviewInit (main thread)
	bool EnsureGlowMatColor()
	{
		if (s_glowMatColor) return true;
		s_glowMatColor = VCallAt<IMaterial*>(g_matSystem, kMatSysFindMaterial, "dev/glow_color", "Other textures", false, (const char*)nullptr);
		if (s_glowMatColor && !s_glowMatColor->IsErrorMaterial()) { s_glowMatColor->IncrementReferenceCount(); return true; }
		s_glowMatColor = nullptr;
		return false;
	}
}

void ModelGlow_SetViewmodelWindow(bool open) { s_vmWindow = open; }

// no live pipeline = no pass would read (or clear) the refs: stamp nothing
bool ModelGlow_ViewmodelOpen() { return s_vmWindow && (VmGlowParts() || VmStencilParts()) && PipelineLive(); }

int ModelGlow_ViewmodelRef(int vmKind)
{
	if (!ModelGlow_ViewmodelOpen() || !I::GlobalVars) return 0;
	const int ref = vmKind == 2 ? kRefWeapon : vmKind == 1 ? kRefArms : 0;
	if (ref) s_vmStampedFrame = I::GlobalVars->framecount;
	return ref;
}

void ModelGlow_Stamp(int ref)
{
	if (!g_matSystem) return;
	void* rc = VCallAt<void*>(g_matSystem, kMatSysGetRenderContext);
	if (!rc) return;
	if (ref) GlowStencil(rc, true, kStencilAlways, ref, 0x0, kRefBits, kOpKeep, kOpKeep, kOpReplace);
	else     StencilDefault(rc);
	VCallAt<void>(rc, 1 /*Release*/);
}

void ModelGlow_ViewmodelPass()
{
	const bool bGlow = VmGlowParts(), bOutline = VmStencilParts();
	if (!bGlow && !bOutline) return;
	// not stamped: warm / probe only. stamped: the pass runs whatever the gate says now (the render thread may
	// have reported an older skip since the stamp) -- it is the read + clear, and reports Draw again itself
	if (!I::GlobalVars || s_vmStampedFrame != I::GlobalVars->framecount) { PipelineFrame(); return; }

	static PlayerStencilSettings st;   // ~19 KB: not on the stack
	ModelSettings(st, bGlow, bOutline, { { kCmpEqual, kRefWeapon, kRed, false, kRefBits }, { kCmpEqual, kRefArms, kGreen, false, kRefBits } });
	PartColor(st.glowVisible, g_vmGlowWeapon, g_vmGlowWeaponColor);
	PartColor(st.glowInvisible, g_vmGlowArms, g_vmGlowArmsColor);
	PartColor(st.glowVisibleOuter, g_vmGlowWeapon, g_vmGlowWeaponOuterColor);
	PartColor(st.glowInvisibleOuter, g_vmGlowArms, g_vmGlowArmsOuterColor);
	PartColor(st.glowThird, false, g_vmGlowArmsColor);
	PartColor(st.glowThirdOuter, false, g_vmGlowArmsColor);
	PartColor(st.visible, g_vmStencilWeapon, g_vmStencilWeaponColor);
	PartColor(st.invisible, g_vmStencilArms, g_vmStencilArmsColor);
	PartColor(st.third, false, g_vmStencilArmsColor);
	ApplyLook(st, g_vmGlowGradient, g_vmGlowGradientInner, g_vmGlowNormalBlend, g_vmGlowThickness,
	          g_vmGlowWave, g_vmGlowWaveColor, g_vmGlowWaveSpeed, g_vmGlowWaveSize, g_vmGlowWaveStrength, g_vmGlowWaveAngle,
	          g_vmGlowPulse, g_vmGlowPulseSpeed, g_vmGlowPulseMin,
	          g_vmStencilThickness, g_vmStencilWave, g_vmStencilWaveColor, g_vmStencilWaveSpeed, g_vmStencilWaveSize,
	          g_vmStencilWaveStrength, g_vmStencilWaveAngle);
	PlayerStencil_Submit(st);
	s_vmStampedFrame = -1;   // consumed: a second ViewDrawFade this frame (PerformScreenOverlay) finds the stencil cleared
}

void ModelGlow_RenderDropped()
{
	if (!Aim_Active() || !g_esxDropped || !g_esxDroppedGlow || PlayerStencil_Failed() || s_droppedDead) return;
	if (!PipelineFrame()) return;   // no pass would read / clear the stamps (yet / since a skipped one)
	if (!g_matSystem || !g_modelRender || !I::RenderView || !I::ClientEntityList || !I::EngineClient || !H::Entities.GetLocal()) return;
	if (!EnsureGlowMatColor()) return;

	// esp.cpp DrawWorld's dropped weapon set, on screen only (OnScreen, this view's matrix): no gun in view = no pass
	static std::vector<GlowItem> s_dropped;
	s_dropped.clear();
	const int nHighest = I::ClientEntityList->GetHighestEntityIndex();
	for (int i = 1; i <= nHighest; i++)
	{
		auto pClient = I::ClientEntityList->GetClientEntity(i);
		auto pEnt = pClient ? pClient->As<CBaseEntity>() : nullptr;
		if (pEnt && !pEnt->IsDormant() && pEnt->GetClassID() == ETFClassID::CTFDroppedWeapon && pEnt->ShouldDraw() && OnScreen(pEnt))
			s_dropped.push_back(GlowItem{ pEnt });
	}
	if (s_dropped.empty()) return;

	void* rc = VCallAt<void*>(g_matSystem, kMatSysGetRenderContext);
	if (!rc) return;
	s_dropped.swap(s_glowItems);   // GlowDrawAll draws s_glowItems (Glow_Render rebuilds it right after)
	const bool ok = DroppedStamp_SEH(rc);
	s_dropped.swap(s_glowItems);
	VCallAt<void>(rc, 1 /*Release*/);
	if (!ok)
	{
		s_droppedDead = true;
		DebugLog("model glow: exception in the dropped weapon stamp, state restored, dropped weapon glow off");
		return;
	}

	static PlayerStencilSettings st;
	ModelSettings(st, true, false, { { kCmpEqual, kRefDroppedSeen, kRed, false, kRefBits }, { kCmpEqual, kRefDroppedHidden, kGreen, false, kRefBits } });
	Rgba(st.glowVisible, g_esxDroppedGlowVisColor);
	Rgba(st.glowInvisible, g_esxDroppedGlowInvisColor);
	PartColor(st.glowThird, false, g_esxDroppedGlowVisColor);
	const float aNone[4] = {};
	ApplyLook(st, false, 60.f, false, 15.f, false, aNone, 0.f, 1.f, 0.f, 0.f, false, 1.f, 35.f, 1.5f, false, aNone, 0.f, 1.f, 0.f, 0.f);
	PlayerStencil_Submit(st);
}

// building glow / stencil: the dropped weapon pass on esp.cpp DrawBuildings' set (refs 0x56 / 0x57), one pass per
// esp side with that side's look (g_bldEnemy / g_bldTeam). Runs right after the dropped pass; every pass's queued
// clear zeroes the band before the next one stamps (same call queue, enqueue order), the last before the player marks
void ModelGlow_RenderBuildings()
{
	const bool bEnemy = g_espBuildings && (g_bldEnemy.glow || g_bldEnemy.stencil);
	const bool bTeam  = g_espBldTeam && (g_bldTeam.glow || g_bldTeam.stencil);
	if ((!bEnemy && !bTeam) || !Aim_Active() || !Esp_On() || PlayerStencil_Failed() || s_bldDead) return;
	if (!PipelineFrame()) return;
	if (!g_matSystem || !g_modelRender || !I::RenderView || !I::ClientEntityList || !I::EngineClient) return;
	auto pLocal = H::Entities.GetLocal();
	if (!pLocal || !EnsureGlowMatColor()) return;

	auto Pass = [&](const BldLook& L, bool bTeamSide)
	{
		static std::vector<GlowItem> s_bld;
		s_bld.clear();
		for (auto pEntity : H::Entities.GetGroup(EntityEnum::BuildingAll))
		{
			auto pObj = pEntity ? pEntity->As<CBaseObject>() : nullptr;
			if (!pObj || pObj->IsDormant() || pObj->m_bPlacing() || pObj->m_bCarried() || !pObj->ShouldDraw()) continue;
			if ((pObj->m_iTeamNum() == pLocal->m_iTeamNum()) != bTeamSide) continue;
			if (bTeamSide && g_espBldTeamOwnOnly && pObj->m_hBuilder().Get() != pLocal) continue;
			if (OnScreen(pObj)) s_bld.push_back(GlowItem{ pObj });
		}
		if (s_bld.empty()) return true;

		static PlayerStencilSettings st;   // Submit copies it
		ModelSettings(st, L.glow, L.stencil, { { kCmpEqual, kRefBldSeen, kRed, false, kRefBits }, { kCmpEqual, kRefBldHidden, kGreen, false, kRefBits } });
		Rgba(st.glowVisible, L.glowVisColor);
		Rgba(st.glowInvisible, L.glowInvisColor);
		Rgba(st.glowVisibleOuter, L.glowVisOuterColor);
		Rgba(st.glowInvisibleOuter, L.glowInvisOuterColor);
		PartColor(st.glowThird, false, L.glowVisColor);
		PartColor(st.glowThirdOuter, false, L.glowVisColor);
		Rgba(st.visible, L.stencilVisColor);
		Rgba(st.invisible, L.stencilInvisColor);
		PartColor(st.third, false, L.stencilVisColor);
		ApplyLook(st, L.glowGradient, L.glowGradientInner, L.glowNormalBlend, L.glowThickness,
		          L.glowWave, L.glowWaveColor, L.glowWaveSpeed, L.glowWaveSize, L.glowWaveStrength, L.glowWaveAngle,
		          L.glowPulse, L.glowPulseSpeed, L.glowPulseMin,
		          L.stencilThickness, L.stencilWave, L.stencilWaveColor, L.stencilWaveSpeed, L.stencilWaveSize,
		          L.stencilWaveStrength, L.stencilWaveAngle);

		void* rc = VCallAt<void*>(g_matSystem, kMatSysGetRenderContext);
		if (!rc) return true;
		s_bld.swap(s_glowItems);   // GlowDrawAll + StencilBoxes read s_glowItems (Glow_Render rebuilds it right after)
		const bool ok = DroppedStamp_SEH(rc, kRefBldSeen, kRefBldHidden);
		if (ok) StencilBoxes(st, L.glow && L.glowWave && L.glowWaveFollow, L.stencil && L.stencilWave && L.stencilWaveFollow, false);
		s_bld.swap(s_glowItems);
		VCallAt<void>(rc, 1 /*Release*/);
		if (!ok) return false;
		PlayerStencil_Submit(st);
		return true;
	};
	if ((bEnemy && !Pass(g_bldEnemy, false)) || (bTeam && !Pass(g_bldTeam, true)))
	{
		s_bldDead = true;
		DebugLog("model glow: exception in the building stamp, state restored, building glow / stencil off");
	}
}
