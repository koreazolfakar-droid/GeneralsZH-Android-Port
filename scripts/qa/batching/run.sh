#!/usr/bin/env bash
# Draw-batching regression test on a Linux host: builds the real d3d8gles backend against a
# headless Mesa EGL/GLES3 context, renders the batch_harness scene with GX_BATCHING=0, 1 and 2,
# and requires every frame to match the unbatched one pixel for pixel.
#
# Needs: clang++, libegl-dev libgles-dev libegl-mesa0 libgl1-mesa-dri (apt), git, python3,
# and the dxvk submodule (references/fbraz3-dxvk, with its include/native/directx submodule).
# SDL3 headers are fetched (headers only) unless SDL3_INCLUDE points at them.
# BASELINE_REF=<git ref> also builds d3d8gles as it was at that ref and requires the new code
# with batching off (level 0) to render exactly what it rendered.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
HERE="$ROOT/scripts/qa/batching"
WORK="${WORK:-$(mktemp -d)}"
FRAMES="${FRAMES:-6}"

if [ -z "${SDL3_INCLUDE:-}" ]; then
	if [ ! -d "$WORK/sdl/include" ]; then
		git clone -q --depth 1 --filter=blob:none --sparse https://github.com/libsdl-org/SDL.git "$WORK/sdl"
		git -C "$WORK/sdl" sparse-checkout set include
	fi
	SDL3_INCLUDE="$WORK/sdl/include"
fi

DXVK="${DXVK_NATIVE:-$ROOT/references/fbraz3-dxvk/include/native}"
[ -f "$DXVK/directx/d3d8.h" ] || { echo "missing $DXVK/directx/d3d8.h: git submodule update --init --recursive references/fbraz3-dxvk"; exit 2; }

mkdir -p "$WORK/lib"
ln -sf "$(ls /usr/lib/*/libGLESv2.so.2 | head -1)" "$WORK/lib/libGLESv3.so"

build() { # <d3d8gles dir> <output>
	clang++ -std=c++20 -O1 -g -w -D__ANDROID__=1 -DANDROID -D_UNIX \
		-I"$HERE/include" -I"$SDL3_INCLUDE" \
		-I"$ROOT/Core/Libraries/Source/WWVegas/WWLib" -I"$ROOT/GeneralsMD/Code/CompatLib/Include" \
		-I"$1/include" -I"$1/src" \
		-I"$DXVK/windows" -I"$DXVK/directx" -I"$DXVK" -I"$ROOT/Dependencies/Utility" \
		$(for f in d3d8gles gles_dispatch gles_thread gles_android_perf; do [ -f "$1/src/$f.cpp" ] && echo "$1/src/$f.cpp"; done) \
		"$HERE/host_stubs.cpp" "$HERE/batch_harness.cpp" \
		-o "$2" -lEGL -ldl -lpthread
}
build "$ROOT/Core/Libraries/Source/d3d8gles" "$WORK/batch_harness"
if [ -n "${BASELINE_REF:-}" ]; then
	rm -rf "$WORK/base" && mkdir -p "$WORK/base"
	git -C "$ROOT" archive "$BASELINE_REF" Core/Libraries/Source/d3d8gles | tar -x -C "$WORK/base"
	build "$WORK/base/Core/Libraries/Source/d3d8gles" "$WORK/batch_harness_base"
fi

# run <binary> <out dir> <batching level or "">: one render of the scene. MODE=nothread puts the
# backend's own switch file (gx_gles_noopt.txt: thread) in its working directory.
run() {
	mkdir -p "$2/pref"
	[ "$MODE" = nothread ] && echo thread > "$2/gx_gles_noopt.txt"
	( cd "$2" && env LD_LIBRARY_PATH="$WORK/lib" EGL_PLATFORM=surfaceless GX_ETC2=0 ${3:+GX_BATCHING=$3} \
		"$1" "$2" "$FRAMES" ) > "$2.log" 2>&1 || { tail -30 "$2.log"; exit 3; }
}

STATUS=0
for MODE in thread nothread; do
	echo "== render thread: $MODE"
	D="$WORK/$MODE"
	rm -rf "$D" && mkdir -p "$D"
	for L in 0 1 2; do
		run "$WORK/batch_harness" "$D/out$L" "$L"
		grep "perf-batch" "$D/out$L.log" | tail -1 || true
	done
	[ -n "${BASELINE_REF:-}" ] && run "$WORK/batch_harness_base" "$D/outB" ""
	python3 "$HERE/compare_frames.py" "$D" "$FRAMES" || STATUS=1
done
echo "work dir: $WORK"
exit $STATUS
