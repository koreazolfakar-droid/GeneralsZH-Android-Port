// GeneralsX @performance Claude 12/12/2026 Android thermal guard and ADPF performance hints.
//
// Two system services that let the engine cooperate with Android's power management instead of
// fighting it:
//
//  * Thermal (AThermal, API 30/31). A monitor thread reads the thermal status and the 10-second
//    headroom forecast every two seconds and turns them, through gxperf::ThermalGovernor
//    (gles_perf_policy.h), into a ceiling for the dynamic resolution. The GPU sheds load before the
//    kernel sheds clocks. The read is a binder call, so it never runs on the engine's or the
//    render thread (a periodic read on the engine's thread was once a fixed-period hitch, see
//    LESSON-gles-upscaler-and-frame-pacing.md).
//
//  * Performance hints (APerformanceHint / ADPF, API 33). The engine thread and the render thread
//    form one hint session whose target is the frame limiter's period; every frame the engine
//    reports how long its work actually took (FrameRateLimit's work observer). The CPU governor
//    then raises clocks just enough for frames to make their deadline and lowers them when they
//    have room -- instead of ramping on raw utilization, which on big.LITTLE phones means either
//    late frames after a spike or the big cores held high for nothing. In battery mode the session
//    is also asked to prefer efficiency (API 35).
//
// Every entry point resolves its functions from libandroid.so at runtime: the engine is built for
// API 28 and must keep loading on devices that have neither service. Nothing here touches the
// simulation.

#include "gles_perf_policy.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#if defined(__ANDROID__)
#include <dlfcn.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace gxrt {
int renderThreadTid();
}

namespace {

std::atomic<int> s_sceneCeiling{100};
std::atomic<int> s_powerMode{(int)gxperf::PowerMode::Balanced};
std::atomic<bool> s_started{false};

#if defined(__ANDROID__)

struct AThermalManager;
struct APerformanceHintManager;
struct APerformanceHintSession;

typedef AThermalManager *(*PFN_AThermal_acquireManager)();
typedef int (*PFN_AThermal_getCurrentThermalStatus)(AThermalManager *);
typedef float (*PFN_AThermal_getThermalHeadroom)(AThermalManager *, int);

typedef APerformanceHintManager *(*PFN_APerformanceHint_getManager)();
typedef APerformanceHintSession *(*PFN_APerformanceHint_createSession)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
typedef int (*PFN_APerformanceHint_updateTargetWorkDuration)(APerformanceHintSession *, int64_t);
typedef int (*PFN_APerformanceHint_reportActualWorkDuration)(APerformanceHintSession *, int64_t);
typedef void (*PFN_APerformanceHint_closeSession)(APerformanceHintSession *);
typedef int (*PFN_APerformanceHint_setPreferPowerEfficiency)(APerformanceHintSession *, bool);

void *libandroid()
{
	static void *handle = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
	return handle;
}

template <typename T>
T resolve(const char *name)
{
	void *lib = libandroid();
	return lib != nullptr ? reinterpret_cast<T>(dlsym(lib, name)) : nullptr;
}

// ---------------------------------------------------------------- thermal monitor

std::mutex s_monitorMutex;
std::condition_variable s_monitorCv;
bool s_monitorStop = false;
std::thread s_monitor;

void monitorMain()
{
	// Below normal: two binder reads every two seconds must never compete with the frame.
	setpriority(PRIO_PROCESS, (id_t)gettid(), 10);

	const auto acquire = resolve<PFN_AThermal_acquireManager>("AThermal_acquireManager");
	const auto getStatus = resolve<PFN_AThermal_getCurrentThermalStatus>("AThermal_getCurrentThermalStatus");
	const auto getHeadroom = resolve<PFN_AThermal_getThermalHeadroom>("AThermal_getThermalHeadroom");
	AThermalManager *manager = acquire != nullptr ? acquire() : nullptr;
	if (manager == nullptr || getStatus == nullptr) {
		fprintf(stderr, "[gx-perf] thermal: unavailable on this Android version; guard off\n");
		return;
	}
	fprintf(stderr, "[gx-perf] thermal: monitoring (headroom forecast %s)\n",
		getHeadroom != nullptr ? "on" : "unavailable, status only");

	gxperf::ThermalGovernor governor((gxperf::PowerMode)s_powerMode.load());
	s_sceneCeiling.store(governor.ceiling());
	const auto start = std::chrono::steady_clock::now();
	std::unique_lock<std::mutex> lock(s_monitorMutex);
	while (!s_monitorStop) {
		lock.unlock();
		const int status = getStatus(manager);
		// At most once a second, or the service answers NaN; every two seconds here.
		const float headroom = getHeadroom != nullptr ? getHeadroom(manager, 10) : NAN;
		const double nowMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		if (governor.update(nowMs, status, headroom)) {
			s_sceneCeiling.store(governor.ceiling());
			fprintf(stderr, "[gx-perf] thermal: status %d, headroom %.2f -> scene ceiling %d%% (%s)\n",
				status, (double)headroom, governor.ceiling(), gxperf::powerModeName(governor.mode()));
		}
		lock.lock();
		s_monitorCv.wait_for(lock, std::chrono::seconds(2), [] { return s_monitorStop; });
	}
}

// ---------------------------------------------------------------- performance hint session
// Engine thread only.

struct HintSession
{
	bool resolved = false;
	bool unavailable = false;
	PFN_APerformanceHint_getManager getManager = nullptr;
	PFN_APerformanceHint_createSession create = nullptr;
	PFN_APerformanceHint_updateTargetWorkDuration updateTarget = nullptr;
	PFN_APerformanceHint_reportActualWorkDuration report = nullptr;
	PFN_APerformanceHint_closeSession close = nullptr;
	PFN_APerformanceHint_setPreferPowerEfficiency preferEfficiency = nullptr;
	APerformanceHintSession *session = nullptr;
	int engineTid = 0;
	int renderTid = 0;
	int64_t targetNs = 0;
	int failures = 0;
};
HintSession s_hint;

bool resolveHints()
{
	if (s_hint.resolved)
		return !s_hint.unavailable;
	s_hint.resolved = true;
	s_hint.getManager = resolve<PFN_APerformanceHint_getManager>("APerformanceHint_getManager");
	s_hint.create = resolve<PFN_APerformanceHint_createSession>("APerformanceHint_createSession");
	s_hint.updateTarget = resolve<PFN_APerformanceHint_updateTargetWorkDuration>("APerformanceHint_updateTargetWorkDuration");
	s_hint.report = resolve<PFN_APerformanceHint_reportActualWorkDuration>("APerformanceHint_reportActualWorkDuration");
	s_hint.close = resolve<PFN_APerformanceHint_closeSession>("APerformanceHint_closeSession");
	s_hint.preferEfficiency = resolve<PFN_APerformanceHint_setPreferPowerEfficiency>("APerformanceHint_setPreferPowerEfficiency");
	s_hint.unavailable = s_hint.getManager == nullptr || s_hint.create == nullptr || s_hint.updateTarget == nullptr
		|| s_hint.report == nullptr || s_hint.close == nullptr;
	if (s_hint.unavailable)
		fprintf(stderr, "[gx-perf] performance hints: unavailable on this Android version (needs 13)\n");
	return !s_hint.unavailable;
}

void closeSession()
{
	if (s_hint.session != nullptr)
		s_hint.close(s_hint.session);
	s_hint.session = nullptr;
}

bool openSession(int64_t targetNs)
{
	APerformanceHintManager *manager = s_hint.getManager();
	if (manager == nullptr) {
		s_hint.unavailable = true;
		fprintf(stderr, "[gx-perf] performance hints: not supported by this device\n");
		return false;
	}
	int32_t tids[2];
	size_t count = 0;
	s_hint.engineTid = (int)gettid();
	s_hint.renderTid = gxrt::renderThreadTid();
	tids[count++] = s_hint.engineTid;
	if (s_hint.renderTid > 0 && s_hint.renderTid != s_hint.engineTid)
		tids[count++] = s_hint.renderTid;
	s_hint.session = s_hint.create(manager, tids, count, targetNs);
	if (s_hint.session == nullptr) {
		// A device can refuse (no hint support in its power HAL). Retry a few times in case it
		// was transient, then stop asking.
		if (++s_hint.failures >= 3) {
			s_hint.unavailable = true;
			fprintf(stderr, "[gx-perf] performance hints: session refused by the device; off\n");
		}
		return false;
	}
	s_hint.targetNs = targetNs;
	const bool battery = s_powerMode.load() == (int)gxperf::PowerMode::Battery;
	if (battery && s_hint.preferEfficiency != nullptr)
		s_hint.preferEfficiency(s_hint.session, true);
	fprintf(stderr, "[gx-perf] performance hints: session for %zu thread(s), target %.1f ms%s\n",
		count, targetNs / 1.0e6, battery ? (s_hint.preferEfficiency != nullptr ? ", efficiency preferred" : "") : "");
	return true;
}

#endif // __ANDROID__

} // namespace

extern "C" void d3d8gles_perf_start(const char *powerMode)
{
	bool expected = false;
	if (!s_started.compare_exchange_strong(expected, true))
		return;
	const gxperf::PowerMode mode = gxperf::parsePowerMode(powerMode);
	s_powerMode.store((int)mode);
	s_sceneCeiling.store(gxperf::sceneCeilingPercent(mode, 0));
	fprintf(stderr, "[gx-perf] power mode: %s\n", gxperf::powerModeName(mode));
#if defined(__ANDROID__)
	s_monitor = std::thread(monitorMain);
#endif
}

extern "C" void d3d8gles_perf_stop()
{
#if defined(__ANDROID__)
	{
		std::lock_guard<std::mutex> lock(s_monitorMutex);
		s_monitorStop = true;
	}
	s_monitorCv.notify_all();
	if (s_monitor.joinable())
		s_monitor.join();
	if (s_hint.session != nullptr)
		closeSession();
#endif
}

extern "C" int d3d8gles_perf_scene_ceiling()
{
	return s_sceneCeiling.load(std::memory_order_relaxed);
}

extern "C" void d3d8gles_perf_frame_work(long long workNs, long long limiterPeriodNs)
{
#if defined(__ANDROID__)
	if (!s_started.load(std::memory_order_relaxed) || !resolveHints())
		return;
	const int64_t targetNs = gxperf::HintFrame::targetNs(limiterPeriodNs);
	// The render thread starts after the first frames and restarts after a surface loss: the
	// session must cover the thread that is actually rendering.
	const int renderTid = gxrt::renderThreadTid();
	if (s_hint.session != nullptr && renderTid != s_hint.renderTid)
		closeSession();
	if (s_hint.session == nullptr && !openSession(targetNs))
		return;
	if (targetNs != s_hint.targetNs) {
		s_hint.updateTarget(s_hint.session, targetNs);
		s_hint.targetNs = targetNs;
	}
	if (gxperf::HintFrame::reportable(workNs))
		s_hint.report(s_hint.session, workNs);
#else
	(void)workNs;
	(void)limiterPeriodNs;
#endif
}
