#ifndef SLIC3R_FUZZ_COMMON_HPP
#define SLIC3R_FUZZ_COMMON_HPP

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include <unistd.h>

// The loaders take a path, so each input is written to one file per process and loaded from
// there. The extension picks the loader in Model::read_from_file.
inline const std::string &fuzz_input_path(const char *extension)
{
    static const std::string path = [extension] {
        const char *tmp = std::getenv("TMPDIR");
        return std::string(tmp ? tmp : "/tmp") + "/slic3r_fuzz_" + std::to_string(getpid()) + extension;
    }();
    return path;
}

inline const std::string &write_fuzz_input(const uint8_t *data, size_t size, const char *extension)
{
    const std::string &path = fuzz_input_path(extension);
    FILE *f = std::fopen(path.c_str(), "wb");
    if (f != nullptr) {
        std::fwrite(data, 1, size, f);
        std::fclose(f);
    }
    return path;
}

#endif // SLIC3R_FUZZ_COMMON_HPP
