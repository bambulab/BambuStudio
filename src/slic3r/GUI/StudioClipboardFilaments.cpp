#include "StudioClipboardFilaments.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/FilamentRemapper.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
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

const std::vector<std::string> &preset_variants(const DynamicPrintConfig &config)
{
    static const std::vector<std::string> empty;
    const auto *option = config.option<ConfigOptionStrings>("filament_extruder_variant");
    return option == nullptr ? empty : option->values;
}

template<class T>
bool set_portable_parameter(ConfigOption *raw, double value, std::optional<size_t> index)
{
    auto *option = dynamic_cast<ConfigOptionVector<T> *>(raw);
    if (option == nullptr)
        return false;
    if constexpr (std::is_integral_v<T>)
        if (std::trunc(value) != value || value < std::numeric_limits<T>::lowest() || value > std::numeric_limits<T>::max())
            return false;
    if (index) {
        if (*index >= option->values.size())
            return false;
        option->values[*index] = static_cast<T>(value);
    } else {
        option->values.assign(std::max<size_t>(1, option->values.size()), static_cast<T>(value));
    }
    return true;
}

std::optional<double> portable_parameter(const ConfigOption *raw, size_t index = 0)
{
    const auto read = [raw, index](auto fallback) -> std::optional<double> {
        const auto *option = dynamic_cast<const ConfigOptionVector<decltype(fallback)> *>(raw);
        if (option == nullptr || option->empty())
            return std::nullopt;
        const size_t row = index < option->size() ? index : 0;
        return option->is_nil(row) ? std::nullopt : std::optional<double>(option->values[row]);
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
        const auto &variants = preset_variants(preset->config);
        for (std::string_view key : portable_parameters) {
            if (!include_profile && key != "filament_is_support")
                continue;
            const std::string name(key);
            const auto *option = preset->config.option(name);
            if (!variants.empty() && is_portable_filament_variant_parameter(name)) {
                for (size_t row = 0; row < variants.size(); ++row)
                    if (auto value = portable_parameter(option, row); value && std::isfinite(*value) &&
                        is_portable_filament_variant(variants[row]))
                        filament.variant_parameters[variants[row]].emplace(name, *value);
            } else if (auto value = portable_parameter(option); value && std::isfinite(*value)) {
                filament.preset_parameters.emplace(name, *value);
            }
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
    const auto matches = [&](const auto &settings, size_t row) {
        return std::all_of(settings.begin(), settings.end(), [&](const auto &setting) {
            return portable_parameter(target.config.option(setting.first), row) == setting.second;
        });
    };
    if (!matches(source.preset_parameters, 0))
        return false;
    const auto &variants = preset_variants(target.config);
    for (const auto &[variant, settings] : source.variant_parameters) {
        const auto found = std::find(variants.begin(), variants.end(), variant);
        if (found == variants.end() || !matches(settings, found - variants.begin()))
            return false;
    }
    return true;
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

const MultiNozzleUtils::NozzleInfo *select_installed_nozzle(const PresetBundle &bundle, const Preset &preset,
                                                           const std::vector<MultiNozzleUtils::NozzleInfo> &nozzles,
                                                           std::string_view required_diameter)
{
    if (nozzles.empty())
        return nullptr;
    const auto active = bundle.printers.get_edited_preset_with_vendor_profile();
    const auto filament = bundle.filaments.get_preset_with_vendor_profile(preset);
    const double primary = primary_nozzle_diameter(active.preset.config);
    const std::string active_diameter = primary > 0.0 ? format_diameter_to_str(primary) : std::string{};
    const bool multi_diameter = multi_nozzle_diameter_mode_enabled(bundle.project_config) &&
                                supports_multi_nozzle_diameter_mode(active.preset.config);
    const auto &variants = preset_variants(preset.config);
    const bool variants_complete = bundle.filaments.is_bbl_brand_filament(preset);
    const auto *printable = preset.config.option<ConfigOptionInts>("filament_printable");
    const auto mask = static_cast<unsigned int>(printable && !printable->empty() ? printable->values.front() : -1);
    const auto *extruder_types = active.preset.config.option<ConfigOptionEnumsGeneric>("extruder_type");

    const auto diameter_compatible = [&](const std::string &diameter) {
        if (!multi_diameter || active_diameter == diameter)
            return is_compatible_with_printer(filament, active);
        const std::string model = active.preset.config.opt_string("printer_model");
        bool has_sibling = false;
        for (const Preset &printer : bundle.printers.get_presets()) {
            if (printer.config.opt_string("printer_model") != model ||
                format_diameter_to_str(primary_nozzle_diameter(printer.config)) != diameter)
                continue;
            has_sibling = true;
            if (is_compatible_with_printer(filament, bundle.printers.get_preset_with_vendor_profile(printer)))
                return true;
        }
        return !has_sibling && is_compatible_with_printer(filament, active);
    };

    const MultiNozzleUtils::NozzleInfo *selected = nullptr;
    int best_rank = -1;
    for (const auto &nozzle : nozzles) {
        if (!nozzle.installed || nozzle.volume_type == nvtHybrid || nozzle.extruder_id < 0 ||
            nozzle.extruder_id >= std::numeric_limits<unsigned int>::digits || !(mask & (1u << nozzle.extruder_id)) ||
            (!required_diameter.empty() && nozzle.diameter != required_diameter) ||
            (!multi_diameter && !active_diameter.empty() && nozzle.diameter != active_diameter) ||
            !is_nozzle_printable_for_filament(nozzle.volume_type, variants, variants_complete) ||
            !diameter_compatible(nozzle.diameter))
            continue;
        const auto extruder_type = extruder_types && !extruder_types->empty() ?
            static_cast<ExtruderType>(extruder_types->get_at(nozzle.extruder_id)) : etDirectDrive;
        const auto variant = get_extruder_variant_string(extruder_type, nozzle.volume_type);
        const int rank = 2 * int(std::find(variants.begin(), variants.end(), variant) != variants.end()) +
                         int(nozzle.diameter == active_diameter);
        if (rank > best_rank) {
            selected = &nozzle;
            best_rank = rank;
        }
    }
    return selected;
}

struct ResolvedFilament
{
    std::string preset_name;
    const MultiNozzleUtils::NozzleInfo *nozzle = nullptr;
};

std::optional<ResolvedFilament> resolve_filament_preset(PresetBundle &bundle, const Filament &source,
                                                       const std::vector<std::string> &extra_compatible_printers,
                                                       const std::vector<MultiNozzleUtils::NozzleInfo> &nozzles,
                                                       std::string_view required_diameter, bool save_preset)
{
    const Preset *base = nullptr;
    const Preset *matching = nullptr, *fallback_base = nullptr;
    const MultiNozzleUtils::NozzleInfo *matching_nozzle = nullptr;
    const bool has_inventory = bundle.nozzle_inventory.extruder_count() > 0;
    const std::string generic_name = "Generic " + source.material;
    const auto prefer = [&](const Preset &preset, const Preset *previous) {
        return previous == nullptr || (previous->is_default && !preset.is_default) ||
               (boost::starts_with(preset.name, generic_name) && !boost::starts_with(previous->name, generic_name));
    };

    for (size_t i = 0; i < bundle.filaments.get_presets().size(); ++i) {
        const Preset &preset = bundle.filaments.preset(i);
        if (filament_material(preset) != source.material)
            continue;
        const auto *nozzle = select_installed_nozzle(bundle, preset, nozzles, required_diameter);
        if (nozzle == nullptr && !compatible_with_destination_printer(bundle, preset, extra_compatible_printers))
            continue;
        if (!preset.is_project_embedded && prefer(preset, fallback_base))
            fallback_base = &preset;
        if (has_inventory && nozzle == nullptr)
            continue;
        if (matches_portable_settings(source, preset)) {
            if (preset.name == source.preset_name)
                return ResolvedFilament{preset.name, nozzle};
            if (prefer(preset, matching)) {
                matching = &preset;
                matching_nozzle = nozzle;
            }
        }
        if (!preset.is_project_embedded && prefer(preset, base))
            base = &preset;
    }
    if (matching != nullptr)
        return ResolvedFilament{matching->name, matching_nozzle};
    if (source.preset_parameters.empty() && source.variant_parameters.empty())
        return std::nullopt;
    if (base == nullptr)
        base = fallback_base != nullptr ? fallback_base : &bundle.filaments.default_preset();
    DynamicPrintConfig config = base->config;
    const auto apply_setting = [&](const std::string &key, double value, std::optional<size_t> row) {
        const ConfigOptionDef *definition = print_config_def.get(key);
        if (!is_portable_filament_parameter(key) || definition == nullptr || !std::isfinite(value) ||
            value < definition->min || value > definition->max ||
            ((key == "filament_flow_ratio" || key == "filament_diameter") && value <= 0) ||
            ((key == "slow_down_for_layer_cooling" || key == "filament_is_support") && value != 0 && value != 1))
            throw std::runtime_error(_u8L("The copied filament contains an invalid portable setting."));
        ConfigOption *option = config.option(key, true);
        if (row) {
            auto *values = dynamic_cast<ConfigOptionVectorBase *>(option);
            if (values != nullptr && *row >= values->size())
                values->resize(preset_variants(config).size(), definition->default_value.get());
        }
        if (!set_portable_parameter<double>(option, value, row) && !set_portable_parameter<int>(option, value, row) &&
            !set_portable_parameter<unsigned char>(option, value, row))
            throw std::runtime_error(_u8L("The copied filament contains an invalid portable setting."));
    };
    for (const auto &[key, value] : source.preset_parameters)
        apply_setting(key, value, std::nullopt);
    if (!source.variant_parameters.empty()) {
        auto &variants = config.option<ConfigOptionStrings>("filament_extruder_variant", true)->values;
        for (const auto &[variant, settings] : source.variant_parameters) {
            if (!is_portable_filament_variant(variant))
                throw std::runtime_error(_u8L("The copied filament contains an invalid nozzle variant."));
            if (std::find(variants.begin(), variants.end(), variant) == variants.end())
                variants.push_back(variant);
        }
        for (const std::string &key : filament_options_with_variant) {
            auto *option = dynamic_cast<ConfigOptionVectorBase *>(config.option(key));
            if (option != nullptr && !option->empty())
                option->resize(variants.size());
        }
        config.option<ConfigOptionInts>("filament_self_index", true)->values.assign(variants.size(), 1);
        for (const auto &[variant, settings] : source.variant_parameters) {
            const size_t row = std::find(variants.begin(), variants.end(), variant) - variants.begin();
            for (const auto &[key, value] : settings) {
                if (!is_portable_filament_variant_parameter(key))
                    throw std::runtime_error(_u8L("The copied filament contains an invalid portable setting."));
                apply_setting(key, value, row);
            }
        }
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
    const std::string filament_id = filament_material(*base) == source.material ? base->filament_id : std::string{};
    config.opt_string("inherits", true) = base->name;
    config.option<ConfigOptionStrings>("filament_settings_id", true)->values = {name};
    Preset candidate(Preset::TYPE_FILAMENT, name, false);
    candidate.config = std::move(config);
    const auto *nozzle = select_installed_nozzle(bundle, candidate, nozzles, required_diameter);
    if (has_inventory && nozzle == nullptr)
        return std::nullopt;
    if (save_preset) {
        Preset &preset = bundle.filaments.load_preset({}, name, std::move(candidate.config), false);
        preset.is_project_embedded = true;
        preset.is_visible = true;
        preset.name_from_3mf = name;
        preset.filament_id = filament_id;
    }
    return ResolvedFilament{name, nozzle};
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

void write_slot_nozzle(PresetBundle &bundle, size_t index, const MultiNozzleUtils::NozzleInfo &nozzle)
{
    auto &config = bundle.project_config;
    config.option<ConfigOptionInts>("filament_map")->values[index] = nozzle.extruder_id + 1;
    config.option<ConfigOptionInts>("filament_nozzle_map")->values[index] = nozzle.group_id;
    config.option<ConfigOptionInts>("filament_volume_map")->values[index] = nozzle.volume_type;
    if (multi_nozzle_diameter_mode_enabled(config) &&
        supports_multi_nozzle_diameter_mode(bundle.printers.get_edited_preset().config))
        config.option<ConfigOptionStrings>("filament_diameter_map")->values[index] = nozzle.diameter;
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
    const size_t first_component = recipe.components.front() - 1;
    bundle.filament_presets[index] = bundle.filament_presets[first_component];
    config.option<ConfigOptionStrings>("filament_diameter_map")->values[index] =
        project_slot<std::string>(config, "filament_diameter_map", first_component);
    for (const char *key : {"filament_map", "filament_nozzle_map", "filament_volume_map"}) {
        auto &values = config.option<ConfigOptionInts>(key)->values;
        values[index] = values[first_component];
    }
}

void apply_filament_map(Model &model, const std::vector<int> &assignments, int destination_count,
                        const std::vector<int> *snapshot_slots = nullptr)
{
    // On Merge with, explicit extruders and paint follow the target. Feature overrides
    // naming the removed slot are cleared and an implicit object base still defaults to slot 1.
    const auto &slots = snapshot_slots ? *snapshot_slots : assignments;
    auto remap_config = [&](ModelConfig &config, bool height_range = false) {
        auto remap_key = [&](const std::string &key, const std::vector<int> &mapping) {
            if (const auto *option = config.option(key)) {
                const int id = option->getInt();
                if (id <= 0 || size_t(id) > mapping.size() || mapping[id - 1] == id)
                    return;
                if (mapping[id - 1] > 0 || (snapshot_slots && height_range && key == "extruder"))
                    config.set_key_value(key, new ConfigOptionInt(mapping[id - 1]));
                else if (snapshot_slots)
                    config.erase(key);
            }
        };
        remap_key("extruder", assignments);
        for (const std::string &key : filament_index_object_keys())
            remap_key(key, slots);
    };

    for (ModelObject *object : model.objects) {
        const bool implicit_base = has_implicit_object_filament(*object);
        remap_config(object->config);
        if (implicit_base && slots.front() > 1)
            object->config.set_key_value("extruder", new ConfigOptionInt(slots.front()));
        for (auto &range : object->layer_config_ranges)
            remap_config(range.second, true);
        for (ModelVolume *volume : object->volumes) {
            remap_config(volume->config);
            if (!volume->mmu_segmentation_facets.empty())
                volume->mmu_segmentation_facets.remap_filament_ids(*volume, EnforcerBlockerType(destination_count), assignments);
        }
    }
}

} // namespace

bool is_portable_filament_parameter(std::string_view key)
{
    return std::find(std::begin(portable_parameters), std::end(portable_parameters), key) != std::end(portable_parameters);
}

bool is_portable_filament_variant_parameter(const std::string &key)
{
    return is_portable_filament_parameter(key) && filament_options_with_variant.count(key) != 0;
}

bool is_portable_filament_variant(std::string_view name)
{
    static const auto names = [] {
        std::set<std::string, std::less<>> result;
        for (int type = 0; type <= etMaxExtruderType; ++type)
            for (const NozzleVolumeType flow : get_valid_nozzle_volume_type())
                result.insert(get_extruder_variant_string(static_cast<ExtruderType>(type), flow));
        return result;
    }();
    return names.count(name) != 0;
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
            auto &distinct = distinct_components[component];
            for (int other : filament.mixed->components)
                if (component != other)
                    distinct.insert(other);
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
    const bool has_inventory = bundle.nozzle_inventory.extruder_count() > 0;
    std::vector<MultiNozzleUtils::NozzleInfo> installed_nozzles;
    if (has_inventory) {
        DynamicPrintConfig machine_config = bundle.printers.get_edited_preset().config;
        bundle.nozzle_inventory.export_to(machine_config);
        PrintConfig machine;
        machine.apply(machine_config, true);
        installed_nozzles = MultiNozzleUtils::build_nozzle_list_from_extruder_nozzles(machine);
    }

    struct NewPhysicalSlot {
        const Filament *filament;
        std::string diameter;
    };
    struct PhysicalSlotPlan {
        std::vector<int> mapping = std::vector<int>(MAX_FILAMENT_COUNT, 0);
        std::vector<NewPhysicalSlot> new_slots;
    } plan;
    const auto assign_physical_slot = [&](PhysicalSlotPlan &candidate, const Filament &filament, const std::string *diameter) {
        const auto distinct = distinct_components.find(filament.id);
        const auto can_use = [&](const Filament &target, int target_id) {
            return filament.material == target.material && same_filament_color(filament, target) &&
                   (distinct == distinct_components.end() || std::none_of(distinct->second.begin(), distinct->second.end(),
                       [&](int other) { return candidate.mapping[other - 1] == target_id; }));
        };
        int match = 0;
        for (size_t index = 0; index < physical_count; ++index) {
            const Filament &target = destination[index];
            if (!can_use(target, int(index + 1)) ||
                (diameter && project_slot<std::string>(bundle.project_config, "filament_diameter_map", index) != *diameter))
                continue;
            const Preset *preset = bundle.filaments.find_preset(target.preset_name, false);
            if (preset == nullptr || !matches_portable_settings(filament, *preset))
                continue;
            const bool compatible = diameter && !diameter->empty() ?
                select_installed_nozzle(bundle, *preset, installed_nozzles, *diameter) != nullptr :
                compatible_with_destination_printer(bundle, *preset, extra_compatible_printers);
            if (!compatible)
                continue;
            if (match == 0)
                match = int(index + 1);
            if (filament.preset_name == target.preset_name) {
                match = int(index + 1);
                break;
            }
        }
        if (match == 0) {
            const auto pending = std::find_if(candidate.new_slots.begin(), candidate.new_slots.end(), [&](const NewPhysicalSlot &slot) {
                const Filament &target = *slot.filament;
                return (!diameter || slot.diameter == *diameter) && filament.preset_parameters == target.preset_parameters &&
                       filament.variant_parameters == target.variant_parameters && can_use(target, candidate.mapping[target.id - 1]);
            });
            if (pending != candidate.new_slots.end())
                match = candidate.mapping[pending->filament->id - 1];
        }
        if (match == 0) {
            if (diameter && ((diameter->empty() && has_inventory) ||
                !resolve_filament_preset(bundle, filament, extra_compatible_printers, installed_nozzles, *diameter, false)))
                return false;
            candidate.new_slots.push_back({&filament, diameter ? *diameter : std::string{}});
            match = int(physical_count + candidate.new_slots.size());
        }
        candidate.mapping[filament.id - 1] = match;
        return true;
    };

    if (!distinct_components.empty() && multi_nozzle_diameter_mode_enabled(bundle.project_config) &&
        supports_multi_nozzle_diameter_mode(bundle.printers.get_edited_preset().config)) {
        std::set<std::string> installed_diameters;
        for (const auto &nozzle : installed_nozzles)
            if (nozzle.installed && !nozzle.diameter.empty())
                installed_diameters.insert(nozzle.diameter);
        std::vector<std::string> diameters(installed_diameters.begin(), installed_diameters.end());
        diameters.emplace_back(); // Preserve a recipe whose components all leave the diameter unspecified.

        for (const auto &[id, _] : distinct_components) {
            if (plan.mapping[id - 1] != 0)
                continue;
            // Recipes sharing a component need the same diameter because each source ID maps to one slot.
            std::vector<int> group{id};
            std::set<int> visited{id};
            for (size_t index = 0; index < group.size(); ++index)
                for (int other : distinct_components.at(group[index]))
                    if (visited.insert(other).second)
                        group.push_back(other);
            std::sort(group.begin(), group.end());

            std::optional<PhysicalSlotPlan> best;
            for (const std::string &diameter : diameters) {
                PhysicalSlotPlan candidate = plan;
                const bool compatible = std::all_of(group.begin(), group.end(), [&](int component) {
                    return assign_physical_slot(candidate, *descriptors.at(component), &diameter);
                });
                if (compatible && (!best || candidate.new_slots.size() < best->new_slots.size()))
                    best = std::move(candidate);
            }
            if (!best)
                throw std::runtime_error(_u8L("The copied mixed filament has no common nozzle diameter in this project."));
            plan = std::move(*best);
        }
    }
    auto &[mapping, new_physical] = plan;
    for (const auto &[id, filament] : descriptors)
        if (!filament->is_mixed && mapping[id - 1] == 0)
            assign_physical_slot(plan, *filament, nullptr);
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

    std::vector<ResolvedFilament> new_presets;
    for (const auto &[filament, diameter] : new_physical) {
        auto preset = resolve_filament_preset(bundle, *filament, extra_compatible_printers, installed_nozzles, diameter, true);
        if (!preset) {
            if (has_inventory)
                throw std::runtime_error(_u8L("No installed nozzle can print the copied filament."));
            throw std::runtime_error(_u8L("The copied filament has no matching material preset or portable settings."));
        }
        new_presets.push_back(std::move(*preset));
    }
    bundle.insert_project_filament_slots(physical_count, new_physical.size());
    for (size_t index = 0; index < new_physical.size(); ++index) {
        const size_t slot = physical_count + index;
        bundle.filament_presets[slot] = std::move(new_presets[index].preset_name);
        write_slot_colors(bundle, slot, *new_physical[index].filament);
        if (new_presets[index].nozzle != nullptr)
            write_slot_nozzle(bundle, slot, *new_presets[index].nozzle);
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

void remap_snapshot_filaments(Model& model, const std::vector<int>& slots, const std::vector<int>& assignments, size_t new_count)
{
    if (!slots.empty())
        apply_filament_map(model, assignments, int(new_count), &slots);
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
