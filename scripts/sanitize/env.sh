# Sanitizer runtime options for the asan-* and tsan-* presets. Source this before running the
# instrumented app by hand:
#   source scripts/sanitize/env.sh
#   build/arm64-asan/src/BambuStudio.app/Contents/MacOS/BambuStudio
#
# abort_on_error / halt_on_error: stop at the first report, so nothing scrolls past unseen.
# handle_abort: print a stack for abort(), which is how a failed standard-library check ends.
# detect_leaks: LeakSanitizer is not supported on Apple platforms, so it is on for Linux only.
# detect_stack_use_after_return: on for macOS only. The Linux deps build oneTBB with GCC's -flto,
#   so its code is compiled again at the app's link, with ASan. This check moves instrumented
#   locals to a heap "fake stack", and oneTBB decides whether a thread may steal work by
#   comparing a local's address with its real stack (task_dispatcher::can_steal), so the TBB
#   workers stop taking work and slicing hangs.

if [[ "$(uname)" == Darwin ]]; then
    _detect_leaks=0
    _use_after_return=1
else
    _detect_leaks=1
    _use_after_return=0
fi

export ASAN_OPTIONS="abort_on_error=1:halt_on_error=1:handle_abort=1:detect_leaks=${_detect_leaks}:check_initialization_order=1:detect_stack_use_after_return=${_use_after_return}"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1"
# ThreadSanitizer: every report is printed and the run goes on, since one slice can race in
# several places; a run with any report still exits with an error. See tsan.supp for the
# suppressions.
export TSAN_OPTIONS="halt_on_error=0:second_deadlock_stack=1:suppressions=$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)/tsan.supp"

unset _detect_leaks _use_after_return
