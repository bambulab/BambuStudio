#ifndef slic3r_GUI_StudioClipboardFilaments_hpp_
#define slic3r_GUI_StudioClipboardFilaments_hpp_

#include <optional>
#include <string>
#include <vector>

class wxWindow;

namespace Slic3r {
class Model;
class PresetBundle;

namespace GUI::StudioObjectClipboard {

struct FilamentColorDetails
{
    bool                     is_gradient = false;
    std::vector<std::string> colors;
};

struct Filament
{
    int         id;
    std::string material;
    std::string color;
    bool        is_mixed = false;
    // An empty color list denotes solid filament. Older payloads lack color details.
    std::optional<FilamentColorDetails> color_details = std::nullopt;
};

std::vector<Filament> describe_used_filaments(const Model& model, const PresetBundle& bundle);
bool remap_filaments(Model& model, const std::vector<Filament>& source, const PresetBundle& bundle, wxWindow* parent);

} // namespace GUI::StudioObjectClipboard
} // namespace Slic3r

#endif
