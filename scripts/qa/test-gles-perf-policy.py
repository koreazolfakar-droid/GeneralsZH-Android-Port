#!/usr/bin/env python3
"""Thermal guard, power modes and ADPF performance hints, run on a host.

1. The pure policy (gles_perf_policy.h) and the dynamic resolution's ceiling
   (gles_dynamic_resolution.h), driven frame by frame.
2. The Android module itself (gles_android_perf.cpp, compiled with __ANDROID__)
   against a fake libandroid.so that records every AThermal / APerformanceHint call:
   the module must find the services by dlsym, keep binder reads off the calling
   thread, size the scene ceiling from the reported heat, and keep one hint session
   over the engine and render threads with the limiter's period as its target.
3. Source wiring: the engine starts the module and installs the limiter's observer,
   the pipeline applies the ceiling, SDL3Main passes GXPowerMode on.

The host fixture does not validate a device's thermal HAL or power HAL.
"""
# GeneralsX @performance Claude 12/12/2026 Cooperate with Android's power management.
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Core/Libraries/Source/d3d8gles/src'

POLICY_TEST = r'''
#include "gles_perf_policy.h"
#include "gles_dynamic_resolution.h"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace gxperf;

int main()
{
	assert(parsePowerMode("performance") == PowerMode::Performance);
	assert(parsePowerMode("battery") == PowerMode::Battery);
	assert(parsePowerMode("balanced") == PowerMode::Balanced);
	assert(parsePowerMode(nullptr) == PowerMode::Balanced);
	assert(parsePowerMode("turbo") == PowerMode::Balanced);

	assert(thermalPressure(kThermalNone, NAN) == 0);
	assert(thermalPressure(kThermalUnknown, NAN) == 0);
	assert(thermalPressure(kThermalModerate, 0.1f) == 2);
	assert(thermalPressure(kThermalNone, 0.86f) == 2);
	assert(thermalPressure(kThermalLight, 0.96f) == 3);
	assert(thermalPressure(kThermalShutdown, 0.0f) == 4);
	std::puts("PASS: pressure takes the worse of status and forecast headroom; NaN headroom is ignored");

	assert(sceneCeilingPercent(PowerMode::Balanced, 0) == 100);
	assert(sceneCeilingPercent(PowerMode::Balanced, 2) == 85);
	assert(sceneCeilingPercent(PowerMode::Performance, 2) == 100);
	assert(sceneCeilingPercent(PowerMode::Performance, 3) == 80);
	assert(sceneCeilingPercent(PowerMode::Battery, 0) == 75);
	for (int p = 0; p <= 4; ++p) {
		assert(sceneCeilingPercent(PowerMode::Performance, p) >= sceneCeilingPercent(PowerMode::Balanced, p));
		assert(sceneCeilingPercent(PowerMode::Balanced, p) >= sceneCeilingPercent(PowerMode::Battery, p));
		assert(sceneCeilingPercent(PowerMode::Battery, p) >= 60);
		if (p > 0) assert(sceneCeilingPercent(PowerMode::Balanced, p) <= sceneCeilingPercent(PowerMode::Balanced, p - 1));
	}
	std::puts("PASS: ceilings are monotonic in pressure, ordered by mode, never below the 60% floor");

	ThermalGovernor g(PowerMode::Balanced, 20000.0);
	assert(g.ceiling() == 100);
	assert(g.update(0, kThermalSevere, NAN) && g.ceiling() == 70);
	assert(!g.update(2000, kThermalNone, 0.2f) && g.ceiling() == 70);
	assert(!g.update(15000, kThermalNone, 0.2f) && g.ceiling() == 70);
	assert(!g.update(18000, kThermalLight, 0.8f) && g.ceiling() == 70);   // still cooler than SEVERE: keep waiting
	assert(g.update(22001, kThermalNone, 0.2f) && g.ceiling() == 100);
	assert(g.update(23000, kThermalModerate, NAN) && g.ceiling() == 85);  // tighter again: at once
	assert(!g.update(24000, kThermalNone, NAN));
	assert(!g.update(30000, kThermalModerate, NAN) && g.ceiling() == 85); // back to the same: relax timer reset
	assert(!g.update(45000, kThermalNone, NAN));
	assert(!g.update(60000, kThermalNone, NAN));
	assert(g.update(65001, kThermalNone, NAN) && g.ceiling() == 100);
	std::puts("PASS: a tighter ceiling applies at once, a looser one only after 20 s of lower pressure");

	assert(HintFrame::targetNs(0) == HintFrame::kUncappedTargetNs);
	assert(HintFrame::targetNs(33333333) == 33333333);
	assert(!HintFrame::reportable(0) && !HintFrame::reportable(300000000) && HintFrame::reportable(9000000));
	std::puts("PASS: hint targets follow the limiter; stalls and the first frame are not reported");

	// The dynamic resolution under a ceiling.
	gxrt::DynamicResolution d;
	d.reset(100);
	assert(d.percent() == 100 && !d.setCeiling(100));
	assert(d.setCeiling(85) && d.percent() == 80 && d.reduced());
	assert(std::string(d.reason()) == "thermal ceiling");
	assert(!d.setCeiling(85));
	// Calm frames for a long time: the controller may climb back only to the ceiling.
	for (int i = 0; i < 4000; ++i) d.onFrame(16.0, 0.0);
	assert(d.percent() == 80);
	// The ceiling relaxes: headroom steps climb back to full size.
	assert(!d.setCeiling(100));
	for (int i = 0; i < 8000; ++i) d.onFrame(16.0, 0.0);
	assert(d.percent() == 100 && !d.reduced());
	// A ceiling below the floor stops at the floor.
	assert(d.setCeiling(10) && d.percent() == 60);
	// reset() keeps the ceiling but starts from the base; the next setCeiling applies it.
	d.reset(100);
	assert(d.percent() == 100 && d.ceilingPercent() == 10);
	assert(d.setCeiling(d.ceilingPercent()) && d.percent() == 60);
	// The player's own scale below the ceiling: the ceiling changes nothing.
	gxrt::DynamicResolution q;
	q.reset(67);
	assert(!q.setCeiling(85) && q.percent() == 67);
	// Render-bound frames step down past the ceiling as before.
	gxrt::DynamicResolution r;
	r.reset(100);
	r.setCeiling(90);
	// Frame cost that scales with the pixel count, so a step down really helps.
	for (int i = 0; i < 400; ++i) {
		const double f = 10.0 + 25.0 * (r.percent() / 100.0) * (r.percent() / 100.0);
		r.onFrame(f, 0.4 * f);
	}
	assert(r.percent() < 90 && r.percent() >= 60);
	std::puts("PASS: the dynamic resolution honours the ceiling, climbs back when it relaxes, keeps its floor");
	std::puts("ALL PASS: policy");
	return 0;
}
'''

FAKE_LIBANDROID = r'''
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <unistd.h>
#include <sys/syscall.h>
extern "C" {
struct AThermalManager { int x; };
struct APerformanceHintManager { int x; };
struct APerformanceHintSession { int x; };
static AThermalManager thermal;
static APerformanceHintManager hints;
static APerformanceHintSession sessions[8];
std::atomic<int> g_status{0};
std::atomic<long> g_thermalCallerTid{0};
float g_headroom = NAN;
int g_sessionsCreated = 0, g_sessionsClosed = 0, g_lastTidCount = 0, g_lastTids[4] = {};
long long g_lastTarget = 0, g_initialTarget = 0, g_reports = 0, g_lastReport = 0;
int g_preferEfficiency = -1;

AThermalManager *AThermal_acquireManager() { return &thermal; }
int AThermal_getCurrentThermalStatus(AThermalManager *m)
{
	g_thermalCallerTid.store((long)syscall(SYS_gettid));
	return m == &thermal ? g_status.load() : -1;
}
float AThermal_getThermalHeadroom(AThermalManager *, int forecast) { return forecast == 10 ? g_headroom : NAN; }

APerformanceHintManager *APerformanceHint_getManager() { return &hints; }
APerformanceHintSession *APerformanceHint_createSession(APerformanceHintManager *m, const int32_t *tids, size_t n, int64_t target)
{
	if (m != &hints || n == 0 || n > 4) return nullptr;
	g_lastTidCount = (int)n;
	for (size_t i = 0; i < n; ++i) g_lastTids[i] = tids[i];
	g_initialTarget = g_lastTarget = target;
	return &sessions[g_sessionsCreated++];
}
int APerformanceHint_updateTargetWorkDuration(APerformanceHintSession *, int64_t t) { g_lastTarget = t; return 0; }
int APerformanceHint_reportActualWorkDuration(APerformanceHintSession *, int64_t w) { ++g_reports; g_lastReport = w; return 0; }
void APerformanceHint_closeSession(APerformanceHintSession *) { ++g_sessionsClosed; }
int APerformanceHint_setPreferPowerEfficiency(APerformanceHintSession *, bool on) { g_preferEfficiency = on ? 1 : 0; return 0; }
}
'''

DRIVER = r'''
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <thread>
#include <unistd.h>
#include <sys/syscall.h>
extern "C" void d3d8gles_perf_start(const char *powerMode);
extern "C" void d3d8gles_perf_stop();
extern "C" void d3d8gles_perf_frame_work(long long workNs, long long limiterPeriodNs);
extern "C" int d3d8gles_perf_scene_ceiling();
namespace gxrt { std::atomic<int> g_renderTid{0}; int renderThreadTid() { return g_renderTid.load(); } }

template <typename T> T *sym(const char *name)
{
	void *lib = dlopen("libandroid.so", RTLD_NOW | RTLD_NOLOAD);
	assert(lib != nullptr);
	return reinterpret_cast<T *>(dlsym(lib, name));
}

int main()
{
	// The module dlopen()s libandroid.so itself; load it here too so the fake's state is reachable.
	assert(dlopen("libandroid.so", RTLD_NOW) != nullptr);
	auto &status = *sym<std::atomic<int>>("g_status");
	auto &headroom = *sym<float>("g_headroom");
	auto &callerTid = *sym<std::atomic<long>>("g_thermalCallerTid");
	int &created = *sym<int>("g_sessionsCreated");
	int &closed = *sym<int>("g_sessionsClosed");
	int &tidCount = *sym<int>("g_lastTidCount");
	int *tids = sym<int>("g_lastTids");
	long long &target = *sym<long long>("g_lastTarget");
	long long &reports = *sym<long long>("g_reports");
	long long &lastReport = *sym<long long>("g_lastReport");
	int &prefer = *sym<int>("g_preferEfficiency");

	status.store(3);  // SEVERE
	headroom = 0.5f;
	d3d8gles_perf_start("battery");
	d3d8gles_perf_start("performance");  // a second start is ignored
	for (int i = 0; i < 200 && d3d8gles_perf_scene_ceiling() != 60; ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	assert(d3d8gles_perf_scene_ceiling() == 60);
	const long self = (long)syscall(SYS_gettid);
	assert(callerTid.load() != 0 && callerTid.load() != self);
	std::puts("PASS: battery mode + SEVERE heat -> 60% ceiling, read on the monitor thread, not the caller's");

	// No render thread yet: a session over the engine thread alone, limiter period as target.
	d3d8gles_perf_frame_work(0, 33333333);
	assert(created == 1 && tidCount == 1 && tids[0] == (int)self && target == 33333333);
	assert(reports == 0);  // the first frame's zero is not a sample
	assert(prefer == 1);
	d3d8gles_perf_frame_work(9000000, 33333333);
	d3d8gles_perf_frame_work(300000000, 33333333);  // a stall: not reported
	assert(reports == 1 && lastReport == 9000000);
	std::puts("PASS: one hint session, target = limiter period, stalls not reported, efficiency preferred in battery mode");

	// The render thread starts: the session is rebuilt over both threads.
	gxrt::g_renderTid.store(424242);
	d3d8gles_perf_frame_work(8000000, 33333333);
	assert(created == 2 && closed == 1 && tidCount == 2 && tids[0] == (int)self && tids[1] == 424242);
	assert(reports == 2);
	// The limit changes (60 fps) and then is lifted: the target follows.
	d3d8gles_perf_frame_work(8000000, 16666666);
	assert(target == 16666666 && created == 2);
	d3d8gles_perf_frame_work(8000000, 0);
	assert(target == 16666667);
	std::puts("PASS: the session follows the render thread and the limiter's period");

	d3d8gles_perf_stop();
	assert(closed == 2);
	std::puts("PASS: stop joins the monitor and closes the session");
	std::puts("ALL PASS: android module");
	return 0;
}
'''

NO_SERVICES = r'''
extern "C" int unrelated() { return 0; }
'''

NO_SERVICES_DRIVER = r'''
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
extern "C" void d3d8gles_perf_start(const char *powerMode);
extern "C" void d3d8gles_perf_stop();
extern "C" void d3d8gles_perf_frame_work(long long workNs, long long limiterPeriodNs);
extern "C" int d3d8gles_perf_scene_ceiling();
namespace gxrt { int renderThreadTid() { return 0; } }
int main()
{
	d3d8gles_perf_start(nullptr);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	assert(d3d8gles_perf_scene_ceiling() == 100);
	for (int i = 0; i < 10; ++i) d3d8gles_perf_frame_work(9000000, 16666666);
	d3d8gles_perf_stop();
	std::puts("PASS: an Android without AThermal/ADPF (API 28-30) runs unchanged at 100%");
	return 0;
}
'''


def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def wiring():
    engine = (ROOT / 'GeneralsMD/Code/GameEngineDevice/Source/SDL3GameEngine.cpp').read_text()
    assert 'getenv("GX_SYSTEM_POWER_MODE")' in engine and ': getenv("GX_POWER_MODE"));' in engine
    assert 'FrameRateLimit::setWorkObserver(&d3d8gles_perf_frame_work);' in engine
    pipeline = (SRC / 'gles_pipeline.cpp').read_text()
    assert 'm_dynRes.setCeiling(d3d8gles_perf_scene_ceiling())' in pipeline
    main = (ROOT / 'GeneralsMD/Code/Main/SDL3Main.cpp').read_text()
    assert 'key == "GXPowerMode"' in main and 'setenv("GX_POWER_MODE"' in main
    cmake = (ROOT / 'Core/Libraries/Source/d3d8gles/CMakeLists.txt').read_text()
    assert 'src/gles_android_perf.cpp' in cmake
    limiter = (ROOT / 'Core/GameEngine/Source/Common/FrameRateLimit.cpp').read_text()
    observer = limiter.index('s_workObserver(workNs')
    assert observer < limiter.index('nanosleep(&sleepTime'), 'work must be reported before the limiter sleeps'
    thread = (SRC / 'gles_thread.cpp').read_text()
    assert 's_renderTid.store((int)gettid()' in thread and 's_renderTid.store(0' in thread
    print('PASS: engine start, limiter observer, pipeline ceiling, GXPowerMode, build list, render tid')


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    wiring()
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        (t / 'policy.cpp').write_text(POLICY_TEST)
        run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-I', str(SRC), str(t / 'policy.cpp'),
             '-include', 'string', '-o', str(t / 'policy')])
        run([str(t / 'policy')])

        fake = t / 'fake'
        fake.mkdir()
        (t / 'fake.cpp').write_text(FAKE_LIBANDROID)
        run(['c++', '-std=c++20', '-shared', '-fPIC', '-Wall', '-Werror', str(t / 'fake.cpp'), '-o', str(fake / 'libandroid.so')])
        module = ['-D__ANDROID__=1', '-D_GNU_SOURCE', '-I', str(SRC), str(SRC / 'gles_android_perf.cpp')]
        (t / 'driver.cpp').write_text(DRIVER)
        run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', *module, str(t / 'driver.cpp'),
             '-ldl', '-pthread', '-o', str(t / 'driver')])
        run([str(t / 'driver')], env=dict(os.environ, LD_LIBRARY_PATH=str(fake)))

        bare = t / 'bare'
        bare.mkdir()
        (t / 'bare.cpp').write_text(NO_SERVICES)
        run(['c++', '-shared', '-fPIC', str(t / 'bare.cpp'), '-o', str(bare / 'libandroid.so')])
        (t / 'bare_driver.cpp').write_text(NO_SERVICES_DRIVER)
        run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', *module, str(t / 'bare_driver.cpp'),
             '-ldl', '-pthread', '-o', str(t / 'bare_driver')])
        run([str(t / 'bare_driver')], env=dict(os.environ, LD_LIBRARY_PATH=str(bare)))
    print('ALL PASS: test-gles-perf-policy')


if __name__ == '__main__':
    main()
