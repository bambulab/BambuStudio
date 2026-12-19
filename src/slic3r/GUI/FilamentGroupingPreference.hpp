#pragma once

#include "libslic3r/PrintConfig.hpp"
#include <string>

namespace Slic3r::GUI {
inline FilamentMapMode default_filament_grouping(const std::string& preference, bool single_ext_multi_nozzle)
{
    if (preference == "convenience")
        return fmmAutoForMatch;
    if (preference == "saving")
        return fmmAutoForFlush;
    return single_ext_multi_nozzle ? fmmAutoForMatch : fmmAutoForFlush;
}
}
