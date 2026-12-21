#ifndef slic3r_GUI_StudioClipboardFilaments_hpp_
#define slic3r_GUI_StudioClipboardFilaments_hpp_

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r {
class Model;
class PresetBundle;

namespace GUI::StudioObjectClipboard {

struct FilamentColorDetails
{
    bool                     is_gradient = false;
    std::vector<std::string> colors;
};

struct MixedFilament
{
    std::vector<int> components;
    std::string ratios;
    bool gradient = false;
    std::string gradient_range;
    std::string gradient_curve;
    bool per_part_gradient = false;
};

struct Filament
{
    int         id;
    std::string material;
    std::string color;
    bool        is_mixed = false;
    // An empty color list denotes solid filament. Older payloads lack color details.
    std::optional<FilamentColorDetails> color_details = std::nullopt;
    std::string preset_name;
    std::map<std::string, double> preset_parameters;
    std::optional<MixedFilament> mixed;
    // Keys are preset extruder/flow variant names, independent of the source row order.
    std::map<std::string, std::map<std::string, double>> variant_parameters;
};

bool is_portable_filament_parameter(std::string_view key);
bool is_portable_filament_variant_parameter(const std::string& key);
bool is_portable_filament_variant(std::string_view name);
std::vector<Filament> describe_used_filaments(const Model& model, const PresetBundle& bundle);
// May mutate the staged bundle on failure. The model is remapped only after every assignment resolves.
void remap_filaments(Model& model, const std::vector<Filament>& source, PresetBundle& staged_bundle);
void remap_snapshot_filaments(Model& model, const std::vector<int>& slots, const std::vector<int>& assignments, size_t new_count);
void shift_existing_mixed_filament_ids(Model& model, size_t first_mixed, size_t previous_count, int delta);

} // namespace GUI::StudioObjectClipboard
} // namespace Slic3r

#endif
