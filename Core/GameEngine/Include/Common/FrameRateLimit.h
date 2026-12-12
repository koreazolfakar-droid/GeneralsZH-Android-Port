/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 TheSuperHackers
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

#pragma once

#include "Common/GameCommon.h"


class FrameRateLimit
{
public:
	FrameRateLimit();

	Real wait(UnsignedInt maxFps);

	// GeneralsX @performance Claude 12/12/2026 Called on every wait() before it sleeps, with how
	// long the frame's work took since the previous wait() returned and the limiter's period
	// (both in nanoseconds; the period is 0 without a limit). The platform layer feeds it to the
	// OS's performance-hint service; this class stays platform-free. Timing only: no effect on
	// what the frame does or on the logic.
	typedef void (*WorkObserver)(long long workNs, long long periodNs);
	static void setWorkObserver(WorkObserver observer);

private:
	Int64 m_freq;
	Int64 m_start;
	// Scheduled endpoint, independent of the last actual wake time.
	Int64 m_deadline;
	UnsignedInt m_lastMaxFps;
};


enum FpsValueChange
{
	FpsValueChange_Increase,
	FpsValueChange_Decrease,
};


class RenderFpsPreset
{
public:
	enum CPP_11(: UnsignedInt)
	{
		UncappedFpsValue = 1000000,
	};

	static UnsignedInt getNextFpsValue(UnsignedInt value);
	static UnsignedInt getPrevFpsValue(UnsignedInt value);
	static UnsignedInt changeFpsValue(UnsignedInt value, FpsValueChange change);

private:
	static const UnsignedInt s_fpsValues[];
};


class LogicTimeScaleFpsPreset
{
public:
	enum CPP_11(: UnsignedInt)
	{
#if RTS_DEBUG
		MinFpsValue = 5,
#else
		MinFpsValue = LOGICFRAMES_PER_SECOND,
#endif
		StepFpsValue = 5,
	};

	static UnsignedInt getNextFpsValue(UnsignedInt value);
	static UnsignedInt getPrevFpsValue(UnsignedInt value);
	static UnsignedInt changeFpsValue(UnsignedInt value, FpsValueChange change);
};

