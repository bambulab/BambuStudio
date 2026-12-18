# libFuzzer harnesses for the file loaders. Built only with SLIC3R_FUZZ, which compiles every
# target with -fsanitize=fuzzer-no-link (Clang only) so libFuzzer sees coverage in libslic3r and
# the vendored parsers, not just in the harness. Run them with scripts/sanitize/fuzz.sh.

# The libFuzzer runtime. Upstream Clang ships it, so -fsanitize=fuzzer links it. Apple's Clang
# does not, so use the one from Homebrew's LLVM: it pairs with Apple Clang's coverage
# instrumentation, while Apple Clang keeps its own ASan runtime, which the rest of the build
# needs (Homebrew Clang's ASan runtime cannot link objects Apple Clang instrumented).
if (CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    file(GLOB _fuzzer_rt "/opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a"
                         "/usr/local/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a")
    list(SORT _fuzzer_rt ORDER DESCENDING)
    list(GET _fuzzer_rt 0 _fuzzer_rt_default)
    set(SLIC3R_FUZZ_ENGINE "${_fuzzer_rt_default}" CACHE STRING "libFuzzer runtime to link the harnesses with")
    if (NOT SLIC3R_FUZZ_ENGINE)
        message(FATAL_ERROR "SLIC3R_FUZZ with Apple Clang needs libFuzzer from Homebrew: brew install llvm, or set SLIC3R_FUZZ_ENGINE")
    endif ()
else ()
    set(SLIC3R_FUZZ_ENGINE "-fsanitize=fuzzer" CACHE STRING "libFuzzer runtime to link the harnesses with")
endif ()

foreach (_fuzz stl obj 3mf svg)
    add_executable(fuzz_${_fuzz} fuzz_${_fuzz}.cpp fuzz_common.hpp)
    # libslic3r ahead of test_common, as in the tests (see tests/CMakeLists.txt).
    target_link_libraries(fuzz_${_fuzz} PRIVATE libslic3r test_common ${SLIC3R_FUZZ_ENGINE})
    set_target_properties(fuzz_${_fuzz} PROPERTIES MACOSX_BUNDLE OFF FOLDER "tests/fuzz")
endforeach ()
