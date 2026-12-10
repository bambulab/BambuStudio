#!/usr/bin/env bash
# Run the test suites and a set of real CLI slices under ASan + UBSan.
#
# Build first with the sanitizer preset:
#   cmake --preset asan-macos   (or asan-linux)
#   cmake --build build/arm64-asan
#
# Usage: scripts/sanitize/run.sh [build-dir]
# Any sanitizer report aborts the process, so a non-zero exit means a finding (or a test failure).
# Every step runs even after one fails, so a single run shows every finding.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
HERE="$ROOT/scripts/sanitize"

if [[ $# -ge 1 ]]; then
    BUILD="$(cd "$1" && pwd)"
elif [[ "$(uname)" == Darwin ]]; then
    BUILD="$ROOT/build/arm64-asan"
else
    BUILD="$ROOT/build/linux-asan"
fi

# shellcheck source=env.sh
source "$HERE/env.sh"

failures=()

# These suites are EXCLUDE_FROM_ALL because they no longer compile (see their CMakeLists.txt).
NOT_BUILT='^(fff_print_tests|libnest2d_tests|libslic3r_tests|libslic3r_cut_mesh_tests|libslic3r_meshboolean_tests|sla_print_tests)$'

echo "== ctest ($BUILD)"
ctest --test-dir "$BUILD" --output-on-failure -E "$NOT_BUILT" || failures+=("ctest")

if [[ -x "$BUILD/src/BambuStudio.app/Contents/MacOS/BambuStudio" ]]; then
    APP="$BUILD/src/BambuStudio.app/Contents/MacOS/BambuStudio"
else
    APP="$BUILD/src/bambu-studio"
fi
[[ -x "$APP" ]] || { echo "BambuStudio binary not found under $BUILD/src" >&2; exit 1; }

PROFILES="$ROOT/resources/profiles/BBL"
MACHINE="$PROFILES/machine/Bambu Lab X1 Carbon 0.4 nozzle.json"
PROCESS="$PROFILES/process/0.20mm Standard @BBL X1C.json"
FILAMENT="$PROFILES/filament/Bambu PLA Basic @BBL X1C.json"

OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

# Real models from tests/data that cover holes, overhangs, bridges and thin features.
MODELS=(20mm_cube.obj bridge.obj overhang.obj cube_with_hole.obj sloping_hole.obj frog_legs.obj ipadstand.obj)

for model in "${MODELS[@]}"; do
    echo "== CLI slice $model"
    "$APP" \
        --load-settings "$MACHINE;$PROCESS" \
        --load-filaments "$FILAMENT" \
        --arrange 1 --orient 1 \
        --slice 0 \
        --outputdir "$OUT/${model%.*}" \
        "$ROOT/tests/data/$model" \
        || failures+=("slice $model")
done

if (( ${#failures[@]} )); then
    printf '== FAILED: %s\n' "${failures[@]}"
    exit 1
fi
echo "== all sanitizer runs passed"
