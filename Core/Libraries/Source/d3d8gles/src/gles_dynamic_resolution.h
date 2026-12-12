#pragma once

// GeneralsX @performance Claude 11/12/2026 Dynamic resolution for the native GLES backend.
//
// The launcher's upscaler modes already render the 3D scene below the screen's resolution and
// stretch it with SGSR before the interface draws at full resolution (WebGLPipeline::
// upscaleSceneNow). On the Mali test phone 75% took a heavy battle from 44 to 57 fps (logs-47),
// but a fixed mode costs sharpness in every quiet moment to buy frames in the few heavy ones.
// This controller picks the scene scale per moment instead: it steps the scene down only while the
// render side is what holds the frame back, and back up once that pressure is gone.
//
// It only ever sees two numbers per presented frame, both measured on the engine's thread:
//   frameMs  the interval since the previous present, and
//   waitMs   how long this present blocked on the render thread (or, with the render thread off,
//            on the swap itself) -- time the engine had its frame ready and could not hand it on.
// A frame is render-bound when the engine waits a large share of it. That covers a GPU that is
// behind and a driver that is slow on the render thread alike; the second does not get faster
// with fewer pixels, so every step down is on probation and is undone when the frame time does
// not actually improve. Pure logic, no GL and no clock of its own (time is the sum of the frame
// intervals), so it is exercised on a host by scripts/qa/test-gles-dynamic-resolution.cpp.
//
// Nothing here can touch the simulation: only the size of a render target changes.

namespace gxrt {

class DynamicResolution
{
public:
	struct Config
	{
		double windowMs = 1000.0;           // one decision per window of presented frames
		int minFrames = 8;                  // a window needs at least this many frames
		double slowFrameMs = 1000.0 / 55.0; // only below ~55 fps is a frame slow enough to act on
		double overloadWaitFraction = 0.15; // engine blocked on the render side >= 15% of a frame
		double headroomWaitFraction = 0.04; // ... and <= 4% means the render side is keeping up
		int overloadWindows = 2;            // consecutive render-bound windows before a step down
		int headroomWindows = 5;            // consecutive relaxed windows before a step up
		int probationWindows = 2;           // windows after a step down before judging it
		double minGain = 0.05;              // a step down must cut the frame time by 5% to stay
		double stallMs = 250.0;             // longer frames (loading, backgrounding) are not samples
		double downCooldownMs = 30000.0;    // after a useless step down: no new one for this long
		double maxDownCooldownMs = 240000.0;
		double upCooldownMs = 10000.0;      // minimum time between a step and the next step up
		double maxUpCooldownMs = 120000.0;
		double relapseMs = 15000.0;         // a step down this soon after a step up was premature
		double calmMs = 60000.0;            // this long without a step down forgives past relapses
		int floorPercent = 60;              // never below this share of the game's resolution
		int stepPercent = 10;
	};

	static constexpr int kMaxLevels = 8;

	DynamicResolution() { reset(100); }
	explicit DynamicResolution(const Config &config) : m_cfg(config) { reset(100); }

	// basePercent is the scale the player chose (100 = off, or a launcher upscaler mode). It is
	// the ceiling: the controller only ever adds steps below it, down to floorPercent.
	void reset(int basePercent)
	{
		if (basePercent < 1) basePercent = 1;
		if (basePercent > 100) basePercent = 100;
		m_count = 0;
		m_levels[m_count++] = basePercent;
		const int step = m_cfg.stepPercent > 0 ? m_cfg.stepPercent : 10;
		// The next multiple of the step below the base, then every step down to the floor.
		for (int p = ((basePercent - 1) / step) * step; p >= m_cfg.floorPercent && m_count < kMaxLevels; p -= step)
			m_levels[m_count++] = p;
		m_level = 0;
		m_minLevel = levelForCeiling(m_ceilingPercent);
		m_clockMs = 0.0;
		discardWindow();
		m_overStreak = m_headStreak = 0;
		m_probation = 0;
		m_preStepFrameMs = 0.0;
		m_downBlockedUntil = 0.0;
		m_upBlockedUntil = 0.0;
		m_downCooldown = m_cfg.downCooldownMs;
		m_upCooldown = m_cfg.upCooldownMs;
		m_lastUpMs = -1.0e12;
		m_lastDownMs = -1.0e12;
		m_lastFrameMs = m_lastWaitMs = 0.0;
		m_reason = "start";
	}

	int percent() const { return m_levels[m_level]; }
	int ceilingPercent() const { return m_ceilingPercent; }

	// GeneralsX @performance Claude 12/12/2026 An upper bound below the player's scale, set by the
	// thermal policy (gles_perf_policy.h) before the device throttles. A tighter ceiling moves the
	// scene down to it at once; a looser one only re-opens the levels above, which the normal
	// headroom steps then climb back through. Never below floorPercent: the lowest level is the
	// floor. Returns true when percent() changed.
	bool setCeiling(int ceilingPercent)
	{
		if (ceilingPercent > 100) ceilingPercent = 100;
		if (ceilingPercent < 1) ceilingPercent = 1;
		m_ceilingPercent = ceilingPercent;
		m_minLevel = levelForCeiling(ceilingPercent);
		if (m_level >= m_minLevel)
			return false;
		m_level = m_minLevel;
		m_probation = 0;
		m_overStreak = m_headStreak = 0;
		m_upBlockedUntil = max(m_upBlockedUntil, m_clockMs + m_upCooldown);
		m_reason = "thermal ceiling";
		return true;
	}
	int basePercent() const { return m_levels[0]; }
	int levels() const { return m_count; }
	bool reduced() const { return m_level > 0; }
	// The window behind the last change, for the log line that reports it.
	double lastFrameMs() const { return m_lastFrameMs; }
	double lastWaitMs() const { return m_lastWaitMs; }
	const char *reason() const { return m_reason; }

	// A presented frame with no 3D scene in it (menus over nothing, loading screens, videos): its
	// timing says nothing about the scene's cost, so the window in progress is dropped.
	void onSceneless(double frameMs)
	{
		m_clockMs += frameMs > 0.0 ? frameMs : 0.0;
		discardWindow();
	}

	// One presented frame with a scene. Returns true when percent() changed.
	bool onFrame(double frameMs, double waitMs)
	{
		if (frameMs < 0.0) frameMs = 0.0;
		if (waitMs < 0.0) waitMs = 0.0;
		m_clockMs += frameMs;
		if (frameMs > m_cfg.stallMs) {
			discardWindow();
			return false;
		}
		m_winFrames++;
		m_winFrameMs += frameMs;
		m_winWaitMs += waitMs;
		if (m_winFrameMs < m_cfg.windowMs || m_winFrames < m_cfg.minFrames)
			return false;

		const double avgFrame = m_winFrameMs / m_winFrames;
		const double avgWait = m_winWaitMs / m_winFrames;
		discardWindow();
		m_lastFrameMs = avgFrame;
		m_lastWaitMs = avgWait;

		if (m_probation > 0) {
			if (--m_probation > 0)
				return false;
			if (avgFrame > m_preStepFrameMs * (1.0 - m_cfg.minGain) && m_level > m_minLevel) {
				// Fewer pixels did not make the frame faster: the render side is limited by
				// something else. Undo the step and leave the resolution alone for a while.
				m_level--;
				m_downBlockedUntil = m_clockMs + m_downCooldown;
				m_downCooldown = min(m_downCooldown * 2.0, m_cfg.maxDownCooldownMs);
				m_overStreak = m_headStreak = 0;
				m_reason = "undone, no gain";
				return true;
			}
			m_downCooldown = m_cfg.downCooldownMs;
			return false;
		}

		const bool overloaded = avgFrame > m_cfg.slowFrameMs && avgWait >= m_cfg.overloadWaitFraction * avgFrame;
		const bool headroom = avgWait <= m_cfg.headroomWaitFraction * avgFrame;
		if (overloaded) {
			m_overStreak++;
			m_headStreak = 0;
		} else if (headroom) {
			m_headStreak++;
			m_overStreak = 0;
		} else {
			m_overStreak = m_headStreak = 0;
		}

		if (m_overStreak >= m_cfg.overloadWindows && m_level + 1 < m_count && m_clockMs >= m_downBlockedUntil) {
			if (m_clockMs - m_lastUpMs < m_cfg.relapseMs)
				m_upCooldown = min(m_upCooldown * 2.0, m_cfg.maxUpCooldownMs);
			m_level++;
			m_preStepFrameMs = avgFrame;
			m_probation = m_cfg.probationWindows;
			m_overStreak = m_headStreak = 0;
			m_lastDownMs = m_clockMs;
			m_upBlockedUntil = max(m_upBlockedUntil, m_clockMs + m_upCooldown);
			m_reason = "render-bound";
			return true;
		}
		if (m_headStreak >= m_cfg.headroomWindows && m_level > m_minLevel && m_clockMs >= m_upBlockedUntil) {
			if (m_clockMs - m_lastDownMs >= m_cfg.calmMs)
				m_upCooldown = m_cfg.upCooldownMs;
			m_level--;
			m_headStreak = 0;
			m_lastUpMs = m_clockMs;
			m_upBlockedUntil = m_clockMs + m_upCooldown;
			m_reason = "headroom";
			return true;
		}
		return false;
	}

private:
	static double min(double a, double b) { return a < b ? a : b; }
	static double max(double a, double b) { return a > b ? a : b; }

	// The first level at or below the ceiling; the last level (the floor) when none is.
	int levelForCeiling(int ceilingPercent) const
	{
		for (int i = 0; i < m_count; ++i)
			if (m_levels[i] <= ceilingPercent)
				return i;
		return m_count > 0 ? m_count - 1 : 0;
	}

	void discardWindow()
	{
		m_winFrames = 0;
		m_winFrameMs = 0.0;
		m_winWaitMs = 0.0;
	}

	Config m_cfg;
	int m_levels[kMaxLevels] = {};
	int m_count = 0;
	int m_level = 0;
	int m_minLevel = 0;
	int m_ceilingPercent = 100;
	double m_clockMs = 0.0;
	int m_winFrames = 0;
	double m_winFrameMs = 0.0;
	double m_winWaitMs = 0.0;
	int m_overStreak = 0;
	int m_headStreak = 0;
	int m_probation = 0;
	double m_preStepFrameMs = 0.0;
	double m_downBlockedUntil = 0.0;
	double m_upBlockedUntil = 0.0;
	double m_downCooldown = 0.0;
	double m_upCooldown = 0.0;
	double m_lastUpMs = 0.0;
	double m_lastDownMs = 0.0;
	double m_lastFrameMs = 0.0;
	double m_lastWaitMs = 0.0;
	const char *m_reason = "";
};

} // namespace gxrt
