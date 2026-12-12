#pragma once

// GeneralsX @performance Claude 12/12/2026 Power mode and thermal policy for the Android engine.
//
// A phone that runs hot does not slow down gracefully: once the SoC crosses its thermal limit the
// kernel cuts CPU and GPU clocks for every thread at once, the engine's frame time doubles in a
// second, and it stays that way until the device cools -- minutes. The dynamic resolution
// (gles_dynamic_resolution.h) only reacts once frames are already slow. This policy acts earlier,
// on what Android itself forecasts: AThermal's status and thermal headroom (1.0 = the device is
// about to throttle hard). Under rising pressure it lowers the CEILING the dynamic resolution may
// render the scene at, so the GPU sheds heat before the governor sheds clocks.
//
// The player's power mode (GXPowerMode in Options.ini, written by the launcher) moves the
// thresholds:
//   performance  act only when the device is already throttling (SEVERE and above);
//   balanced     act from MODERATE, or a forecast headroom of 0.85 -- the default;
//   battery      a standing 75% ceiling, tighter from LIGHT, and ADPF told to prefer efficiency.
//
// Pure logic with no Android, GL or clock dependency (time is passed in), exercised on a host by
// scripts/qa/test-gles-perf-policy.cpp. Only the scene's render size depends on it: nothing here
// can reach the simulation, so replays and lockstep play are unaffected.

#include <cmath>
#include <cstring>

namespace gxperf {

enum class PowerMode { Performance, Balanced, Battery };

inline PowerMode parsePowerMode(const char *value)
{
	if (value != nullptr) {
		if (std::strcmp(value, "performance") == 0) return PowerMode::Performance;
		if (std::strcmp(value, "battery") == 0) return PowerMode::Battery;
	}
	return PowerMode::Balanced;
}

inline const char *powerModeName(PowerMode mode)
{
	switch (mode) {
		case PowerMode::Performance: return "performance";
		case PowerMode::Battery: return "battery";
		default: return "balanced";
	}
}

// AThermalStatus values (android/thermal.h), mirrored so this header stays host-compilable.
enum ThermalStatus {
	kThermalUnknown = -1,
	kThermalNone = 0,
	kThermalLight = 1,
	kThermalModerate = 2,
	kThermalSevere = 3,
	kThermalCritical = 4,
	kThermalEmergency = 5,
	kThermalShutdown = 6,
};

// Pressure 0 (cool) .. 4 (critical) from the status and the forecast headroom; the worse wins.
// A NaN headroom (unsupported, or polled too often) contributes nothing.
inline int thermalPressure(int status, float headroom)
{
	int fromStatus = 0;
	if (status >= kThermalCritical) fromStatus = 4;
	else if (status >= kThermalLight) fromStatus = status;
	int fromHeadroom = 0;
	if (!std::isnan(headroom)) {
		if (headroom >= 0.95f) fromHeadroom = 3;
		else if (headroom >= 0.85f) fromHeadroom = 2;
		else if (headroom >= 0.75f) fromHeadroom = 1;
	}
	return fromStatus > fromHeadroom ? fromStatus : fromHeadroom;
}

// The scene's ceiling, in percent of the game's resolution, for a pressure level.
inline int sceneCeilingPercent(PowerMode mode, int pressure)
{
	static const int kPerformance[5] = { 100, 100, 100, 80, 60 };
	static const int kBalanced[5] = { 100, 100, 85, 70, 60 };
	static const int kBattery[5] = { 75, 70, 70, 60, 60 };
	if (pressure < 0) pressure = 0;
	if (pressure > 4) pressure = 4;
	switch (mode) {
		case PowerMode::Performance: return kPerformance[pressure];
		case PowerMode::Battery: return kBattery[pressure];
		default: return kBalanced[pressure];
	}
}

// Turns samples into a ceiling with hysteresis: a tighter ceiling applies at once (heat is
// already coming), a looser one only after the pressure has stayed lower for relaxMs, so a
// headroom reading wobbling around a threshold does not make the scene sharpen and blur every
// few seconds.
class ThermalGovernor
{
public:
	explicit ThermalGovernor(PowerMode mode = PowerMode::Balanced, double relaxMs = 20000.0)
		: m_mode(mode), m_relaxMs(relaxMs)
	{
		m_ceiling = sceneCeilingPercent(mode, 0);
	}

	PowerMode mode() const { return m_mode; }
	int ceiling() const { return m_ceiling; }
	int pressure() const { return m_pressure; }

	// Returns true when ceiling() changed.
	bool update(double nowMs, int status, float headroom)
	{
		const int pressure = thermalPressure(status, headroom);
		const int target = sceneCeilingPercent(m_mode, pressure);
		if (target < m_ceiling) {
			m_ceiling = target;
			m_pressure = pressure;
			m_relaxSinceMs = -1.0;
			return true;
		}
		if (target == m_ceiling) {
			m_pressure = pressure;
			m_relaxSinceMs = -1.0;
			return false;
		}
		// Looser: wait until it has held for relaxMs.
		if (m_relaxSinceMs < 0.0) {
			m_relaxSinceMs = nowMs;
			return false;
		}
		if (nowMs - m_relaxSinceMs < m_relaxMs)
			return false;
		m_ceiling = target;
		m_pressure = pressure;
		m_relaxSinceMs = -1.0;
		return true;
	}

private:
	PowerMode m_mode;
	double m_relaxMs;
	int m_ceiling = 100;
	int m_pressure = 0;
	double m_relaxSinceMs = -1.0;
};

// What an ADPF session is told a frame should take, in nanoseconds: the limiter's period, or one
// refresh of a 60 Hz display when the limiter is off. Zero work (the first frame) is not a sample;
// neither is a frame longer than a quarter second (loading, backgrounding), which would teach the
// CPU governor to boost for work that is not frame work.
struct HintFrame
{
	static constexpr long long kUncappedTargetNs = 16666667LL;
	static constexpr long long kStallNs = 250000000LL;

	static long long targetNs(long long limiterPeriodNs)
	{
		return limiterPeriodNs > 0 ? limiterPeriodNs : kUncappedTargetNs;
	}

	static bool reportable(long long workNs)
	{
		return workNs > 0 && workNs < kStallNs;
	}
};

} // namespace gxperf
