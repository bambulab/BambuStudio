// STL import (admesh), ASCII and binary.
#include "fuzz_common.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/Format/STL.hpp>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string &path = write_fuzz_input(data, size, ".stl");
    // A loader that rejects bad input by throwing is working as intended; only sanitizer
    // reports and crashes are findings.
    try {
        Slic3r::Model model;
        Slic3r::load_stl(path.c_str(), &model);
    } catch (...) {}
    return 0;
}
