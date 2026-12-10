# Sanitizer runtime options for the asan-* presets. Source this before running the
# instrumented app by hand:
#   source scripts/sanitize/env.sh
#   build/arm64-asan/src/BambuStudio.app/Contents/MacOS/BambuStudio
#
# abort_on_error / halt_on_error: stop at the first report, so nothing scrolls past unseen.
# handle_abort: print a stack for abort(), which is how a failed standard-library check ends.
# detect_leaks: LeakSanitizer is not supported on Apple platforms, so it is on for Linux only.

if [[ "$(uname)" == Darwin ]]; then
    _detect_leaks=0
else
    _detect_leaks=1
fi

export ASAN_OPTIONS="abort_on_error=1:halt_on_error=1:handle_abort=1:detect_leaks=${_detect_leaks}:check_initialization_order=1:detect_stack_use_after_return=1"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1"

unset _detect_leaks
