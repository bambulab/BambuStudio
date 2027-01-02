#ifndef slic3r_FilamentUsageSlicer_h_
#define slic3r_FilamentUsageSlicer_h_

#include <atomic>
#include <string>

#include "FilamentUsageCache.h"

namespace Slic3r { namespace GUI {

struct SliceOutcome
{
    FileUsage   usage;
    std::string error; // empty on success
};

// Slices every plate of a project with a second Studio process in command line mode, using the
// printer and presets saved in the project. Blocks until done; the project file is only read.
SliceOutcome slice_for_usage(const std::string& studio_path, const std::string& project_path, const std::atomic<bool>& cancelled);

}} // namespace Slic3r::GUI

#endif // slic3r_FilamentUsageSlicer_h_
