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
OUT=""

# A test or slice that hangs would otherwise run until the CI job times out, with no clue where
# it stopped (on the CI runner, one ran for hours with no output). On Linux, a watchdog prints the
# thread stacks of any program from the build directory that has run for more than HANG_TIMEOUT
# seconds, then stops it and the whole run: a hang tends to repeat in every later slice.
HANG_TIMEOUT="${HANG_TIMEOUT:-5400}"
watchdog() {
    local build_real exe pid
    build_real="$(cd "$BUILD" && pwd -P)"
    while sleep 30; do
        for exe in /proc/[0-9]*/exe; do
            [[ "$(readlink "$exe" 2>/dev/null)" == "$build_real"/* ]] || continue
            pid="${exe#/proc/}"
            pid="${pid%/exe}"
            (( $(ps -o etimes= -p "$pid" 2>/dev/null || echo 0) > HANG_TIMEOUT )) || continue
            echo "== $(readlink "$exe") (pid $pid) still running after ${HANG_TIMEOUT}s; thread stacks:"
            gdb -p "$pid" -batch -ex "thread apply all bt" 2>&1 || true
            kill -9 "$pid"
            echo "== stopping the run after the hang"
            kill -TERM $$
            return
        done
    done
}
WATCHDOG=""
if [[ -d /proc ]] && command -v gdb >/dev/null; then
    watchdog &
    WATCHDOG=$!
fi
trap '[[ -n "$WATCHDOG" ]] && kill "$WATCHDOG"; [[ -n "$OUT" ]] && rm -rf "$OUT"' EXIT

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

# Feature variants: each profile in profiles/ inherits the process above and turns one feature on.
# --orient 0 keeps the model as drawn, so the overhangs that need support stay overhangs.
VARIANTS=(
    "tree_support overhang.obj"
    "tree_support A_upsidedown.obj"
    "normal_support bridge.obj"
    "normal_support A_upsidedown.obj"
    "spiral_vase 20mm_cube.obj"
    "arachne_fuzzy frog_legs.obj"
    "ironing ipadstand.obj"
)
for variant in "${VARIANTS[@]}"; do
    read -r profile model <<< "$variant"
    echo "== CLI slice $model with $profile"
    "$APP" \
        --load-settings "$MACHINE;$HERE/profiles/$profile.json" \
        --load-filaments "$FILAMENT" \
        --arrange 1 --orient 0 \
        --slice 0 \
        --outputdir "$OUT/$profile-${model%.*}" \
        "$ROOT/tests/data/$model" \
        || failures+=("slice $model with $profile")
done

# A project file from another slicer: its own settings, and the 3MF reader.
echo "== CLI slice test_3mf"
"$APP" --slice 0 --outputdir "$OUT/test_3mf" "$ROOT/tests/data/test_3mf/Geräte/Büchse.3mf" \
    || failures+=("slice test_3mf")

if (( ${#failures[@]} )); then
    printf '== FAILED: %s\n' "${failures[@]}"
    exit 1
fi
echo "== all sanitizer runs passed"
