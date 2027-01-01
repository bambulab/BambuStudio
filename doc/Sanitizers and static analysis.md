# Sanitizers and static analysis

Three tools catch memory, lifetime and threading bugs before users hit them:

- **ASan + UBSan** (runtime). They catch use-after-free, double free, buffer overflows, use of a
  stack object after it goes out of scope, and undefined behavior such as signed overflow, bad
  casts and misaligned access. They only see code that runs, so run the app and the CLI, not
  just the tests.
- **TSan** (runtime). It catches data races between threads, which in the slicer usually means
  between TBB tasks.
- **clang-tidy** (static). It runs the clang static analyzer, a few `bugprone` checks
  (use-after-move, dangling handles and similar) and the compiler's warnings for uninitialized
  variables and dangling pointers on the lines a branch changes. It analyzes one
  file at a time, so it misses a null pointer that comes from another file.

Valgrind does not run on Apple Silicon. ASan replaces it, and it is much faster.

## Build the instrumented app and tests

The `asan-macos` and `asan-linux` presets turn on `SLIC3R_ASAN`, `SLIC3R_UBSAN`,
`SLIC3R_HARDENED_STDLIB` and `SLIC3R_BUILD_TESTS`. They build `RelWithDebInfo` at `-O1`, so stack
traces stay readable, with `-g1`: line tables keep the function names and line numbers that
sanitizer reports and debugger stacks need. Full `-g` compiled about 25% slower, and twice the CI
runner was lost partway through `libslic3r_gui`. The presets also turn off
`SLIC3R_BUILD_DEVICE_PAGE`, which skips the device page's web bundle. That build downloads Node and
runs `pnpm install`, which can wait forever on a prompt or the network; neither the tests nor the
CLI need it. In an app built this way the device page has no bundled front-end.

`SLIC3R_HARDENED_STDLIB` turns on the standard library's own checks: libc++'s debug hardening mode,
or `_GLIBCXX_ASSERTIONS` with libstdc++. These catch out-of-bounds `operator[]`, `front()` on an
empty container, and `std::sort` comparators that are not strict weak orderings, all of which are
undefined behavior that ASan can miss. `asan-macos` targets macOS 14, because libc++ only prints
which check failed when the deployment target is 13.3 or later.

```shell
cmake --preset asan-macos      # writes build/arm64-asan
cmake --build build/arm64-asan
```

The preset expects deps in `deps/build/arm64/BambuStudio_deps/usr/local`
(`deps/build/destdir/usr/local` on Linux). If yours are elsewhere, override the path:

```shell
cmake --preset asan-macos -DCMAKE_PREFIX_PATH=/path/to/deps/usr/local -DCMAKE_INSTALL_RPATH=/path/to/deps/usr/local
```

The deps are not instrumented, so bugs inside them go unreported. Bugs in BambuStudio's own
code that corrupt memory the deps own are still reported.

## Run the checks

```shell
scripts/sanitize/run.sh
```

The script runs the test suites with ctest, then slices a set of models from `tests/data`
with the CLI: once with the default X1C process, once per feature profile in
`scripts/sanitize/profiles/` (tree and normal supports, spiral vase, Arachne walls with fuzzy
skin, ironing), and a 3MF project from `tests/data/test_3mf`. To cover another feature, add a
profile that inherits the X1C process and sets it, and a line to `VARIANTS` in the script.
Any sanitizer report aborts the process, so a non-zero exit means a finding or a
failing test.

To check GUI changes, run the instrumented app yourself. Load a model, slice it, open and
close the gizmos your change touches, and quit. Teardown bugs only show up when you quit or
switch the language.

```shell
source scripts/sanitize/env.sh
build/arm64-asan/src/BambuStudio.app/Contents/MacOS/BambuStudio
```

On macOS, Xcode's Main Thread Checker also reports UI calls made off the main thread. Load it
into the same run:

```shell
DYLD_INSERT_LIBRARIES=/Applications/Xcode.app/Contents/Developer/usr/lib/libMainThreadChecker.dylib \
    MTC_CRASH_ON_REPORT=0 build/arm64-asan/src/BambuStudio.app/Contents/MacOS/BambuStudio
```

The mesh Boolean gizmo reports a `container-overflow` inside OpenMeshCraft that is a false
positive: OpenMeshCraft is a dep built without ASan, so its `std::vector` growth skips the
annotations that the instrumented code expects. Add `detect_container_overflow=0` to
`ASAN_OPTIONS` when you test that gizmo.

On Linux, LeakSanitizer is on as well, so memory still allocated at exit fails the run.
ASan's stack-use-after-return check is off on Linux: oneTBB is compiled with ASan at the app's
link there, and the check breaks its work-stealing, so slicing hangs (see `env.sh`).
With GCC, UBSan's `vptr` check (downcast to the wrong dynamic type) is off; see the comment in
`CMakeLists.txt`. When the CLI hits a UBSan report in a GCC build, ASan can crash while handling
the abort ("nested bug in the same thread"), but UBSan's own stack trace prints first.
On aarch64 Linux the instrumented app is larger than GNU ld's branch range and fails to link with
`relocation truncated to fit: R_AARCH64_CALL26`. Link with lld instead
(`-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld`). oneTBB builds with GCC's `-flto`, which lld cannot
read, so first rebuild the TBB dep with `-DTBB_STRICT=OFF -DCMAKE_CXX_FLAGS=-ffat-lto-objects
-DCMAKE_C_FLAGS=-ffat-lto-objects`. x86_64 does not need either.

## ThreadSanitizer

Slicing runs almost entirely on TBB, so data races there change output from run to run or crash
rarely. TSan finds them, but it cannot be combined with ASan, so it has its own preset and build
directory. It also needs TBB's own synchronization instrumented, or it reports every hand-off
between tasks as a race. Build a TSan copy of the oneTBB dep first, from the source the deps
build downloaded:

```shell
cmake -S deps/build/arm64/dep_TBB-prefix/src/dep_TBB -B build/tsan-tbb/build -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DTBB_TEST=OFF \
    -DTBB_BUILD_SHARED=OFF -DBUILD_SHARED_LIBS=OFF -DTBB_SANITIZE=thread \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DCMAKE_INSTALL_PREFIX=$PWD/build/tsan-tbb/usr/local
cmake --build build/tsan-tbb/build --target install
cmake --preset tsan-macos      # finds TBB in build/tsan-tbb first
cmake --build build/arm64-tsan --target BambuStudio
```

Then slice with the CLI as `run.sh` does, after `source scripts/sanitize/env.sh`. TSan prints
each race and keeps going; a run with any report ends with an error. `scripts/sanitize/tsan.supp`
hides one family of false reports from oneTBB's Mach semaphores on macOS; its comment explains
them. A report whose two stacks are both in our code is worth reading even when the output
looks right: the result of a race depends on timing.

## clang-tidy on your change

```shell
brew install llvm              # macOS; on Linux: apt install clang-tidy
scripts/sanitize/tidy-diff.sh  # compares against master; pass another base ref as $1
```

The checks are listed in `.clang-tidy`. Only lines your branch changes are reported, so the
existing backlog does not block a change. Every finding is an error.
