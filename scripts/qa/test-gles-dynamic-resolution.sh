#!/usr/bin/env bash
# GeneralsX @performance Claude 11/12/2026 Build and run the GLES dynamic resolution controller
# regression with sanitizers. Host only: no Android toolchain, assets or device needed.
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="$(mktemp -d)"
trap 'rm -rf "${OUT}"' EXIT
"${CXX:-g++}" -std=c++17 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I "${REPO}/Core/Libraries/Source/d3d8gles/src" \
    "${REPO}/scripts/qa/test-gles-dynamic-resolution.cpp" -o "${OUT}/test-dynres"
"${OUT}/test-dynres"
