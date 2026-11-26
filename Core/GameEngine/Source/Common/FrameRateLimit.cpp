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

#include "PreRTS.h"
#include "Common/FrameRateLimit.h"

// GeneralsX @build BenderAI 12/02/2026 Platform-specific high-resolution timing
#ifndef _WIN32
#include <time.h>    // clock_gettime, nanosleep
#include <errno.h>   // EINTR
#endif

FrameRateLimit::FrameRateLimit()
{
	m_period = 0;
#ifdef _WIN32
	LARGE_INTEGER freq;
	LARGE_INTEGER start;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&start);
	m_freq = freq.QuadPart;
	m_start = start.QuadPart;
	m_deadline = start.QuadPart;
#else
	// Linux: Use CLOCK_MONOTONIC for high-resolution timing.
	struct timespec start;
	clock_gettime(CLOCK_MONOTONIC, &start);
	m_freq = 1000000000; // nanoseconds per second
	const Int64 tickValue = static_cast<Int64>(start.tv_sec) * 1000000000 + start.tv_nsec;
	m_start = tickValue;
	m_deadline = tickValue;
#endif
}

Real FrameRateLimit::wait(UnsignedInt maxFps)
{
	PROFILER_SECTION;

	// Keep the same monotonic time base for both elapsed time and deadlines.
	const auto readClock = []() -> Int64
	{
#ifdef _WIN32
		LARGE_INTEGER tick;
		QueryPerformanceCounter(&tick);
		return tick.QuadPart;
#else
		struct timespec tick;
		clock_gettime(CLOCK_MONOTONIC, &tick);
		return static_cast<Int64>(tick.tv_sec) * 1000000000LL + tick.tv_nsec;
#endif
	};

	Int64 now = readClock();
	// UncappedFpsValue itself is a sentinel, not a one-microsecond target.
	if (maxFps == 0 || maxFps >= RenderFpsPreset::UncappedFpsValue)
	{
		const Int64 elapsed = now - m_start;
		m_start = now;
		m_deadline = now;
		m_period = 0;
		return static_cast<Real>(elapsed) / static_cast<Real>(m_freq);
	}

	const Int64 rawPeriod = m_freq / maxFps;
	const Int64 period = rawPeriod > 0 ? rawPeriod : 1;
	if (m_period != period)
	{
		// Re-anchor on rate changes, not on every late frame.
		m_period = period;
		m_deadline = m_start + period;
	}

	// A late frame must be presented immediately. Waiting another full
	// period here compounds CPU/GPU stalls and can halve effective FPS.
	if (now < m_deadline)
	{
#ifdef _WIN32
		const Int64 remaining = m_deadline - now;
		const DWORD waitMs = static_cast<DWORD>(
			static_cast<double>(remaining) * 1000.0 / static_cast<double>(m_freq));
		if (waitMs > 0)
		{
			Sleep(waitMs);
		}
		do
		{
			now = readClock();
		}
		while (now < m_deadline);
#else
		// Retry interrupted sleeps against the original deadline; do not
		// burn a CPU core spinning during scheduler interruptions.
		while (now < m_deadline)
		{
			const Int64 remaining = m_deadline - now;
			struct timespec sleepTime;
			sleepTime.tv_sec = static_cast<time_t>(remaining / 1000000000LL);
			sleepTime.tv_nsec = static_cast<long>(remaining % 1000000000LL);
			const int result = nanosleep(&sleepTime, nullptr);
			const int sleepError = errno;
			now = readClock();
			if (result != 0 && sleepError != EINTR)
			{
				break;
			}
		}
#endif
	}

	const Int64 elapsed = now - m_start;
	m_start = now;
	// Skip missed slots without a catch-up loop; the next target is on
	// the existing cadence and strictly after the actual wake time.
	if (now >= m_deadline)
	{
		m_deadline += ((now - m_deadline) / period + 1) * period;
	}
	return static_cast<Real>(elapsed) / static_cast<Real>(m_freq);
}

const UnsignedInt RenderFpsPreset::s_fpsValues[] = {
#if defined(GENERALS_ONLINE_HIGH_FPS_SERVER)
	60, 65, 70, 72, 75, 80, 85, 90, 100, 110, 120, 144, 240, 480, UncappedFpsValue };
#else
	30, 50, 56, 60, 65, 70, 72, 75, 80, 85, 90, 100, 110, 120, 144, 240, 480, UncappedFpsValue };
#endif

static_assert(LOGICFRAMES_PER_SECOND <= GENERALS_ONLINE_HIGH_FPS_LIMIT, "Min FPS values need to be revisited!");

UnsignedInt RenderFpsPreset::getNextFpsValue(UnsignedInt value)
{
	const Int first = 0;
	const Int last = ARRAY_SIZE(s_fpsValues) - 1;
	for (Int i = first; i < last; ++i)
	{
		if (value >= s_fpsValues[i] && value < s_fpsValues[i + 1])
		{
			return s_fpsValues[i + 1];
		}
	}
	return s_fpsValues[last];
}

UnsignedInt RenderFpsPreset::getPrevFpsValue(UnsignedInt value)
{
	const Int first = 0;
	const Int last = ARRAY_SIZE(s_fpsValues) - 1;
	for (Int i = last; i > first; --i)
	{
		if (value <= s_fpsValues[i] && value > s_fpsValues[i - 1])
		{
			return s_fpsValues[i - 1];
		}
	}
	return s_fpsValues[first];
}

UnsignedInt RenderFpsPreset::changeFpsValue(UnsignedInt value, FpsValueChange change)
{
	switch (change)
	{
	default:
	case FpsValueChange_Increase: return getNextFpsValue(value);
	case FpsValueChange_Decrease: return getPrevFpsValue(value);
	}
}

UnsignedInt LogicTimeScaleFpsPreset::getNextFpsValue(UnsignedInt value)
{
	return value + StepFpsValue;
}

UnsignedInt LogicTimeScaleFpsPreset::getPrevFpsValue(UnsignedInt value)
{
	if (value - StepFpsValue < MinFpsValue)
	{
		return MinFpsValue;
	}
	else
	{
		return value - StepFpsValue;
	}
}

UnsignedInt LogicTimeScaleFpsPreset::changeFpsValue(UnsignedInt value, FpsValueChange change)
{
	switch (change)
	{
	default:
	case FpsValueChange_Increase: return getNextFpsValue(value);
	case FpsValueChange_Decrease: return getPrevFpsValue(value);
	}
}
