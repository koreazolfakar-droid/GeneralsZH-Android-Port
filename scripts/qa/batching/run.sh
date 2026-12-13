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

DXVK="$ROOT/references/fbraz3-dxvk/include/native"
[ -f "$DXVK/directx/d3d8.h" ] || { echo "missing $DXVK/directx/d3d8.h: git submodule update --init --recursive references/fbraz3-dxvk"; exit 2; }

mkdir -p "$WORK/lib"
ln -sf "$(ls /usr/lib/*/libGLESv2.so.2 | head -1)" "$WORK/lib/libGLESv3.so"

build() { # <d3d8gles dir> <output>
	clang++ -std=c++20 -O1 -g -w -D__ANDROID__=1 -DANDROID -D_UNIX \
		-I"$HERE/include" -I"$SDL3_INCLUDE" \
		-I"$ROOT/Core/Libraries/Source/WWVegas/WWLib" -I"$ROOT/GeneralsMD/Code/CompatLib/Include" \
		-I"$1/include" -I"$1/src" \
		-I"$DXVK/windows" -I"$DXVK/directx" -I"$DXVK" -I"$ROOT/Dependencies/Utility" \
		"$1/src/d3d8gles.cpp" "$1/src/gles_dispatch.cpp" \
		"$HERE/host_stubs.cpp" "$HERE/batch_harness.cpp" \
		-o "$2" -lEGL -ldl -lpthread
}
build "$ROOT/Core/Libraries/Source/d3d8gles" "$WORK/batch_harness"
if [ -n "${BASELINE_REF:-}" ]; then
	rm -rf "$WORK/base" && mkdir -p "$WORK/base"
	git -C "$ROOT" archive "$BASELINE_REF" Core/Libraries/Source/d3d8gles | tar -x -C "$WORK/base"
	build "$WORK/base/Core/Libraries/Source/d3d8gles" "$WORK/batch_harness_base"
	mkdir -p "$WORK/outB/pref"
	( cd "$WORK/outB" && LD_LIBRARY_PATH="$WORK/lib" EGL_PLATFORM=surfaceless GX_ETC2=0 \
		"$WORK/batch_harness_base" "$WORK/outB" "$FRAMES" ) > "$WORK/logB.txt" 2>&1 || { tail -30 "$WORK/logB.txt"; exit 3; }
fi

for L in 0 1 2; do
	mkdir -p "$WORK/out$L/pref"
	( cd "$WORK/out$L" && LD_LIBRARY_PATH="$WORK/lib" EGL_PLATFORM=surfaceless GX_BATCHING=$L GX_ETC2=0 \
		"$WORK/batch_harness" "$WORK/out$L" "$FRAMES" ) > "$WORK/log$L.txt" 2>&1 || { tail -30 "$WORK/log$L.txt"; exit 3; }
	grep "perf-batch" "$WORK/log$L.txt" | tail -1 || true
done

python3 "$HERE/compare_frames.py" "$WORK" "$FRAMES"
echo "work dir: $WORK"
