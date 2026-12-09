#include "StudioClipboardFilaments.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/FilamentRemapper.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r::GUI::StudioObjectClipboard {

namespace {

constexpr std::string_view portable_parameters[] = {
    "nozzle_temperature", "nozzle_temperature_initial_layer", "nozzle_temperature_range_low", "nozzle_temperature_range_high",
    "cool_plate_temp", "cool_plate_temp_initial_layer", "eng_plate_temp", "eng_plate_temp_initial_layer",
    "hot_plate_temp", "hot_plate_temp_initial_layer", "textured_plate_temp", "textured_plate_temp_initial_layer",
    "supertack_plate_temp", "supertack_plate_temp_initial_layer", "effect_plate_temp", "effect_plate_temp_initial_layer",
    "filament_diameter", "filament_max_volumetric_speed", "filament_flow_ratio", "filament_density",
    "fan_min_speed", "fan_max_speed", "overhang_fan_speed", "close_fan_the_first_x_layers", "full_fan_speed_layer",
    "slow_down_layer_time", "fan_cooling_layer_time", "additional_cooling_fan_speed", "slow_down_min_speed",
    "slow_down_for_layer_cooling", "filament_is_support"
};

template<class T>
T project_slot(const DynamicPrintConfig &config, const char *key, size_t index)
{
    const auto *option = dynamic_cast<const ConfigOptionVector<T> *>(config.option(key));
    return option != nullptr && index < option->values.size() ? option->values[index] : T{};
}

template<class T>
bool set_portable_parameter(ConfigOption *raw, double value)
{
    auto *option = dynamic_cast<ConfigOptionVector<T> *>(raw);
    if (option == nullptr)
        return false;
    if constexpr (std::is_integral_v<T>)
        if (std::trunc(value) != value || value < std::numeric_limits<T>::lowest() || value > std::numeric_limits<T>::max())
            return false;
    option->values.assign(std::max<size_t>(1, option->values.size()), static_cast<T>(value));
    return true;
}

std::optional<double> portable_parameter(const ConfigOption *raw)
{
    const auto read = [raw](auto fallback) -> std::optional<double> {
        const auto *option = dynamic_cast<const ConfigOptionVector<decltype(fallback)> *>(raw);
        return option != nullptr && !option->empty() && !option->is_nil(0) ? std::optional<double>(option->values.front()) : std::nullopt;
    };
    if (auto value = read(double{}))
        return value;
    if (auto value = read(int{}))
        return value;
    return read(static_cast<unsigned char>(0));
}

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

std::string filament_material(const Preset &preset)
{
    return project_slot<std::string>(preset.config, "filament_type", 0);
}

Filament describe_filament(const PresetBundle &bundle, int id, bool include_profile = false)
{
    Filament filament{};
    filament.id = id;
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
    if (const Preset *preset = bundle.filaments.find_preset(bundle.filament_presets[index], false)) {
        filament.material = filament_material(*preset);
        filament.preset_name = preset->name;
        for (std::string_view key : portable_parameters) {
            if (!include_profile && key != "filament_is_support")
                continue;
            const std::string name(key);
            if (auto value = portable_parameter(preset->config.option(name)); value && std::isfinite(*value))
                filament.preset_parameters.emplace(name, *value);
        }
    }
    filament.is_mixed = bundle.is_mixed_filament(index);
    if (filament.is_mixed) {
        const auto &config = bundle.project_config;
        const auto components = parse_mixed_components(project_slot<std::string>(config, "filament_mixed_components", index));
        filament.mixed = MixedFilament{{components.begin(), components.end()},
            project_slot<std::string>(config, "filament_mixed_sublayer_ratios", index),
            bool(project_slot<unsigned char>(config, "filament_mixed_gradient", index)),
            project_slot<std::string>(config, "filament_mixed_gradient_range", index),
            project_slot<std::string>(config, "filament_mixed_gradient_curve", index),
            bool(project_slot<unsigned char>(config, "filament_mixed_gradient_per_part", index))};
    }
    return filament;
}

bool same_filament_color(const Filament &source, const Filament &target)
{
    const auto same_color = [](const std::string &left, const std::string &right) {
        std::array<unsigned char, 4> a, b;
        return parse_filament_color_rgba(left, a.data()) && parse_filament_color_rgba(right, b.data()) && a == b;
    };
    const FilamentColorDetails solid;
    const auto &source_colors = source.color_details ? *source.color_details : solid;
    const auto &target_colors = target.color_details ? *target.color_details : solid;
    return same_color(source.color, target.color) && source_colors.is_gradient == target_colors.is_gradient &&
           std::equal(source_colors.colors.begin(), source_colors.colors.end(), target_colors.colors.begin(), target_colors.colors.end(),
                      same_color);
}

bool same_material(const Filament &source, const Filament &target)
{
    const auto support = [](const Filament &filament) {
        const auto value = filament.preset_parameters.find("filament_is_support");
        return value != filament.preset_parameters.end() && value->second != 0;
    };
    return source.material == target.material &&
           (source.preset_parameters.count("filament_is_support") == 0 || support(source) == support(target));
}

bool matches_portable_settings(const Filament &source, const Preset &target)
{
    // Older payloads can omit settings. Every supplied value must agree with the destination preset.
    return std::all_of(source.preset_parameters.begin(), source.preset_parameters.end(), [&](const auto &setting) {
        return portable_parameter(target.config.option(setting.first)) == setting.second;
    });
}

bool compatible_with_destination_printer(const PresetBundle &bundle, const Preset &preset,
                                         const std::vector<std::string> &extra_compatible_printers)
{
    const auto printer = bundle.printers.get_edited_preset_with_vendor_profile();
    const auto filament = bundle.filaments.get_preset_with_vendor_profile(preset);
    return is_compatible_with_printer(filament, printer) ||
           ((filament.vendor == nullptr || filament.vendor == printer.vendor) &&
            is_compatible_with_printer_names(filament, extra_compatible_printers));
}

bool valid_color(std::string_view color)
{
    unsigned char rgba[4];
    return parse_filament_color_rgba(std::string(color), rgba);
}

std::string resolve_filament_preset(PresetBundle &bundle, const Filament &source,
                                    const std::vector<std::string> &extra_compatible_printers)
{
    const Preset *base = nullptr;
    const Preset *matching = nullptr;
    const std::string generic_name = "Generic " + source.material;
    const auto prefer = [&](const Preset &preset, const Preset *previous) {
        return previous == nullptr || (previous->is_default && !preset.is_default) ||
               (boost::starts_with(preset.name, generic_name) && !boost::starts_with(previous->name, generic_name));
    };

    for (size_t i = 0; i < bundle.filaments.get_presets().size(); ++i) {
        const Preset &preset = bundle.filaments.preset(i);
        if (filament_material(preset) != source.material ||
            !compatible_with_destination_printer(bundle, preset, extra_compatible_printers))
            continue;
        if (matches_portable_settings(source, preset)) {
            if (preset.name == source.preset_name)
                return preset.name;
            if (prefer(preset, matching))
                matching = &preset;
        }
        if (!preset.is_project_embedded && prefer(preset, base))
            base = &preset;
    }
    if (matching != nullptr)
        return matching->name;
    if (source.preset_parameters.empty())
        throw std::runtime_error(_u8L("The copied filament has no matching material preset or portable settings."));
    if (base == nullptr)
        base = &bundle.filaments.default_preset();
    DynamicPrintConfig config = base->config;
    for (const auto &[key, value] : source.preset_parameters) {
        const ConfigOptionDef *definition = print_config_def.get(key);
        if (!is_portable_filament_parameter(key) || definition == nullptr || !std::isfinite(value) ||
            value < definition->min || value > definition->max ||
            ((key == "filament_flow_ratio" || key == "filament_diameter" || key == "filament_density") && value <= 0) ||
            ((key == "slow_down_for_layer_cooling" || key == "filament_is_support") && value != 0 && value != 1))
            throw std::runtime_error(_u8L("The copied filament contains an invalid portable setting."));
        ConfigOption *option = config.option(key, true);
        if (!set_portable_parameter<double>(option, value) && !set_portable_parameter<int>(option, value) &&
            !set_portable_parameter<unsigned char>(option, value))
            throw std::runtime_error(_u8L("The copied filament contains an invalid portable setting."));
    }
    config.option<ConfigOptionStrings>("filament_type", true)->values = {source.material};
    std::string stem = source.preset_name.empty() ? source.material : source.preset_name;
    std::replace_if(stem.begin(), stem.end(), [](unsigned char ch) {
        return ch < 32 || std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos;
    }, '_');
    stem += " (Clipboard)";
    std::string name = stem;
    for (size_t suffix = 2; bundle.filaments.find_preset(name, false) != nullptr; ++suffix)
        name = stem + " " + std::to_string(suffix);
    const std::string base_name = base->name;
    const std::string filament_id = filament_material(*base) == source.material ? base->filament_id : std::string{};
    config.opt_string("inherits", true) = base_name;
    config.option<ConfigOptionStrings>("filament_settings_id", true)->values = {name};
    Preset &preset = bundle.filaments.load_preset({}, name, std::move(config), false);
    preset.is_project_embedded = true;
    preset.is_visible = true;
    preset.name_from_3mf = name;
    preset.filament_id = filament_id;
    return name;
}

void write_slot_colors(PresetBundle &bundle, size_t index, const Filament &source)
{
    auto &config = bundle.project_config;
    config.option<ConfigOptionStrings>("filament_colour")->values[index] = source.color;
    auto &color_pack = config.option<ConfigOptionStrings>("filament_multi_colour")->values[index];
    color_pack = source.color;
    if (source.color_details && !source.color_details->colors.empty()) {
        const auto &colors = source.color_details->colors;
        color_pack = colors.front();
        for (size_t i = 1; i < colors.size(); ++i)
            color_pack += " " + colors[i];
    }
    config.option<ConfigOptionStrings>("filament_colour_type")->values[index] =
        source.color_details && source.color_details->is_gradient ? "0" : "1";
}

std::string component_string(const std::vector<int> &components)
{
    std::string result;
    for (int component : components) {
        if (!result.empty())
            result += ',';
        result += std::to_string(component);
    }
    return result;
}

void validate_mixed_recipe(const MixedFilament &recipe)
{
    // Validate syntax on a miniature palette. The actual component IDs are validated using the source descriptors.
    const size_t count = recipe.components.size();
    if (count < 2 || count > MAX_PHYSICAL_FILAMENT_COUNT)
        throw std::runtime_error(_u8L("The copied mixed filament has an invalid recipe."));
    std::vector<int> components(count);
    std::iota(components.begin(), components.end(), 1);
    std::vector<unsigned char> mixed(count + 1, false), gradients(count + 1, false);
    std::vector<std::string> component_rows(count + 1), ratios(count + 1), ranges(count + 1), curves(count + 1);
    mixed.back() = true;
    gradients.back() = recipe.gradient;
    component_rows.back() = component_string(components);
    ratios.back() = recipe.ratios;
    ranges.back() = recipe.gradient_range;
    curves.back() = recipe.gradient_curve;
    if (!validate_mixed_filament_params(mixed, component_rows, ratios, gradients, ranges, curves).empty())
        throw std::runtime_error(_u8L("The copied mixed filament has an invalid recipe."));
}

bool same_recipe(const MixedFilament &left, const MixedFilament &right)
{
    return left.components == right.components && left.gradient == right.gradient &&
           left.gradient_range == right.gradient_range && left.gradient_curve == right.gradient_curve &&
           left.per_part_gradient == right.per_part_gradient &&
           parse_mixed_ratios(left.ratios, left.components.size()) == parse_mixed_ratios(right.ratios, right.components.size());
}

void write_mixed_preset(PresetBundle &bundle, size_t index, const Filament &source, const MixedFilament &recipe)
{
    write_slot_colors(bundle, index, source);
    auto &config = bundle.project_config;
    config.option<ConfigOptionBools>("filament_is_mixed")->values[index] = true;
    config.option<ConfigOptionStrings>("filament_mixed_components")->values[index] = component_string(recipe.components);
    config.option<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values[index] = recipe.ratios;
    config.option<ConfigOptionBools>("filament_mixed_gradient")->values[index] = recipe.gradient;
    config.option<ConfigOptionStrings>("filament_mixed_gradient_range")->values[index] = recipe.gradient_range;
    config.option<ConfigOptionStrings>("filament_mixed_gradient_curve")->values[index] = recipe.gradient_curve;
    config.option<ConfigOptionBools>("filament_mixed_gradient_per_part")->values[index] = recipe.per_part_gradient;
    bundle.filament_presets[index] = bundle.filament_presets[recipe.components.front() - 1];
    config.option<ConfigOptionStrings>("filament_diameter_map")->values[index] =
        project_slot<std::string>(config, "filament_diameter_map", recipe.components.front() - 1);
}

void apply_filament_map(Model &model, const std::vector<int> &mapping, int destination_count)
{
    auto remap_config = [&mapping](ModelConfig &config) {
        auto remap_key = [&mapping, &config](const std::string &key) {
            if (const auto *option = config.option(key)) {
                const int id = option->getInt();
                if (id > 0 && size_t(id) <= mapping.size() && mapping[id - 1] > 0 && mapping[id - 1] != id)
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

bool is_portable_filament_parameter(std::string_view key)
{
    return std::find(std::begin(portable_parameters), std::end(portable_parameters), key) != std::end(portable_parameters);
}

std::vector<Filament> describe_used_filaments(const Model &model, const PresetBundle &bundle)
{
    std::vector<Filament> result;
    if (bundle.printers.get_edited_preset().printer_technology() != ptFFF)
        return result;
    std::set<int> ids = used_filament_ids(model);
    for (int id : ids) {
        if (id < 1 || size_t(id) > bundle.filament_presets.size())
            throw std::runtime_error(_u8L("An object refers to a filament outside the source project."));
        if (bundle.is_mixed_filament(id - 1)) {
            const auto filament = describe_filament(bundle, id);
            validate_mixed_recipe(*filament.mixed);
            for (int component : filament.mixed->components) {
                if (component < 1 || size_t(component) > bundle.filament_presets.size() || bundle.is_mixed_filament(component - 1))
                    throw std::runtime_error(_u8L("The copied mixed filament has an invalid component."));
                ids.insert(component);
            }
        }
    }
    for (int id : ids)
        result.push_back(describe_filament(bundle, id, !bundle.is_mixed_filament(id - 1)));
    return result;
}

void remap_filaments(Model &model, const std::vector<Filament> &source, PresetBundle &bundle)
{
    if (source.empty() || bundle.printers.get_edited_preset().printer_technology() != ptFFF)
        return;

    std::map<int, const Filament *> descriptors;
    for (const Filament &filament : source) {
        if (filament.id < 1 || filament.id > int(MAX_FILAMENT_COUNT) ||
            !descriptors.emplace(filament.id, &filament).second || filament.material.empty() || !valid_color(filament.color) ||
            (filament.color_details && !std::all_of(filament.color_details->colors.begin(),
                                                   filament.color_details->colors.end(), valid_color)))
            throw std::runtime_error(_u8L("The clipboard contains an invalid filament assignment."));
    }
    std::set<int> required_ids = used_filament_ids(model);
    std::map<int, std::set<int>> distinct_components;
    for (int id : required_ids) {
        const auto entry = descriptors.find(id);
        if (entry == descriptors.end())
            throw std::runtime_error(_u8L("The clipboard filament assignments are incomplete."));
        const Filament &filament = *entry->second;
        if (!filament.is_mixed)
            continue;
        if (!filament.mixed)
            throw std::runtime_error(_u8L("The clipboard does not contain the mixed filament recipe. Copy it again using an up-to-date Bambu Studio."));
        validate_mixed_recipe(*filament.mixed);
        for (int component : filament.mixed->components) {
            const auto dependency = descriptors.find(component);
            if (dependency == descriptors.end() || dependency->second->is_mixed || dependency->second->material != filament.material)
                throw std::runtime_error(_u8L("The copied mixed filament has an invalid component."));
            required_ids.insert(component);
            for (int other : filament.mixed->components)
                if (component != other)
                    distinct_components[component].insert(other);
        }
    }
    if (descriptors.size() != required_ids.size())
        throw std::runtime_error(_u8L("The clipboard contains an unused filament assignment."));

    const size_t old_count = bundle.filament_presets.size();
    const size_t physical_count = bundle.physical_filament_count();
    if (old_count > MAX_FILAMENT_COUNT || physical_count > MAX_PHYSICAL_FILAMENT_COUNT ||
        old_count - physical_count > MAX_MIXED_FILAMENT_COUNT)
        throw std::runtime_error(_u8L("The destination project exceeds its filament capacity."));
    std::vector<Filament> destination;
    for (size_t index = 0; index < old_count; ++index) {
        destination.push_back(describe_filament(bundle, int(index + 1)));
        if (destination.back().is_mixed != (index >= physical_count))
            throw std::runtime_error(_u8L("The destination project has an invalid mixed filament order."));
    }

    const auto extra_compatible_printers = bundle.get_extra_compatible_printers_by_full_stat();
    std::vector<int> mapping(MAX_FILAMENT_COUNT, 0);
    std::vector<const Filament *> new_physical;
    for (const auto &[id, filament] : descriptors) {
        if (filament->is_mixed)
            continue;
        const auto &distinct = distinct_components[id];
        const auto can_use = [&](const Filament &target, int target_id) {
            return filament->material == target.material && same_filament_color(*filament, target) &&
                   std::none_of(distinct.begin(), distinct.end(), [&](int other) { return mapping[other - 1] == target_id; });
        };
        int match = 0;
        for (size_t index = 0; index < physical_count; ++index) {
            const Filament &target = destination[index];
            if (!can_use(target, int(index + 1)))
                continue;
            const Preset *preset = bundle.filaments.find_preset(target.preset_name, false);
            if (preset == nullptr || !matches_portable_settings(*filament, *preset) ||
                !compatible_with_destination_printer(bundle, *preset, extra_compatible_printers))
                continue;
            if (match == 0)
                match = int(index + 1);
            if (filament->preset_name == target.preset_name) {
                match = int(index + 1);
                break;
            }
        }
        if (match == 0) {
            const auto pending = std::find_if(new_physical.begin(), new_physical.end(), [&](const Filament *target) {
                return filament->preset_parameters == target->preset_parameters && can_use(*target, mapping[target->id - 1]);
            });
            if (pending != new_physical.end())
                match = mapping[(*pending)->id - 1];
        }
        if (match == 0) {
            new_physical.push_back(filament);
            match = int(physical_count + new_physical.size());
        }
        mapping[id - 1] = match;
    }
    if (physical_count + new_physical.size() > MAX_PHYSICAL_FILAMENT_COUNT || old_count + new_physical.size() > MAX_FILAMENT_COUNT)
        throw std::runtime_error(_u8L("There is not enough room for the copied physical filaments."));

    std::vector<std::pair<const Filament *, MixedFilament>> new_mixed;
    for (const auto &[id, filament] : descriptors) {
        if (!filament->is_mixed)
            continue;
        MixedFilament recipe = *filament->mixed;
        for (int &component : recipe.components)
            component = mapping[component - 1];
        const auto existing = std::find_if(destination.begin() + physical_count, destination.end(), [&](const Filament &target) {
            return target.mixed && same_material(*filament, target) && same_filament_color(*filament, target) &&
                   same_recipe(recipe, *target.mixed);
        });
        if (existing != destination.end()) {
            mapping[id - 1] = existing->id + int(new_physical.size());
        } else {
            const auto pending = std::find_if(new_mixed.begin(), new_mixed.end(), [&](const auto &target) {
                return same_material(*filament, *target.first) && same_filament_color(*filament, *target.first) &&
                       same_recipe(recipe, target.second);
            });
            if (pending != new_mixed.end()) {
                mapping[id - 1] = int(old_count + new_physical.size() + (pending - new_mixed.begin()) + 1);
            } else {
                new_mixed.emplace_back(filament, std::move(recipe));
                mapping[id - 1] = int(old_count + new_physical.size() + new_mixed.size());
            }
        }
    }
    if (old_count - physical_count + new_mixed.size() > MAX_MIXED_FILAMENT_COUNT ||
        old_count + new_physical.size() + new_mixed.size() > MAX_FILAMENT_COUNT)
        throw std::runtime_error(_u8L("There is not enough room for the copied mixed filaments."));

    std::vector<std::string> new_presets;
    for (const Filament *filament : new_physical)
        new_presets.push_back(resolve_filament_preset(bundle, *filament, extra_compatible_printers));
    bundle.insert_project_filament_slots(physical_count, new_physical.size());
    for (size_t index = 0; index < new_physical.size(); ++index) {
        bundle.filament_presets[physical_count + index] = std::move(new_presets[index]);
        write_slot_colors(bundle, physical_count + index, *new_physical[index]);
    }
    const size_t first_new_mixed = bundle.filament_presets.size();
    bundle.insert_project_filament_slots(first_new_mixed, new_mixed.size());
    for (size_t index = 0; index < new_mixed.size(); ++index) {
        const auto &[filament, recipe] = new_mixed[index];
        write_mixed_preset(bundle, first_new_mixed + index, *filament, recipe);
    }
    if (std::any_of(required_ids.begin(), required_ids.end(), [&](int id) { return mapping[id - 1] != id; }))
        apply_filament_map(model, mapping, int(bundle.filament_presets.size()));
}

void shift_existing_mixed_filament_ids(Model &model, size_t first_mixed, size_t previous_count, int delta)
{
    if (delta == 0 || first_mixed >= previous_count)
        return;
    if (previous_count > MAX_FILAMENT_COUNT || int(first_mixed) + delta < 0 || int(previous_count) + delta > int(MAX_FILAMENT_COUNT))
        throw std::runtime_error(_u8L("The existing mixed filament slots cannot be shifted."));
    std::vector<int> mapping(MAX_FILAMENT_COUNT);
    std::iota(mapping.begin(), mapping.end(), 1);
    for (size_t index = first_mixed; index < previous_count; ++index)
        mapping[index] += delta;
    apply_filament_map(model, mapping, int(MAX_FILAMENT_COUNT));
    for (auto &plate : model.plates_custom_gcodes)
        for (auto &item : plate.second.gcodes)
            if (item.type == CustomGCode::ToolChange && item.extruder > int(first_mixed) && item.extruder <= int(previous_count))
                item.extruder += delta;
}

} // namespace Slic3r::GUI::StudioObjectClipboard
