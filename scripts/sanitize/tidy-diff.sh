#!/usr/bin/env bash
# Run clang-tidy (checks in .clang-tidy) on the lines this branch changes.
#
# Needs compile_commands.json, which the asan-* presets write.
# clang-tidy comes from Homebrew's llvm on macOS (brew install llvm) and from the
# clang-tidy package on Linux.
#
# Usage: scripts/sanitize/tidy-diff.sh [base-ref] [build-dir]
#   base-ref   defaults to master
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BASE="${1:-master}"
if [[ $# -ge 2 ]]; then
    BUILD="$(cd "$2" && pwd)"
elif [[ "$(uname)" == Darwin ]]; then
    BUILD="$ROOT/build/arm64-asan"
else
    BUILD="$ROOT/build/linux-asan"
fi

[[ -f "$BUILD/compile_commands.json" ]] || {
    echo "no compile_commands.json in $BUILD; configure with cmake --preset asan-macos (or asan-linux)" >&2
    exit 1
}

for llvm in /opt/homebrew/opt/llvm /usr/local/opt/llvm; do
    [[ -x "$llvm/bin/clang-tidy" ]] && PATH="$llvm/bin:$PATH"
done
TIDY="$(command -v clang-tidy)" || { echo "clang-tidy not found (brew install llvm, or apt install clang-tidy)" >&2; exit 1; }
TIDY_DIFF="$(command -v clang-tidy-diff.py || command -v clang-tidy-diff || true)"
if [[ -z "$TIDY_DIFF" ]]; then
    TIDY_DIFF="$(dirname "$(dirname "$(readlink -f "$TIDY")")")/share/clang/clang-tidy-diff.py"
fi
[[ -f "$TIDY_DIFF" ]] || { echo "clang-tidy-diff.py not found next to $TIDY" >&2; exit 1; }

EXTRA=()
if [[ "$(uname)" == Darwin ]]; then
    # Homebrew's clang-tidy does not know where Xcode's SDK is.
    EXTRA=(-extra-arg="-isysroot$(xcrun --show-sdk-path)")
fi

# The build's precompiled headers come from Apple clang, which Homebrew's clang-tidy cannot read.
# Analyze against a copy of the compile database without them; the PCH's source header is
# still force-included, so the code sees the same declarations. GCC-only flags that clang
# rejects as unknown arguments (which skips the whole file) are dropped too.
DB="$(mktemp -d)"
trap 'rm -rf "$DB"' EXIT
python3 - "$BUILD/compile_commands.json" "$DB/compile_commands.json" <<'PY'
import json, shlex, sys
GCC_ONLY = {"-fext-numeric-literals"}
entries = json.load(open(sys.argv[1]))
for e in entries:
    args = e.pop("arguments", None) or shlex.split(e.pop("command"))
    out, i = [], 0
    while i < len(args):
        if args[i] == "-Xclang" and i + 3 < len(args) and args[i + 1] == "-include-pch":
            i += 4
            continue
        if args[i] not in GCC_ONLY:
            out.append(args[i])
        i += 1
    e["arguments"] = out
json.dump(entries, open(sys.argv[2], "w"))
PY

cd "$ROOT"
git diff -U0 --no-color "$(git merge-base "$BASE" HEAD)" -- 'src/libslic3r/*' 'src/slic3r/*' 'src/*.cpp' \
    | python3 "$TIDY_DIFF" -p1 -path "$DB" -clang-tidy-binary "$TIDY" -quiet -j 0 "${EXTRA[@]}"
