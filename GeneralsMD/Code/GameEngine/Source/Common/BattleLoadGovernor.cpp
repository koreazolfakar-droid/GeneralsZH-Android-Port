/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

////////////////////////////////////////////////////////////////////////////////
//
// BattleLoadGovernor.cpp -- see BattleLoadGovernor.h for the why and the rules.
//
////////////////////////////////////////////////////////////////////////////////

#include "PreRTS.h"	// This must go first in EVERY cpp file in the GameEngine

#include "Common/BattleLoadGovernor.h"

#include "Common/FramePacer.h"
#include "Common/GameLOD.h"
#include "Common/GlobalData.h"
#include "GameClient/ParticleSys.h"
#include "GameLogic/GameLogic.h"
#include "GXTrace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static BattleLoadGovernor s_battleLoadGovernor;
BattleLoadGovernor *TheBattleLoadGovernor = &s_battleLoadGovernor;

namespace
{
	// Escalation: the fast average must sit this far over budget for this many frames.
	const Real OVER_BUDGET_RATIO = 1.15f;
	const Int OVER_BUDGET_FRAMES = 8;
	// A single frame this far over budget is a spike; this many in the window escalates at once.
	const Real SPIKE_RATIO = 2.2f;
	const Int SPIKES_TO_ESCALATE = 3;
	const Int SPIKE_WINDOW_FRAMES = 45;
	// Frames to wait after a step up before the next one, so the cut can show in the numbers.
	const Int ESCALATE_COOLDOWN_FRAMES = 15;
	// Frames to ignore after a step down before judging it.
	const Int DEESCALATE_SETTLE_FRAMES = 30;
	// Recovery: quiet time (ms) at or under budget before stepping down a tier.
	const Real QUIET_RATIO = 1.03f;
	const Real RECOVER_HOLD_MIN_MS = 5000.0f;
	const Real RECOVER_HOLD_MAX_MS = 40000.0f;
	// A relapse this soon after a step down counts against the recovery hold.
	const Int RELAPSE_FRAMES = 150;
	// Wall time above which a frame is not load at all (app in background, a load screen, a
	// debugger): ignore it rather than read it as a battle.
	const Real IGNORE_FRAME_MS = 1000.0f;
	// How many frames a particle trim is spread over.
	const Int TRIM_FRAMES = 6;

	struct TierSpec
	{
		Real particleScale;        ///< of the player's MaxParticleCount
		Real fieldParticleScale;   ///< of the player's MaxFieldParticleCount
		Bool heatEffects;          ///< may stay on (subject to the player's setting)
		Bool shadowVolumes;
		Bool shadowDecals;
		Int particleLODCeiling;    ///< DynamicGameLODLevel the particle half of the dynamic LOD may not exceed
	};

	const TierSpec TIERS[BattleLoadGovernor::TIER_COUNT] =
	{
		// particles field  heat   volumes decals ceiling
		{ 1.00f,    1.00f,  TRUE,  TRUE,   TRUE,  DYNAMIC_GAME_LOD_VERY_HIGH },
		{ 0.75f,    1.00f,  FALSE, TRUE,   TRUE,  DYNAMIC_GAME_LOD_HIGH },
		{ 0.50f,    0.75f,  FALSE, FALSE,  TRUE,  DYNAMIC_GAME_LOD_MEDIUM },
		{ 0.30f,    0.60f,  FALSE, FALSE,  FALSE, DYNAMIC_GAME_LOD_LOW },
		{ 0.15f,    0.50f,  FALSE, FALSE,  FALSE, DYNAMIC_GAME_LOD_LOW },
	};

	const Int MIN_PARTICLE_CAP = 100;
	const Int MIN_FIELD_PARTICLE_CAP = 30;

	Int scaledCap(Int userCap, Real scale, Int floorCap)
	{
		if (userCap <= 0)
			return userCap;	// the player turned them off (or left it unlimited): not ours to change
		Int cap = (Int)((Real)userCap * scale + 0.5f);
		if (cap < floorCap)
			cap = floorCap;
		return cap < userCap ? cap : userCap;
	}

	Bool computeEnabled()
	{
		const char *env = getenv("GX_LOAD_GOVERNOR");
		if (env != nullptr && (strcmp(env, "0") == 0 || strcmp(env, "off") == 0))
			return FALSE;
		FILE *marker = fopen("gx_no_load_governor.txt", "r");
		if (marker != nullptr)
		{
			fclose(marker);
			return FALSE;
		}
		return TRUE;
	}

	Real budgetMs()
	{
		// One logic step: a frame slower than this slows the simulation, and in a lockstep
		// game every peer with it. If the player capped rendering below the logic rate, the
		// cap is the budget (the game already runs at that pace by choice).
		Int fps = LOGICFRAMES_PER_SECOND;
		if (TheFramePacer != nullptr && TheFramePacer->isActualFramesPerSecondLimitEnabled())
		{
			const Int cap = TheFramePacer->getActualFramesPerSecondLimit();
			if (cap > 0 && cap < fps)
				fps = cap;
		}
		return 1000.0f / (Real)fps;
	}
}

BattleLoadGovernor::BattleLoadGovernor()
{
	m_enabled = TRUE;	// decided for real on the first frame, once the working directory is the game folder
	m_haveBaseline = FALSE;
	m_tier = TIER_NONE;
	memset(&m_user, 0, sizeof(m_user));
	memset(&m_written, 0, sizeof(m_written));
	m_fastAvgMs = 0.0f;
	m_slowAvgMs = 0.0f;
	m_overFrames = 0;
	for (Int i = 0; i < 8; ++i)
		m_spikeFrames[i] = -100000;
	m_spikeHead = 0;
	m_frameNumber = 0;
	m_lastEscalateFrame = -100000;
	m_lastDeescalateFrame = -100000;
	m_quietMs = 0.0f;
	m_recoverHoldMs = RECOVER_HOLD_MIN_MS;
	m_trimFramesLeft = 0;
	m_suspended = FALSE;
}

void BattleLoadGovernor::setSuspended(Bool suspended)
{
	if (suspended && !m_suspended)
		releaseToUser();
	m_suspended = suspended;
}

Int BattleLoadGovernor::getParticleLODCeiling() const
{
	if (!m_enabled)
		return DYNAMIC_GAME_LOD_VERY_HIGH;
	return TIERS[m_tier].particleLODCeiling;
}

Bool BattleLoadGovernor::isActiveContext() const
{
	if (TheGameLogic == nullptr || TheGlobalData == nullptr || TheWritableGlobalData == nullptr)
		return FALSE;
	if (!TheGameLogic->isInGame() || TheGameLogic->isInShellGame())
		return FALSE;
	if (TheGameLogic->isGamePaused())
		return FALSE;
	if (TheFramePacer != nullptr && (TheFramePacer->isGameHalted() || TheFramePacer->isTimeFrozen()))
		return FALSE;
	// The first couple of seconds after a load are texture uploads and shader warm-up, not battle.
	if (TheGameLogic->getFrame() < (UnsignedInt)(LOGICFRAMES_PER_SECOND * 2))
		return FALSE;
	return TRUE;
}

void BattleLoadGovernor::captureBaseline()
{
	m_user.useHeatEffects = TheGlobalData->m_useHeatEffects;
	m_user.useShadowVolumes = TheGlobalData->m_useShadowVolumes;
	m_user.useShadowDecals = TheGlobalData->m_useShadowDecals;
	m_user.maxParticleCount = TheGlobalData->m_maxParticleCount;
	m_user.maxFieldParticleCount = TheGlobalData->m_maxFieldParticleCount;
	m_written = m_user;
	m_haveBaseline = TRUE;
}

// Anything that differs from what the governor last wrote was changed by someone else --
// the options menu, the "lower details" hotkey, a map script, the existing dynamic LOD.
// That value is the new intent: adopt it as the baseline for that setting.
void BattleLoadGovernor::adoptExternalChanges()
{
	Bool changed = FALSE;
	if (TheGlobalData->m_useHeatEffects != m_written.useHeatEffects)
	{
		m_user.useHeatEffects = TheGlobalData->m_useHeatEffects;
		changed = TRUE;
	}
	if (TheGlobalData->m_useShadowVolumes != m_written.useShadowVolumes)
	{
		m_user.useShadowVolumes = TheGlobalData->m_useShadowVolumes;
		changed = TRUE;
	}
	if (TheGlobalData->m_useShadowDecals != m_written.useShadowDecals)
	{
		m_user.useShadowDecals = TheGlobalData->m_useShadowDecals;
		changed = TRUE;
	}
	if (TheGlobalData->m_maxParticleCount != m_written.maxParticleCount)
	{
		m_user.maxParticleCount = TheGlobalData->m_maxParticleCount;
		changed = TRUE;
	}
	if (TheGlobalData->m_maxFieldParticleCount != m_written.maxFieldParticleCount)
	{
		m_user.maxFieldParticleCount = TheGlobalData->m_maxFieldParticleCount;
		changed = TRUE;
	}
	if (changed)
	{
		// Re-derive this tier's values from the new baseline.
		applyTier(m_tier);
	}
}

void BattleLoadGovernor::writeSettings(const Baseline &s)
{
	TheWritableGlobalData->m_useHeatEffects = s.useHeatEffects;
	TheWritableGlobalData->m_useShadowVolumes = s.useShadowVolumes;
	TheWritableGlobalData->m_useShadowDecals = s.useShadowDecals;
	TheWritableGlobalData->m_maxParticleCount = s.maxParticleCount;
	TheWritableGlobalData->m_maxFieldParticleCount = s.maxFieldParticleCount;
	m_written = s;
}

void BattleLoadGovernor::applyTier(Int tier)
{
	const TierSpec &spec = TIERS[tier];
	Baseline s;
	s.useHeatEffects = m_user.useHeatEffects && spec.heatEffects;
	s.useShadowVolumes = m_user.useShadowVolumes && spec.shadowVolumes;
	s.useShadowDecals = m_user.useShadowDecals && spec.shadowDecals;
	s.maxParticleCount = scaledCap(m_user.maxParticleCount, spec.particleScale, MIN_PARTICLE_CAP);
	s.maxFieldParticleCount = scaledCap(m_user.maxFieldParticleCount, spec.fieldParticleScale, MIN_FIELD_PARTICLE_CAP);
	writeSettings(s);

	if (TheGameLODManager != nullptr)
		TheGameLODManager->refreshParticleLOD();
}

void BattleLoadGovernor::setTier(Int tier, const char *reason)
{
	if (tier < TIER_NONE)
		tier = TIER_NONE;
	if (tier > TIER_EMERGENCY)
		tier = TIER_EMERGENCY;
	if (tier == m_tier)
		return;

	const Int previous = m_tier;
	m_tier = tier;
	applyTier(tier);

	if (tier > previous)
		m_trimFramesLeft = TRIM_FRAMES;

	GX_PERF_TRACE("[GX-PERF] load governor frame %u: tier %d -> %d (%s) fastAvg=%.1fms slowAvg=%.1fms budget=%.1fms particles=%u cap=%d shadows=%d/%d heat=%d\n",
		TheGameLogic ? (unsigned)TheGameLogic->getFrame() : 0u,
		previous, tier, reason,
		(double)m_fastAvgMs, (double)m_slowAvgMs, (double)budgetMs(),
		TheParticleSystemManager ? (unsigned)TheParticleSystemManager->getParticleCount() : 0u,
		(int)TheGlobalData->m_maxParticleCount,
		(int)TheGlobalData->m_useShadowVolumes, (int)TheGlobalData->m_useShadowDecals,
		(int)TheGlobalData->m_useHeatEffects);
}

// The particle cap only bites when a new particle is created, so after a step up the pool
// can sit far above the new cap for seconds -- exactly while the frame is already late.
// Spread the excess over a few frames instead, oldest and least important first. Area
// effects (toxin, radiation and fire fields the player needs to see), CRITICAL and
// ALWAYS_RENDER particles are below nobody's knife.
void BattleLoadGovernor::trimParticles()
{
	if (m_trimFramesLeft <= 0 || TheParticleSystemManager == nullptr)
		return;

	const Int cap = TheGlobalData->m_maxParticleCount;
	const Int count = (Int)TheParticleSystemManager->getParticleCount();
	if (cap <= 0 || count <= cap)
	{
		m_trimFramesLeft = 0;
		return;
	}

	const Int excess = count - cap;
	Int now = (excess + m_trimFramesLeft - 1) / m_trimFramesLeft;
	if (now > 0)
		TheParticleSystemManager->removeOldestParticles((UnsignedInt)now, AREA_EFFECT);
	--m_trimFramesLeft;
}

void BattleLoadGovernor::releaseToUser()
{
	if (m_haveBaseline && TheWritableGlobalData != nullptr)
	{
		// Only settings still holding what the governor wrote are handed back; a value someone
		// else set since is theirs and stays.
		adoptExternalChanges();
		const Int previous = m_tier;
		m_tier = TIER_NONE;
		writeSettings(m_user);
		if (TheGameLODManager != nullptr)
			TheGameLODManager->refreshParticleLOD();
		if (previous != TIER_NONE)
		{
			GX_PERF_TRACE("[GX-PERF] load governor: tier %d -> 0 (released to player settings)\n", previous);
		}
	}
	m_haveBaseline = FALSE;
	m_tier = TIER_NONE;
	m_fastAvgMs = 0.0f;
	m_slowAvgMs = 0.0f;
	m_overFrames = 0;
	for (Int i = 0; i < 8; ++i)
		m_spikeFrames[i] = -100000;
	m_quietMs = 0.0f;
	m_recoverHoldMs = RECOVER_HOLD_MIN_MS;
	m_trimFramesLeft = 0;
}

void BattleLoadGovernor::onFrame(Real frameMs)
{
	static Bool s_decided = FALSE;
	if (!s_decided)
	{
		s_decided = TRUE;
		m_enabled = computeEnabled();
		GX_PERF_TRACE("[GX-PERF] load governor %s\n", m_enabled ? "enabled" : "disabled (gx_no_load_governor.txt / GX_LOAD_GOVERNOR=0)");
	}
	if (!m_enabled)
		return;
	if (m_suspended)
	{
		// The options menu closes through DestroyOptionsLayout() in a game; should some other
		// path ever close it, a suspension must not outlive the game it was opened in.
		if (TheGameLogic == nullptr || !TheGameLogic->isInGame() || TheGameLogic->isInShellGame())
			m_suspended = FALSE;
		return;
	}

	if (!isActiveContext())
	{
		// Out of a battle (menus, score screen, shell map, load) the player's own settings
		// apply, and nothing reduced may leak into the options menu or the next game. Paused
		// or halted keeps the current tier: the battle is still there when it resumes.
		const Bool outOfBattle = TheGameLogic == nullptr || !TheGameLogic->isInGame() || TheGameLogic->isInShellGame();
		if (outOfBattle && m_haveBaseline)
			releaseToUser();
		return;
	}

	if (!m_haveBaseline)
		captureBaseline();
	else
		adoptExternalChanges();

	++m_frameNumber;
	trimParticles();

	if (frameMs <= 0.0f || frameMs > IGNORE_FRAME_MS)
		return;

	const Real budget = budgetMs();

	// Averages: fast ~6 frames, slow ~1 s at 30 Hz.
	if (m_fastAvgMs <= 0.0f)
	{
		// Seed at no worse than the budget: the first frame back from a load or a pause can be
		// long for reasons that have nothing to do with the battle.
		m_fastAvgMs = frameMs < budget ? frameMs : budget;
		m_slowAvgMs = m_fastAvgMs;
	}
	else
	{
		m_fastAvgMs += (frameMs - m_fastAvgMs) * 0.30f;
		m_slowAvgMs += (frameMs - m_slowAvgMs) * 0.06f;
	}

	// Spike bookkeeping.
	if (frameMs > budget * SPIKE_RATIO)
	{
		m_spikeFrames[m_spikeHead] = m_frameNumber;
		m_spikeHead = (m_spikeHead + 1) % 8;
	}
	Int recentSpikes = 0;
	for (Int i = 0; i < 8; ++i)
	{
		if (m_frameNumber - m_spikeFrames[i] <= SPIKE_WINDOW_FRAMES)
			++recentSpikes;
	}

	if (m_fastAvgMs > budget * OVER_BUDGET_RATIO)
		++m_overFrames;
	else
		m_overFrames = 0;

	// --- Step up ----------------------------------------------------------------------------
	const Bool cooledDown = (m_frameNumber - m_lastEscalateFrame) >= ESCALATE_COOLDOWN_FRAMES;
	const Bool settled = (m_frameNumber - m_lastDeescalateFrame) >= DEESCALATE_SETTLE_FRAMES / 3;
	if (m_tier < TIER_EMERGENCY && cooledDown && settled)
	{
		const char *reason = nullptr;
		if (m_overFrames >= OVER_BUDGET_FRAMES)
			reason = "sustained overload";
		else if (recentSpikes >= SPIKES_TO_ESCALATE)
			reason = "frame spikes";

		if (reason != nullptr)
		{
			// A relapse right after a step down: the lower tier is not enough for this
			// battle, so wait longer before trying it again.
			if ((m_frameNumber - m_lastDeescalateFrame) <= RELAPSE_FRAMES)
			{
				m_recoverHoldMs *= 2.0f;
				if (m_recoverHoldMs > RECOVER_HOLD_MAX_MS)
					m_recoverHoldMs = RECOVER_HOLD_MAX_MS;
			}
			setTier(m_tier + 1, reason);
			m_lastEscalateFrame = m_frameNumber;
			m_overFrames = 0;
			m_quietMs = 0.0f;
			for (Int i = 0; i < 8; ++i)
				m_spikeFrames[i] = -100000;
			return;
		}
	}

	// --- Step down --------------------------------------------------------------------------
	if (m_tier > TIER_NONE)
	{
		if (m_slowAvgMs <= budget * QUIET_RATIO && frameMs <= budget * SPIKE_RATIO)
			m_quietMs += frameMs;
		else
			m_quietMs = 0.0f;

		if (m_quietMs >= m_recoverHoldMs && (m_frameNumber - m_lastEscalateFrame) >= DEESCALATE_SETTLE_FRAMES)
		{
			setTier(m_tier - 1, "recovered");
			m_lastDeescalateFrame = m_frameNumber;
			m_quietMs = 0.0f;
			// Start the next judgment from the budget, not from the pre-cut history.
			m_fastAvgMs = budget;
			m_overFrames = 0;
		}
	}
	else
	{
		m_quietMs = 0.0f;
		// A long calm stretch at full detail earns back the short recovery hold.
		if (m_slowAvgMs <= budget && (m_frameNumber - m_lastEscalateFrame) > LOGICFRAMES_PER_SECOND * 60)
			m_recoverHoldMs = RECOVER_HOLD_MIN_MS;
	}
}
