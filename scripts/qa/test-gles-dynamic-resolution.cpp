// GeneralsX @performance Claude 11/12/2026 Host regression for the GLES dynamic resolution
// controller (Core/Libraries/Source/d3d8gles/src/gles_dynamic_resolution.h).
//
//   scripts/qa/test-gles-dynamic-resolution.sh
// (g++ with AddressSanitizer and UBSan, every warning an error).
//
// The frame model is the engine's: the engine thread spends cpuMs building a frame, then blocks
// in present() until the render thread has finished the previous one (renderMs, which scales with
// the scene's pixel count when the GPU is the limit), then the limiter rounds the frame up to the
// cap. waitMs is that block, frameMs the whole interval -- the two numbers the pipeline feeds in.

#include "gles_dynamic_resolution.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
	if (!ok) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		g_failures++;
	} else {
		std::printf("PASS: %s\n", what);
	}
}

struct Run
{
	int changes = 0;
	int minPercent = 100;
	int finalPercent = 100;
	double secondsToFirstChange = -1.0;
	double lastFrameMs = 0.0;
};

// renderCost(percent, seconds) -> render-thread ms for that frame; cpuMs is the engine's own work.
Run simulate(gxrt::DynamicResolution &dyn, double seconds, double capMs, double cpuMs,
             const std::function<double(int, double)> &renderCost)
{
	Run run;
	double t = 0.0;
	while (t < seconds) {
		const double render = renderCost(dyn.percent(), t);
		const double wait = render > cpuMs ? render - cpuMs : 0.0;
		double frame = cpuMs + wait;
		if (frame < capMs)
			frame = capMs;
		t += frame / 1000.0;
		run.lastFrameMs = frame;
		if (dyn.onFrame(frame, wait)) {
			run.changes++;
			if (run.secondsToFirstChange < 0.0)
				run.secondsToFirstChange = t;
		}
		if (dyn.percent() < run.minPercent)
			run.minPercent = dyn.percent();
	}
	run.finalPercent = dyn.percent();
	return run;
}

double gpuBound(double msAtFull, int percent)
{
	const double s = percent / 100.0;
	return msAtFull * s * s;
}

const double kCap60 = 1000.0 / 60.0;
const double kCap30 = 1000.0 / 30.0;

} // namespace

int main()
{
	{
		gxrt::DynamicResolution dyn;
		dyn.reset(100);
		check(dyn.levels() == 5 && dyn.percent() == 100, "off: 100, 90, 80, 70, 60");
		dyn.reset(77);
		check(dyn.levels() == 3 && dyn.percent() == 77, "ultra: 77, 70, 60");
		dyn.reset(67);
		check(dyn.levels() == 2, "quality: 67, 60");
		dyn.reset(59);
		check(dyn.levels() == 1, "balanced is already below the floor: no dynamic steps");
		dyn.reset(50);
		check(dyn.levels() == 1, "performance: no dynamic steps");
	}

	{
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 600.0, kCap60, 9.0, [](int p, double) { return gpuBound(12.0, p); });
		check(r.changes == 0 && r.finalPercent == 100, "light scene at 60 fps never changes the resolution");
	}

	{
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 600.0, kCap30, 30.0, [](int, double) { return 5.0; });
		check(r.changes == 0, "CPU-bound game logic at a 30 fps cap never changes the resolution");
	}

	{
		// The Mali battle of logs-42/47: GPU-bound at ~44 fps on full resolution.
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 600.0, kCap60, 10.0, [](int p, double) { return gpuBound(22.7, p); });
		std::printf("  GPU-bound battle: %d changes, settled at %d%%, first step after %.1f s, frame %.2f ms\n",
			r.changes, r.finalPercent, r.secondsToFirstChange, r.lastFrameMs);
		check(r.finalPercent < 100 && r.finalPercent >= 60, "GPU-bound battle steps the scene down");
		check(r.lastFrameMs <= kCap60 + 0.01, "GPU-bound battle reaches the 60 fps cap again");
		check(r.secondsToFirstChange > 1.5 && r.secondsToFirstChange < 4.0, "first step needs ~2 s of evidence");
		check(r.changes <= 8, "GPU-bound battle settles instead of oscillating");
	}

	{
		// Render thread limited by driver CPU work: pixels do not matter.
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 600.0, kCap60, 10.0, [](int, double) { return 24.0; });
		std::printf("  driver-bound: %d changes, final %d%%\n", r.changes, r.finalPercent);
		check(r.finalPercent == 100, "a step that does not help is undone");
		check(r.changes <= 12, "useless steps back off (30 s, doubling to 240 s)");
	}

	{
		// Battle for 60 s, then a quiet base: back to full resolution.
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 120.0, kCap60, 10.0, [](int p, double t) {
			return t < 60.0 ? gpuBound(26.0, p) : gpuBound(9.0, p);
		});
		std::printf("  battle then calm: %d changes, min %d%%, final %d%%\n", r.changes, r.minPercent, r.finalPercent);
		check(r.minPercent < 100, "battle stepped down");
		check(r.finalPercent == 100, "calm returns to full resolution");
	}

	{
		// Load sits exactly where full resolution is just too slow: stepping up relapses, so the
		// controller must space its attempts out rather than pump the resolution every few seconds.
		gxrt::DynamicResolution dyn;
		const Run r = simulate(dyn, 600.0, kCap60, 10.0, [](int p, double) {
			return p >= 100 ? 19.5 : gpuBound(19.5, p) * 0.7;
		});
		std::printf("  borderline: %d changes in 10 min, final %d%%\n", r.changes, r.finalPercent);
		check(r.changes <= 24, "borderline load does not pump the resolution");
	}

	{
		gxrt::DynamicResolution dyn;
		for (int i = 0; i < 2000; i++)
			dyn.onFrame(i % 3 == 0 ? 400.0 : 30.0, 20.0);
		check(dyn.percent() == 100, "stall frames break every window: no decision from them");
	}

	{
		gxrt::DynamicResolution dyn;
		for (int i = 0; i < 20000; i++) {
			if (i % 20 == 0)
				dyn.onSceneless(30.0);
			else
				dyn.onFrame(30.0, 20.0);
		}
		check(dyn.percent() == 100, "frames without a scene interrupt every window");
	}

	if (g_failures) {
		std::fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("ALL PASS\n");
	return 0;
}
