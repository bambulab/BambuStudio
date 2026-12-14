#!/bin/bash
# Run one libFuzzer harness from tests/fuzz.
#   scripts/sanitize/fuzz.sh <stl|obj|3mf|svg> [seconds] [build dir]
# The corpus it grows is kept in build/<dir>/fuzz-corpus/<format>; it starts from the matching
# files in tests/data and resources. A crash is written to build/<dir>/fuzz-crashes/<format>
# with the sanitizer report on stderr; replay it with: build/<dir>/tests/fuzz/fuzz_<format> <file>
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FORMAT="${1:?usage: fuzz.sh <stl|obj|3mf|svg> [seconds] [build dir]}"
SECONDS_TO_RUN="${2:-600}"
BUILD="${3:-$ROOT/build/arm64-fuzz}"
HARNESS="$BUILD/tests/fuzz/fuzz_$FORMAT"
[[ -x "$HARNESS" ]] || { echo "no $HARNESS: configure with SLIC3R_FUZZ=ON and build fuzz_$FORMAT" >&2; exit 2; }

# shellcheck source=env.sh
source "$ROOT/scripts/sanitize/env.sh"

CORPUS="$BUILD/fuzz-corpus/$FORMAT"
CRASHES="$BUILD/fuzz-crashes/$FORMAT"
SEEDS="$BUILD/fuzz-seeds/$FORMAT"
mkdir -p "$CORPUS" "$CRASHES" "$SEEDS"
# Seeds are copied so libFuzzer never writes into the source tree.
case "$FORMAT" in
    stl) find "$ROOT/tests/data" -iname '*.stl' -size -2M -exec cp {} "$SEEDS/" \; ;;
    obj) find "$ROOT/tests/data" -iname '*.obj' -size -2M -exec cp {} "$SEEDS/" \; ;;
    3mf) find "$ROOT/tests/data" -iname '*.3mf' -size -4M -exec cp {} "$SEEDS/" \; ;;
    svg) find "$ROOT/resources/images" -iname '*.svg' -size -64k | head -200 | xargs -I{} cp {} "$SEEDS/" ;;
    *)   echo "unknown format $FORMAT" >&2; exit 2 ;;
esac

# -rss_limit_mb: the loaders legitimately allocate a lot for big meshes; ASan adds more.
# -timeout: one input taking longer than this is reported as a hang.
exec "$HARNESS" "$CORPUS" "$SEEDS" \
    -max_total_time="$SECONDS_TO_RUN" -timeout=30 -rss_limit_mb=4096 \
    -artifact_prefix="$CRASHES/" -print_final_stats=1
