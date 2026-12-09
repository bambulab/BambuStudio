#include "StudioClipboardFilaments.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <wx/choicdlg.h>

namespace Slic3r::GUI::StudioObjectClipboard {

namespace {

bool has_implicit_object_filament(const ModelObject &object)
{
    return !object.config.has("extruder") || object.config.extruder() <= 0;
}

std::set<int> used_filament_ids(const Model &model)
{
    std::set<int> ids;
    auto collect = [&ids](const ModelConfig &config) {
        auto collect_key = [&ids, &config](const std::string &key) {
            const auto *option = config.option(key);
            if (option != nullptr && option->getInt() > 0)
                ids.insert(option->getInt());
        };
        collect_key("extruder");
        for (const std::string &key : filament_index_object_keys())
            collect_key(key);
    };

    for (const ModelObject *object : model.objects) {
        const bool implicit_base = has_implicit_object_filament(*object);
        collect(object->config);
        for (const auto &range : object->layer_config_ranges)
            collect(range.second);
        for (const ModelVolume *volume : object->volumes) {
            if (implicit_base && (volume->is_model_part() || volume->is_modifier()) &&
                (!volume->config.has("extruder") || volume->config.extruder() <= 0))
                ids.insert(1);
            collect(volume->config);
            if (volume->mmu_segmentation_facets.empty())
                continue;
            TriangleSelector selector(volume->mesh());
            selector.deserialize(volume->mmu_segmentation_facets.get_data(), false);
            for (const auto &triangle : selector.get_triangles())
                if (triangle.valid() && !triangle.is_split() && triangle.get_state() != EnforcerBlockerType::NONE)
                    ids.insert(int(triangle.get_state()));
        }
    }
    return ids;
}

Filament describe_filament(const PresetBundle &bundle, int id)
{
    Filament filament {id, {}, {}};
    const size_t index = size_t(id - 1);
    if (index >= bundle.filament_presets.size())
        return filament;

    const auto *colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour");
    if (colors != nullptr && index < colors->values.size())
        filament.color = colors->values[index];
    filament.color_details.emplace();
    const auto *color_packs = bundle.project_config.option<ConfigOptionStrings>("filament_multi_colour");
    if (color_packs != nullptr && index < color_packs->values.size()) {
        std::vector<std::string> pack = split_string(color_packs->values[index], ' ');
        pack.erase(std::remove(pack.begin(), pack.end(), std::string{}), pack.end());
        if (pack.size() > 1) {
            const auto *types = bundle.project_config.option<ConfigOptionStrings>("filament_colour_type");
            if (types != nullptr && index < types->values.size())
                filament.color_details->is_gradient = types->values[index] == "0";
            filament.color_details->colors = std::move(pack);
        }
    }
    if (const Preset *preset = bundle.filaments.find_preset(bundle.filament_presets[index]))
        if (const auto *types = preset->config.option<ConfigOptionStrings>("filament_type"); types != nullptr && !types->values.empty())
            filament.material = types->values.front();
    filament.is_mixed = bundle.is_mixed_filament(index);
    return filament;
}

wxString filament_label(const Filament &filament)
{
    const wxString material = filament.material.empty() ? _L("Unknown material") : wxString::FromUTF8(filament.material);
    wxString color = filament.color.empty() ? _L("Unknown color") : wxString::FromUTF8(filament.color);
    if (filament.color_details && !filament.color_details->colors.empty()) {
        color.clear();
        for (const std::string &component : filament.color_details->colors) {
            if (!color.empty())
                color += ", ";
            color += wxString::FromUTF8(component);
        }
        color = filament.color_details->is_gradient ? wxString::Format(_L("Gradient: %s"), color)
                                                   : wxString::Format(_L("Multicolor: %s"), color);
    }
    return filament.is_mixed
        ? wxString::Format(_L("Filament %d (%s, %s, mixed)"), filament.id, material, color)
        : wxString::Format(_L("Filament %d (%s, %s)"), filament.id, material, color);
}

int choose_filament(const Filament &source, const std::vector<Filament> &destination, wxWindow *parent)
{
    size_t best_index = 0;
    int best_score = -1;
    int exact_matches = 0;
    for (size_t index = 0; index < destination.size(); ++index) {
        const Filament &target = destination[index];
        const bool same_kind = source.is_mixed == target.is_mixed;
        const bool same_material = !source.material.empty() && source.material == target.material;
        const bool same_primary = !source.color.empty() && boost::iequals(source.color, target.color);
        const bool same_color = same_primary && source.color_details && target.color_details &&
            source.color_details->is_gradient == target.color_details->is_gradient &&
            std::equal(source.color_details->colors.begin(), source.color_details->colors.end(),
                       target.color_details->colors.begin(), target.color_details->colors.end(),
                       [](const std::string &left, const std::string &right) { return boost::iequals(left, right); });
        if (!source.is_mixed && same_kind && same_material && same_color)
            ++exact_matches;
        const int score = 8 * same_kind + 4 * same_material + 2 * same_color + same_primary;
        if (score > best_score) {
            best_index = index;
            best_score = score;
        }
    }
    if (exact_matches == 1)
        return destination[best_index].id;

    wxArrayString choices;
    for (const Filament &target : destination)
        choices.Add(filament_label(target));
    wxSingleChoiceDialog dialog(parent,
        wxString::Format(_L("Copied %s. Choose a filament in this project."), filament_label(source)),
        _L("Map copied filament"), choices);
    dialog.SetSelection(int(best_index));
    if (dialog.ShowModal() != wxID_OK)
        return 0;
    const int selected = dialog.GetSelection();
    return selected >= 0 && size_t(selected) < destination.size() ? destination[size_t(selected)].id : 0;
}

void apply_filament_map(Model &model, const std::vector<int> &mapping, int destination_count)
{
    auto remap_config = [&mapping](ModelConfig &config) {
        auto remap_key = [&mapping, &config](const std::string &key) {
            if (const auto *option = config.option(key)) {
                const int id = option->getInt();
                if (id > 0 && mapping[id - 1] != id)
                    config.set_key_value(key, new ConfigOptionInt(mapping[id - 1]));
            }
        };
        remap_key("extruder");
        for (const std::string &key : filament_index_object_keys())
            remap_key(key);
    };

    for (ModelObject *object : model.objects) {
        const bool implicit_base = has_implicit_object_filament(*object);
        remap_config(object->config);
        if (implicit_base && mapping.front() > 1)
            object->config.set_key_value("extruder", new ConfigOptionInt(mapping.front()));
        for (auto &range : object->layer_config_ranges)
            remap_config(range.second);
        for (ModelVolume *volume : object->volumes) {
            remap_config(volume->config);
            if (!volume->mmu_segmentation_facets.empty())
                volume->mmu_segmentation_facets.remap_filament_ids(*volume, EnforcerBlockerType(destination_count), mapping);
        }
    }
}

} // namespace

std::vector<Filament> describe_used_filaments(const Model &model, const PresetBundle &bundle)
{
    std::vector<Filament> result;
    if (bundle.printers.get_edited_preset().printer_technology() == ptFFF)
        for (int id : used_filament_ids(model))
            result.push_back(describe_filament(bundle, id));
    return result;
}

// The model is the clipboard's temporary copy. Resolve every choice before changing it.
bool remap_filaments(Model &model, const std::vector<Filament> &source, const PresetBundle &bundle, wxWindow *parent)
{
    if (source.empty() || bundle.printers.get_edited_preset().printer_technology() != ptFFF)
        return true;
    const std::set<int> used_ids = used_filament_ids(model);
    if (source.size() != used_ids.size())
        throw std::runtime_error(_u8L("The clipboard filament assignments are incomplete."));
    std::set<int> descriptor_ids;
    for (const Filament &filament : source)
        if (filament.id < 1 || filament.id > int(MAX_FILAMENT_COUNT) ||
            used_ids.count(filament.id) == 0 || !descriptor_ids.insert(filament.id).second)
            throw std::runtime_error(_u8L("The clipboard contains an invalid filament assignment."));

    std::vector<Filament> destination;
    const int destination_count = int(std::min(MAX_FILAMENT_COUNT, bundle.filament_presets.size()));
    for (int id = 1; id <= destination_count; ++id)
        destination.push_back(describe_filament(bundle, id));
    if (destination.empty())
        throw std::runtime_error(_u8L("The active project has no filaments to select."));

    std::vector<int> mapping(MAX_FILAMENT_COUNT, 0);
    bool has_remapping = false;
    for (const Filament &filament : source) {
        const int target = choose_filament(filament, destination, parent);
        if (target == 0)
            return false;
        mapping[filament.id - 1] = target;
        has_remapping |= target != filament.id;
    }
    if (has_remapping)
        apply_filament_map(model, mapping, destination_count);
    return true;
}

} // namespace Slic3r::GUI::StudioObjectClipboard
