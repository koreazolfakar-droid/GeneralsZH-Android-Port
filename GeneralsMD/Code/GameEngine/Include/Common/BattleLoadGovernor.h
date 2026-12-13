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
// BattleLoadGovernor.h
//
// GeneralsX @feature Android port 12/12/2026 Battle load governor.
//
// Keeps the frame rate at the simulation rate in very large battles (hundreds of
// infantry and vehicles, artillery, superweapons) by shedding *visual* load the
// moment frames start running late, and giving it back once they stop.
//
// Why: in this engine the logic advances one step per rendered frame. A frame that
// takes longer than one logic step does not just look choppy, it slows the whole game
// down -- and in a lockstep match it slows every peer down. Most of what grows with
// the size of a battle on the client side is particles (explosions, smoke, tracers,
// debris trails), shadow volumes, projected shadows and heat distortion. All four are
// pure presentation: they are drawn by the client, use the client random stream, and
// never reach the logic CRC.
//
// What it never touches: anything the simulation reads. The dynamic-LOD values the
// logic consumes (debris skip, slow-death scale) are left exactly where the existing
// FPS-driven dynamic LOD puts them (and pinned to VeryHigh in lockstep games and
// replays, see GameLODManager::isLogicLODPinned()). The governor only raises a floor
// under the *particle* half of the dynamic LOD, lowers the particle cap, and switches
// heat effects and shadows off. So it can never cause a desync.
//
// How:
//   - Each engine frame it is told how long the frame took, wall clock, from one
//     frame start to the next (so it includes GPU back-pressure and present).
//   - The budget is one logic step (1000 / LOGICFRAMES_PER_SECOND ms): the frame time
//     above which the game itself slows down.
//   - A fast moving average catches sustained overload; a spike counter catches the
//     burst of explosions that drops several frames at once. Either steps the tier up
//     one level, with a short cool-down so the cut can take effect before the next.
//   - Recovery is slow and probing: after a quiet period at the budget it steps down
//     one tier. If that brings the overload straight back, the quiet period required
//     next time doubles (up to a cap), so it does not oscillate.
//   - Tiers 0..4. 0 is the player's own settings, 4 is an emergency floor.
//   - On a tier change the particle pool above the new cap is trimmed over a few
//     frames (oldest, lowest priority first; area effects such as toxin fields and
//     anything ALWAYS_RENDER are kept) instead of waiting for it to burn out.
//   - Leaving the game, or opening the options menu, hands every setting back exactly
//     as the player left it, so nothing the governor did is ever written to the
//     preferences file. A setting changed behind its back (options menu, the
//     "lower details" hotkey, a script) becomes the new baseline.
//
// Opt-out: a "gx_no_load_governor.txt" marker in the game folder, or the environment
// variable GX_LOAD_GOVERNOR=0.
// Logging: tier changes are logged on the [GX-PERF] channel (gx_perf.txt).
//
////////////////////////////////////////////////////////////////////////////////

#pragma once

#include "Lib/BaseType.h"

class BattleLoadGovernor
{
public:
	enum
	{
		TIER_NONE = 0,       ///< the player's own settings
		TIER_LIGHT = 1,      ///< heat effects off, particles 75%
		TIER_MEDIUM = 2,     ///< + shadow volumes off, particles 50%
		TIER_HEAVY = 3,      ///< + projected/decal shadows off, particles 30%
		TIER_EMERGENCY = 4,  ///< particles 15%, field particles halved
		TIER_COUNT
	};

	BattleLoadGovernor();

	/// Called once per engine frame with the wall time of the previous full frame.
	void onFrame(Real frameMs);

	/// Give every setting back to the player and go back to tier 0. Safe to call at any time.
	void releaseToUser();

	/// Hand everything back and stay out while the options menu is open, so the menu shows and
	/// saves the player's own values; the next frame after resuming re-reads them as the baseline.
	void setSuspended(Bool suspended);

	Int getTier() const { return m_tier; }
	Bool isEnabled() const { return m_enabled; }

	/// Particle-only dynamic LOD floor the governor wants right now (DYNAMIC_GAME_LOD_VERY_HIGH = none).
	Int getParticleLODCeiling() const;

private:
	struct Baseline
	{
		Bool useHeatEffects;
		Bool useShadowVolumes;
		Bool useShadowDecals;
		Int maxParticleCount;
		Int maxFieldParticleCount;
	};

	Bool isActiveContext() const;
	void captureBaseline();
	void adoptExternalChanges();
	void applyTier(Int tier);
	void writeSettings(const Baseline &s);
	void trimParticles();
	void setTier(Int tier, const char *reason);

	Bool m_enabled;
	Bool m_haveBaseline;
	Int m_tier;

	Baseline m_user;      ///< what the player had before the governor touched anything
	Baseline m_written;   ///< what the governor last wrote; anything else is a change by someone else

	Real m_fastAvgMs;     ///< ~6-frame average
	Real m_slowAvgMs;     ///< ~1-second average
	Int m_overFrames;     ///< consecutive frames with the fast average over budget
	Int m_spikeFrames[8]; ///< frame numbers of recent spikes (ring)
	Int m_spikeHead;
	Int m_frameNumber;
	Int m_lastEscalateFrame;
	Int m_lastDeescalateFrame;
	Real m_quietMs;       ///< time spent continuously at or under budget
	Real m_recoverHoldMs; ///< quiet time required before the next step down (backs off on relapse)
	Int m_trimFramesLeft;
	Bool m_suspended;
};

extern BattleLoadGovernor *TheBattleLoadGovernor;
