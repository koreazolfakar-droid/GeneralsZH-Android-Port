#!/usr/bin/env bash
# Compile the production Android wait path on the host with a deterministic clock.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/Common"
: > "$tmp/PreRTS.h"
cat > "$tmp/Common/GameCommon.h" <<'HEADER'
#pragma once
#include <cstdint>
using Int64 = std::int64_t;
using Real = float;
using Int = int;
using UnsignedInt = unsigned;
#define CPP_11(...) __VA_ARGS__
#define PROFILER_SECTION ((void)0)
#define LOGICFRAMES_PER_SECOND 30
#define GENERALS_ONLINE_HIGH_FPS_LIMIT 60
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(a[0]))
HEADER
cat > "$tmp/test.cpp" <<'CPP'
#include "Common/FrameRateLimit.h"
#include <cassert>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <vector>

constexpr Int64 second = 1000000000;
constexpr Int64 period = second / 60;
static Int64 now = 10 * second;
static Int64 oversleep = 0;
static bool interrupted = false;
static std::vector<Int64> waits;

extern "C" int __wrap_clock_gettime(clockid_t clock, timespec *value)
{
    assert(clock == CLOCK_MONOTONIC);
    value->tv_sec = now / second;
    value->tv_nsec = now % second;
    return 0;
}

extern "C" int __wrap_clock_nanosleep(clockid_t clock, int flags, const timespec *value, timespec *remain)
{
    assert(clock == CLOCK_MONOTONIC && flags == TIMER_ABSTIME && remain == nullptr);
    const Int64 target = value->tv_sec * second + value->tv_nsec;
    waits.push_back(target);
    if (interrupted)
    {
        interrupted = false;
        now += 1000;
        return EINTR;
    }
    assert(target >= now);
    now = target + oversleep;
    return 0;
}

int main()
{
    const Int64 start = now;
    FrameRateLimit limit;
    oversleep = 450000;
    interrupted = true;
    assert(std::abs(limit.wait(60) - double(period + oversleep) / second) < 1e-7);
    assert(waits.size() == 2 && waits[0] == start + period && waits[0] == waits[1]);
    oversleep = 0;
    for (int frame = 2; frame <= 120; ++frame)
    {
        limit.wait(60);
        assert(waits.back() == start + frame * period);
    }
    const auto beforeHitch = waits.size();
    now += 3 * period;
    const Int64 resumedAt = now;
    limit.wait(60);
    assert(waits.size() == beforeHitch);
    limit.wait(60);
    assert(waits.back() == resumedAt + period);
    auto beforeUncapped = waits.size();
    now += 500000;
    assert(std::abs(limit.wait(RenderFpsPreset::UncappedFpsValue) - 0.0005) < 1e-7);
    limit.wait(0);
    assert(waits.size() == beforeUncapped);
    const Int64 recappedAt = now;
    limit.wait(30);
    assert(waits.back() == recappedAt + second / 30);
    const Int64 changedAt = now;
    limit.wait(60);
    assert(waits.back() == changedAt + period);

    // A small missed deadline renders immediately, preserving the next deadline.
    const Int64 refresh = now;
    now += period + 2000000;
    const auto beforeMiss = waits.size();
    limit.wait(60);
    assert(waits.size() == beforeMiss);
    limit.wait(60);
    assert(waits.back() == refresh + 2 * period);
}
CPP
src="$root/Core/GameEngine/Source/Common/FrameRateLimit.cpp"
include="$root/Core/GameEngine/Include"
# Compile both paths; intercept the POSIX clock only in the Android harness.
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -I"$tmp" -I"$include" -fsyntax-only "$src"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -D__ANDROID__ -I"$tmp" -I"$include" \
    "$src" "$tmp/test.cpp" -Wl,--wrap=clock_gettime -Wl,--wrap=clock_nanosleep -o "$tmp/test"
"$tmp/test"
echo "Android frame pacing checks passed"
