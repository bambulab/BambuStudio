#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace Slic3r::GUI {

// Each set of tray IDs represents one auto refill group or a standalone spool.
struct FilamentDemand
{
    double        grams = 0;
    std::set<int> filament_ids;

    void add(int id, double volume_mm3, double density)
    {
        if (filament_ids.insert(id).second)
            grams += volume_mm3 / 1000.0 * density;
    }

    std::optional<int> shortage_remaining(const std::set<int>& trays, const std::map<int, int>& remaining, double tolerance) const
    {
        if (trays.empty() || !std::isfinite(grams) || grams > std::numeric_limits<int>::max())
            return std::nullopt;

        int total = 0;
        for (int tray : trays) {
            auto it = remaining.find(tray);
            if (it == remaining.end() || it->second < 0)
                return std::nullopt; // An unmeasured backup could cover the shortage.
            if (it->second > std::numeric_limits<int>::max() - total)
                return std::nullopt;
            total += it->second;
        }
        if (total < grams * (1 - tolerance))
            return total;
        return std::nullopt;
    }
};

using FilamentDemands = std::map<std::set<int>, FilamentDemand>;

// Refill relations from different extruders can share a spool. Keep the sets
// disjoint so that the same backup is never budgeted twice.
inline void add_filament_demand(FilamentDemands& demands, std::set<int> trays, int id, double volume_mm3, double density)
{
    if (!(volume_mm3 > 0 && density > 0) || !std::isfinite(volume_mm3) || !std::isfinite(density))
        return;

    FilamentDemand combined;
    for (auto it = demands.begin(); it != demands.end();) {
        const auto& group = it->first;
        if (std::none_of(group.begin(), group.end(), [&](int tray) { return trays.count(tray); })) {
            ++it;
            continue;
        }
        trays.insert(group.begin(), group.end());
        combined.grams += it->second.grams;
        combined.filament_ids.merge(it->second.filament_ids);
        it = demands.erase(it);
    }
    combined.add(id, volume_mm3, density);
    demands.emplace(std::move(trays), std::move(combined));
}

} // namespace Slic3r::GUI
