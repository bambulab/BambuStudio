#ifndef slic3r_GUI_StudioClipboardFilaments_hpp_
#define slic3r_GUI_StudioClipboardFilaments_hpp_

#include <string>
#include <vector>

class wxWindow;

namespace Slic3r {
class Model;
class PresetBundle;

namespace GUI::StudioObjectClipboard {

struct Filament
{
    int         id;
    std::string material;
    std::string color;
    bool        is_mixed = false;
};

std::vector<Filament> describe_used_filaments(const Model& model, const PresetBundle& bundle);
bool remap_filaments(Model& model, const std::vector<Filament>& source, const PresetBundle& bundle, wxWindow* parent);

} // namespace GUI::StudioObjectClipboard
} // namespace Slic3r

#endif
