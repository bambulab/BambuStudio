#include "Print.hpp"
#include "ToolOrdering.hpp"
#include "Layer.hpp"
#include "ClipperUtils.hpp"
#include "ParameterUtils.hpp"
#include "GCode/ToolOrderUtils.hpp"
#include "FilamentGroupUtils.hpp"
#include "I18N.hpp"
#include "Preset.hpp"
#include "PresetBundle.hpp"
#include "MultiNozzleUtils.hpp"
#include "FilamentMixer.hpp"
#include "LocalesUtils.hpp"
#include "SupportRecommendedParams.hpp"
#include "Utils.hpp"

#include <set>

// #define SLIC3R_DEBUG

// Make assert active if SLIC3R_DEBUG
#ifdef SLIC3R_DEBUG
    #define DEBUG
    #define _DEBUG
    #undef NDEBUG
#endif

#include <cassert>
#include <limits>
#include <algorithm>
#include <numeric>
#include <map>
#include <queue>
#include <unordered_map>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <chrono>
#include <iomanip>
#include <sstream>

#include <libslic3r.h>
#include <boost/filesystem.hpp>
#include <boost/dll/runtime_symbol_info.hpp>
#include "libslic3r/Log.hpp"

namespace Slic3r {

    //! macro used to mark string used at localization,
    //! return same string

#ifndef _L
#define _L(s) Slic3r::I18N::translate(s)
#endif

const static bool g_wipe_into_objects = false;
constexpr double similar_color_threshold_de2000 = 20.0;

SupportFilamentRanks make_support_filament_ranks(const Print &print, const PrintObject &object)
{
    SupportFilamentRanks ranks;
    const std::vector<std::string> &types = print.config().filament_type.values;
    ranks.own_filaments = object.object_extruders();
    // A pure TPU object keeps printing its support with TPU.
    const bool avoid_tpu = std::any_of(ranks.own_filaments.begin(), ranks.own_filaments.end(),
        [&types](unsigned int filament_id) { return filament_id < types.size() && ! is_tpu_filament_type(types[filament_id]); });
    ranks.base_penalty.assign(types.size(), 0);
    for (size_t filament_id = 0; filament_id < types.size(); ++ filament_id) {
        // Scope: only a filament the object does not print is penalized here; a multi-material object keeps
        // picking among its own filaments (and SupportMergePlan only drops TPU) as before.
        const bool own = std::find(ranks.own_filaments.begin(), ranks.own_filaments.end(), filament_id) != ranks.own_filaments.end();
        const bool unsuitable = ! own && std::any_of(ranks.own_filaments.begin(), ranks.own_filaments.end(), [&](unsigned int model) {
            return model < types.size() && unsuitable_as_support_base(types[filament_id], types[model]);
        });
        ranks.base_penalty[filament_id] = unsuitable ? 2 : int(avoid_tpu && is_tpu_filament_type(types[filament_id]));
    }
    return ranks;
}

// The nozzle of a 0-based filament can extrude a support layer or slab of this height.
static bool filament_can_print_height(const PrintConfig &config, unsigned int filament_id, coordf_t height)
{
    const double nozzle = nozzle_diameter_for_filament(config, filament_id + 1);
    return nozzle <= EPSILON || adaptive_layer_height_range(nozzle).contains(height);
}

// Same test as GCode::path_touches_bed(): the extrusion height reaches down to the bed.
static bool extrusion_touches_bed(const ExtrusionEntity &entity, coordf_t print_z)
{
    auto path_touches_bed = [print_z](const ExtrusionPath &path) { return print_z - path.height <= EPSILON; };
    if (const auto *path = dynamic_cast<const ExtrusionPath *>(&entity))
        return path_touches_bed(*path);
    if (const auto *multipath = dynamic_cast<const ExtrusionMultiPath *>(&entity))
        return std::any_of(multipath->paths.begin(), multipath->paths.end(), path_touches_bed);
    if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(&entity))
        return std::any_of(loop->paths.begin(), loop->paths.end(), path_touches_bed);
    if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection *>(&entity))
        return std::any_of(collection->entities.begin(), collection->entities.end(),
                           [print_z](const ExtrusionEntity *child) { return child != nullptr && extrusion_touches_bed(*child, print_z); });
    return false;
}

static std::set<int>get_filament_by_type(const std::vector<unsigned int>& used_filaments, const PrintConfig* print_config, const std::string& type)
{
    std::set<int> target_filaments;
    for (unsigned int filament_id : used_filaments) {
        std::string filament_type = print_config->filament_type.get_at(filament_id);
        if (filament_type == type)
            target_filaments.insert(filament_id);
    }
    return target_filaments;
}


// Returns true in case that extruder a comes before b (b does not have to be present). False otherwise.
bool LayerTools::is_extruder_order(unsigned int a, unsigned int b) const
{
    if (a == b)
        return false;

    for (auto extruder : extruders) {
        if (extruder == a)
            return true;
        if (extruder == b)
            return false;
    }

    return false;
}

bool check_filament_printable_after_group(const std::vector<unsigned int> &used_filaments, const std::vector<int> &filament_maps, std::unordered_map<int, std::vector<std::string>>& filament_variants, std::vector<FilamentUsageType>& used_type,const PrintConfig *print_config)
{
    // TODO(shancang): Generic filament of XP printers
    auto diameters = print_config->nozzle_diameter;
    std::unordered_map<std::string, int> nozzle_fils;
    for (unsigned int filament_id : used_filaments) {
        int extruder_idx = filament_maps[filament_id];
        int printable_status = print_config->filament_printable.get_at(filament_id);
        if (!(printable_status >> extruder_idx & 1)) {
            std::string extruder_name = extruder_idx == 0 ? _L("left") : _L("right");
            std::string error_msg     = _L("Grouping error: filament") + std::to_string(filament_id + 1) + _L(" can not be placed in the ") + extruder_name + _L(" nozzle");
            throw Slic3r::RuntimeError(error_msg);
        }

        if (diameters.size() < 2)
            continue;

        std::string extruder_variant = print_config->option<ConfigOptionStrings>("printer_extruder_variant")->values.at(extruder_idx);
        std::unordered_set<std::string> filament_variants_set(filament_variants[filament_id].begin(), filament_variants[filament_id].end());
        if (filament_variants_set.count(extruder_variant) == 0){
            NozzleVolumeType variant_name = convert_to_nvt_type(extruder_variant);
            auto             volume_names = ConfigOptionEnum<NozzleVolumeType>::get_enum_names();
            std::string      volume       = volume_names.at(variant_name);
            std::string error_msg = _L("Filament Grouping Error: Filament ") + std::to_string(filament_id + 1) + _L(" is not supported by the ") + _L(volume) +
                                    _L(" nozzle. ") + _L("Please change the nozzle type or reassign the filament and try again.");

            throw Slic3r::RuntimeError(error_msg);
        }

        nozzle_fils[extruder_variant]++;
    }
    return true;
}

// Return a zero based extruder from the region, or extruder_override if overriden.
unsigned int LayerTools::wall_filament(const PrintRegion &region) const
{
	assert(region.config().wall_filament.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().wall_filament.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

unsigned int LayerTools::sparse_infill_filament(const PrintRegion &region) const
{
	assert(region.config().sparse_infill_filament.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().sparse_infill_filament.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

unsigned int LayerTools::solid_infill_filament(const PrintRegion &region) const
{
	assert(region.config().solid_infill_filament.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().solid_infill_filament.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

// Returns a zero based extruder this eec should be printed with, according to PrintRegion config or extruder_override if overriden.
unsigned int LayerTools::extruder(const ExtrusionEntityCollection &extrusions, const PrintRegion &region) const
{
	unsigned int result = this->filament_slot(extrusions, region);
	result = (result == 0) ? 0 : result - 1;
	return resolve_mixed(result);
}

unsigned int LayerTools::filament_slot(const ExtrusionEntityCollection &extrusions, const PrintRegion &region) const
{
	assert(region.config().wall_filament.value >= 0);
	assert(region.config().sparse_infill_filament.value >= 0);
	assert(region.config().solid_infill_filament.value >= 0);
    // use separate filament for different features only if the potion was open
    return this->extruder_override == 0 ? filament_slot_by_role(extrusions, region.config()) : this->extruder_override;
}

unsigned int LayerTools::filament_slot_by_role(const ExtrusionEntityCollection &extrusions, const PrintRegionConfig &config)
{
	// 1 based extruder ID.
    unsigned int extruder = 0;
    ExtrusionRole extrusions_role = extrusions.role();
    if (is_perimeter(extrusions_role)) {
        extruder = config.wall_filament.value;
    } else if (is_solid_infill(extrusions_role)) {
        extruder = config.solid_infill_filament.value;
    } else if (is_infill(extrusions_role)) {
        extruder = config.sparse_infill_filament.value;
    } else if (extrusions_role == ExtrusionRole::erMixed) {
        //this set of extrusions contain multi roles, follow a Priority to decide which to use
        int curr_priority = 0;
        for (const ExtrusionEntity *ee : extrusions.entities)
            if (ee->role() == ExtrusionRole::erTopSolidInfill) {
                if (curr_priority < 100) { // top surface 1st priority
                    extruder      = config.solid_infill_filament.value;
                    curr_priority = 100;
                }
            } else if (is_perimeter(ee->role())) {
                if (curr_priority < 90) { // perimeter 2st priority
                    extruder      = config.wall_filament.value;
                    curr_priority = 90;
                }
            } else if (is_solid_infill(ee->role())) {
                if (curr_priority < 70) { // solid infill 4st priority
                    extruder      = config.solid_infill_filament.value;
                    curr_priority = 70;
                }
            } else if (is_infill(ee->role())) {
                if (curr_priority < 60) { // infill 5st priority
                    extruder      = config.sparse_infill_filament.value;
                    curr_priority = 60;
                }
            }
        if (curr_priority == 0) // default
            extruder = config.wall_filament.value;
    }else
        extruder = config.wall_filament.value;
	return extruder;
}

// Layer height the tower gaps are measured against. A multi-diameter plate printing with a single diameter is
// sliced at that nozzle's layer heights, which may be above or below the authored ones. Its variable layer height
// profile and height ranges reach up to the nozzle's maximum, which bounds every layer it slices. Any other plate
// keeps the authored height.
static double object_max_layer_height(const PrintObject &object)
{
    return object.print()->single_diameter_layering_nozzle() > EPSILON ?
        object.slicing_parameters().max_layer_height : object.config().layer_height.value;
}

static double calc_max_layer_height(const PrintConfig &config, double max_object_layer_height)
{
    double max_layer_height = std::numeric_limits<double>::max();
    for (size_t i = 0; i < config.nozzle_diameter.values.size(); ++ i) {
        double mlh = config.max_layer_height.values[i];
        if (mlh == 0.)
            mlh = 0.75 * config.nozzle_diameter.values[i];
        max_layer_height = std::min(max_layer_height, mlh);
    }
    // The Prusa3D Fast (0.35mm layer height) print profile sets a higher layer height than what is normally allowed
    // by the nozzle. This is a hack and it works by increasing extrusion width. See GH #3919.
    return std::max(max_layer_height, max_object_layer_height);
}

//calculate the flush weight (first value) and filament change count(second value)
static FilamentChangeStats calc_filament_change_info_by_toolorder(const PrintConfig& config, const MultiNozzleUtils::LayeredNozzleGroupResult& group_result, const std::vector<FlushMatrix>& flush_matrix, const std::vector<std::vector<unsigned int>>& layer_sequences)
{
    FilamentChangeStats ret;
    std::unordered_map<int, int> flush_volume_per_filament;

    MultiNozzleUtils::NozzleStatusRecorder recorder;
    int total_filament_change_count = 0;
    int total_flush_filament_change_count = 0;
    float total_filament_flush_weight = 0;

    int old_filament_id = -1;
    for(size_t layer_idx = 0; layer_idx< layer_sequences.size(); ++layer_idx){
        const auto& ls = layer_sequences[layer_idx];
        for (const auto& filament : ls) {
            auto nozzle = group_result.get_nozzle_for_filament(filament, layer_idx);
            if (!nozzle)
                continue;

            int new_extruder_id = nozzle->extruder_id;
            int new_nozzle_id_in_extruder = nozzle->group_id;
            int new_filament_id_in_nozzle = filament;
            int old_filament_id_in_nozzle = recorder.get_filament_in_nozzle(new_nozzle_id_in_extruder);

            bool filament_in_nozzle_change = old_filament_id_in_nozzle != -1 && new_filament_id_in_nozzle != old_filament_id_in_nozzle;
            bool filament_change           = old_filament_id != -1 && old_filament_id != new_filament_id_in_nozzle;

            if (filament_in_nozzle_change) {
                total_flush_filament_change_count++;
                int flush_volume = flush_matrix[new_extruder_id][old_filament_id_in_nozzle][new_filament_id_in_nozzle];
                flush_volume_per_filament[filament] += flush_volume;
            }
            if (filament_change)
                total_filament_change_count++;
            old_filament_id = new_filament_id_in_nozzle;
            recorder.set_nozzle_status(new_nozzle_id_in_extruder, new_filament_id_in_nozzle, new_extruder_id);
        }
    }

    for (auto& fv : flush_volume_per_filament) {
        float weight = config.filament_density.get_at(fv.first) * 0.001 * fv.second;
        total_filament_flush_weight += weight;
    }

    ret.filament_change_count = total_filament_change_count;
    ret.flush_filament_change_count = total_flush_filament_change_count;
    ret.filament_flush_weight = (int)total_filament_flush_weight;

    return ret;
}

void ToolOrdering::handle_dontcare_extruder(const std::vector<unsigned int>& tool_order_layer0)
{
    if(m_layer_tools.empty())
        return;

    // Reorder the extruders of first layer
    {
        LayerTools& lt = m_layer_tools[0];
        std::vector<unsigned int> layer0_extruders = lt.extruders;
        lt.extruders.clear();
        for (unsigned int extruder_id : tool_order_layer0) {
            auto iter = std::find(layer0_extruders.begin(), layer0_extruders.end(), extruder_id);
            if (iter != layer0_extruders.end()) {
                lt.extruders.push_back(extruder_id);
                *iter = (unsigned int)-1;
            }
        }

        bool had_dontcare = false;
        for (unsigned int extruder_id : layer0_extruders) {
            if (extruder_id == 0) {
                // Something is printed here, but its filament was left unspecified.
                had_dontcare = true;
                continue;
            }

            if (extruder_id != (unsigned int)-1)
                lt.extruders.push_back(extruder_id);
        }

        // A printed first layer whose filaments were all "don't care" still needs one concrete tool.
        // A layer with no extrusion at all must stay empty: its slices can still name a wall filament
        // (adaptive merging emits that band later, and the largest nozzle wins the slice test), and
        // writing that filament in here makes first_extruder() a tool the object never loaded.
        if (lt.extruders.empty() && had_dontcare && !tool_order_layer0.empty())
            lt.extruders.push_back(tool_order_layer0[0]);
    }

    int last_extruder_id = 0;
    // BBS: fist layer may be empty or only has defult extrude id
    if (m_layer_tools[0].extruders.empty()) {
        // search for first extrude filament id
        for (size_t layer_id = 1; layer_id < m_layer_tools.size(); layer_id++) {
            for (auto const &extrude : m_layer_tools[layer_id].extruders) {
                if (extrude != 0) {
                    last_extruder_id = extrude;
                    break;
                }
            }

            if (last_extruder_id != 0)
                break;
        }
    } else {
        //use first layer last extruder
        last_extruder_id = m_layer_tools[0].extruders.back();
    }
    for (int i = 1; i < m_layer_tools.size(); i++) {
        LayerTools& lt = m_layer_tools[i];

        if (lt.extruders.empty())
            continue;
        if (lt.extruders.size() == 1 && lt.extruders.front() == 0)
            lt.extruders.front() = last_extruder_id;
        else {
            if (lt.extruders.front() == 0)
                // Pop the "don't care" extruder, the "don't care" region will be merged with the next one.
                lt.extruders.erase(lt.extruders.begin());
            // Reorder the extruders to start with the last one.
            for (size_t i = 1; i < lt.extruders.size(); ++i)
                if (lt.extruders[i] == last_extruder_id) {
                    // Move the last extruder to the front.
                    memmove(lt.extruders.data() + 1, lt.extruders.data(), i * sizeof(unsigned int));
                    lt.extruders.front() = last_extruder_id;
                    break;
                }
        }
        last_extruder_id = lt.extruders.back();
    }

    // Reindex the extruders, so they are zero based, not 1 based.
    for (LayerTools& lt : m_layer_tools){
        for (unsigned int& extruder_id : lt.extruders) {
            assert(extruder_id > 0);
            --extruder_id;
        }
    }
}

void ToolOrdering::handle_dontcare_extruder(unsigned int last_extruder_id)
{
    if(m_layer_tools.empty())
        return;
    if(last_extruder_id == (unsigned int)-1){
        // The initial print extruder has not been decided yet.
        // Initialize the last_extruder_id with the first non-zero extruder id used for the print.
        last_extruder_id = 0;
        for (size_t i = 0; i < m_layer_tools.size() && last_extruder_id == 0; ++ i) {
            const LayerTools &lt = m_layer_tools[i];
            for (unsigned int extruder_id : lt.extruders)
                if (extruder_id > 0) {
                    last_extruder_id = extruder_id;
                    break;
                }
        }
        if (last_extruder_id == 0)
            // Nothing to extrude.
            return;
    }else{
        // 1 based idx
        ++ last_extruder_id;
    }

    for (LayerTools &lt : m_layer_tools) {
        if (lt.extruders.empty())
            continue;
        if (lt.extruders.size() == 1 && lt.extruders.front() == 0)
            lt.extruders.front() = last_extruder_id;
        else {
            if (lt.extruders.front() == 0)
                // Pop the "don't care" extruder, the "don't care" region will be merged with the next one.
                lt.extruders.erase(lt.extruders.begin());
            // Reorder the extruders to start with the last one.
            for (size_t i = 1; i < lt.extruders.size(); ++ i)
                if (lt.extruders[i] == last_extruder_id) {
                    // Move the last extruder to the front.
                    memmove(lt.extruders.data() + 1, lt.extruders.data(), i * sizeof(unsigned int));
                    lt.extruders.front() = last_extruder_id;
                    break;
                }

            // On first layer with wipe tower, prefer a soluble extruder
            // at the beginning, so it is not wiped on the first layer.
            if (lt == m_layer_tools[0] && m_print_config_ptr && m_print_config_ptr->enable_prime_tower) {
                for (size_t i = 0; i<lt.extruders.size(); ++i)
                    if (m_print_config_ptr->filament_soluble.get_at(lt.extruders[i]-1)) { // 1-based...
                        std::swap(lt.extruders[i], lt.extruders.front());
                        break;
                    }
            }
        }
        last_extruder_id = lt.extruders.back();
    }

    // Reindex the extruders, so they are zero based, not 1 based.
    for (LayerTools &lt : m_layer_tools){
        for (unsigned int &extruder_id : lt.extruders) {
            assert(extruder_id > 0);
            -- extruder_id;
        }
    }
}

void ToolOrdering::sort_and_build_data(const Print& print, unsigned int first_extruder, bool prime_multi_material)
{
    // if first extruder is -1, we can decide the first layer tool order before doing reorder function
    // so we shouldn't reorder first layer in reorder function
    bool reorder_first_layer = (first_extruder != (unsigned int)(-1));
    this->resolve_mixed_filaments(print.config());
    reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
    this->enforce_mixed_component_order();
    m_sorted = true;

    double max_layer_height = 0.;
    double object_bottom_z = 0.;
    for (const auto& object : print.objects()) {
        for (const Layer* layer : object->layers()) {
            if (layer->has_extrusions()) {
                object_bottom_z = layer->print_z - layer->height;
                break;
            }
        }
        max_layer_height = std::max(max_layer_height, object_max_layer_height(*object));
    }

    max_layer_height = calc_max_layer_height(print.config(), max_layer_height);

    this->collect_extruder_statistics(prime_multi_material);

    this->fill_wipe_tower_partitions(print.config(), object_bottom_z, max_layer_height);

    this->calc_most_used_extruder(print.config());
}

void ToolOrdering::sort_and_build_data(const PrintObject& object , unsigned int first_extruder, bool prime_multi_material)
{
    // if first extruder is -1, we can decide the first layer tool order before doing reorder function
    // so we shouldn't reorder first layer in reorder function
    //bool reorder_first_layer = (first_extruder != (unsigned int)(-1));
    bool reorder_first_layer = false; // when by object , the first layer of each object should use the best order, regard less of the filament change for better bed contect
    this->resolve_mixed_filaments(object.print()->config());
    reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
    this->enforce_mixed_component_order();
    m_sorted = true;

    double max_layer_height = calc_max_layer_height(object.print()->config(), object_max_layer_height(object));

    this->collect_extruder_statistics(prime_multi_material);

    this->fill_wipe_tower_partitions(object.print()->config(), object.layers().front()->print_z - object.layers().front()->height, max_layer_height);

    this->calc_most_used_extruder(object.print()->config());
}


// For the use case when each object is printed separately
// (print->config().print_sequence == PrintSequence::ByObject is true).
ToolOrdering::ToolOrdering(const PrintObject &object, unsigned int first_extruder, bool prime_multi_material)
{
    m_print_object_ptr = &object;
    m_print = const_cast<Print*>(object.print());
    if (object.layers().empty())
        return;

    // Initialize the print layers for just a single object.
    {
        // construct layer tools by z height
        std::vector<coordf_t> zs;
        zs.reserve(zs.size() + object.layers().size() + object.support_layers().size());
        for (auto layer : object.layers())
            zs.emplace_back(layer->print_z);
        for (auto layer : object.support_layers())
            zs.emplace_back(layer->print_z);
        this->initialize_layers(zs);
    }

    // Collect extruders reuqired to print the layers. Add dontcare extruders
    this->collect_extruders(object, std::vector<std::pair<double, unsigned int>>());
    this->add_support_fallback_filaments();

    // BBS
    // Reorder the extruders to minimize tool switches.
    const ConfigOptionInts *first_layer_print_sequence_op = object.print()->full_print_config().option<ConfigOptionInts>("first_layer_print_sequence");
    if (first_extruder == (unsigned int) -1 || (first_layer_print_sequence_op && first_layer_print_sequence_op->size()>1))
        this->handle_dontcare_extruder(generate_first_layer_tool_order(object));
    else
        this->handle_dontcare_extruder(first_extruder);

    this->collect_extruder_statistics(prime_multi_material);

    double max_layer_height = calc_max_layer_height(object.print()->config(), object_max_layer_height(object));

    this->mark_skirt_layers(object.print()->config(), max_layer_height);
}

// For the use case when all objects are printed at once.
// (print->config().print_sequence == PrintSequence::ByObject is false).
ToolOrdering::ToolOrdering(const Print &print, unsigned int first_extruder, bool prime_multi_material)
{
    m_print = const_cast<Print *>(&print);  // for update the context of print
    m_print_config_ptr = &print.config();

    // Initialize the print layers for all objects and all layers.
    coordf_t max_layer_height = 0.;
    {
        std::vector<coordf_t> zs;
        for (auto object : print.objects()) {
            zs.reserve(zs.size() + object->layers().size() + object->support_layers().size());
            for (auto layer : object->layers())
                zs.emplace_back(layer->print_z);
            for (auto layer : object->support_layers())
                zs.emplace_back(layer->print_z);

            max_layer_height = std::max(max_layer_height, object_max_layer_height(*object));
        }
        this->initialize_layers(zs);
    }
    max_layer_height = calc_max_layer_height(print.config(), max_layer_height);

	// Use the extruder switches from Model::custom_gcode_per_print_z to override the extruder to print the object.
	// Do it only if all the objects were configured to be printed with a single extruder.
	std::vector<std::pair<double, unsigned int>> per_layer_extruder_switches;

    // BBS
	if (auto num_filaments = unsigned(print.config().filament_diameter.size());
		num_filaments > 1 && print.object_extruders().size() == 1 && // the current Print's configuration is CustomGCode::MultiAsSingle
        //BBS: replace model custom gcode with current plate custom gcode
        print.model().get_curr_plate_custom_gcodes().mode == CustomGCode::MultiAsSingle) {
		// Printing a single extruder platter on a printer with more than 1 extruder (or single-extruder multi-material).
		// There may be custom per-layer tool changes available at the model.
        per_layer_extruder_switches = custom_tool_changes(print.model().get_curr_plate_custom_gcodes(), num_filaments);
	}

    // Collect extruders reuqired to print the layers.
    for (auto object : print.objects())
        this->collect_extruders(*object, per_layer_extruder_switches);
    this->add_support_fallback_filaments();

    // Reorder the extruders to minimize tool switches.
    std::vector<unsigned int> first_layer_tool_order;
    if (first_extruder == (unsigned int)-1) {
        first_layer_tool_order = generate_first_layer_tool_order(print);
    }

    if(!first_layer_tool_order.empty())
        this->handle_dontcare_extruder(first_layer_tool_order);
    else
        this->handle_dontcare_extruder(first_extruder);

    this->collect_extruder_statistics(prime_multi_material);

    this->mark_skirt_layers(print.config(), max_layer_height);
}

// BBS
std::vector<unsigned int> ToolOrdering::generate_first_layer_tool_order(const Print& print)
{
    std::vector<unsigned int> tool_order;
    int initial_extruder_id = -1;
    std::map<int, double> min_areas_per_extruder;

    // This global heuristic spans all objects, so use the largest configured nozzle conservatively.
    if (print.config().nozzle_diameter.values.empty())
        return tool_order;
    const double reference_nozzle = *std::max_element(print.config().nozzle_diameter.values.begin(),
                                                      print.config().nozzle_diameter.values.end());
    const double first_layer_line_width = Flow::extrusion_width_for_nozzle(
        print.config().initial_layer_line_width,
        float(primary_nozzle_diameter(print.full_print_config())),
        float(reference_nozzle),
        multi_nozzle_diameter_mode_enabled(print.full_print_config()));

    for (auto object : print.objects()) {
        const Layer* target_layer = nullptr;
        for(auto layer : object->layers()){
            for(auto layerm : layer->regions()){
                for(auto& expoly : layerm->raw_slices){
                    if (!offset_ex(expoly, -0.2 * scale_(first_layer_line_width)).empty()) {
                        target_layer = layer;
                        break;
                    }
                }
                if(target_layer)
                    break;
            }
            if(target_layer)
                break;
        }

        if(!target_layer)
            return tool_order;

        for (auto layerm : target_layer->regions()) {
            int extruder_id = layerm->region().config().option("wall_filament")->getInt();

            for (auto expoly : layerm->raw_slices) {
                if (offset_ex(expoly, -0.2 * scale_(first_layer_line_width)).empty())
                    continue;

                double contour_area = expoly.contour.area();
                auto iter = min_areas_per_extruder.find(extruder_id);
                if (iter == min_areas_per_extruder.end()) {
                    min_areas_per_extruder.insert({ extruder_id, contour_area });
                }
                else {
                    if (contour_area < min_areas_per_extruder.at(extruder_id)) {
                        min_areas_per_extruder[extruder_id] = contour_area;
                    }
                }
            }
        }
    }

    double max_minimal_area = 0.;
    for (auto ape : min_areas_per_extruder) {
        auto iter = tool_order.begin();
        for (; iter != tool_order.end(); iter++) {
            if (min_areas_per_extruder.at(*iter) < min_areas_per_extruder.at(ape.first))
                break;
        }

        tool_order.insert(iter, ape.first);
    }

    const ConfigOptionInts* first_layer_print_sequence_op = print.full_print_config().option<ConfigOptionInts>("first_layer_print_sequence");
    if (first_layer_print_sequence_op) {
        const std::vector<int>& print_sequence_1st = first_layer_print_sequence_op->values;
        if (print_sequence_1st.size() >= tool_order.size()) {
            std::sort(tool_order.begin(), tool_order.end(), [&print_sequence_1st](int lh, int rh) {
                auto lh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), lh);
                auto rh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), rh);

                if (lh_it == print_sequence_1st.end() || rh_it == print_sequence_1st.end())
                    return false;

                return lh_it < rh_it;
            });
        }
    }

    return tool_order;
}

std::vector<unsigned int> ToolOrdering::generate_first_layer_tool_order(const PrintObject& object)
{
    std::vector<unsigned int> tool_order;
    int initial_extruder_id = -1;
    std::map<int, double> min_areas_per_extruder;
    const Layer* target_layer = nullptr;
    for(auto layer : object.layers()){
        for(auto layerm : layer->regions()){
            const unsigned int wall_filament = layerm->region().config().wall_filament.value;
            const double object_line_width = Flow::extrusion_width_for_nozzle(
                object.config().line_width,
                float(primary_nozzle_diameter(object.print()->full_print_config())),
                nozzle_diameter_for_filament(object.print()->config(), wall_filament),
                multi_nozzle_diameter_mode_enabled(object.print()->full_print_config()));
            for(auto& expoly : layerm->raw_slices){
                if (!offset_ex(expoly, -0.2 * scale_(object_line_width)).empty()) {
                    target_layer = layer;
                    break;
                }
            }
            if(target_layer)
                break;
        }
        if(target_layer)
            break;
    }

    if(!target_layer)
        return tool_order;

    for (auto layerm : target_layer->regions()) {
        int extruder_id = layerm->region().config().option("wall_filament")->getInt();
        const double object_line_width = Flow::extrusion_width_for_nozzle(
            object.config().line_width,
            float(primary_nozzle_diameter(object.print()->full_print_config())),
            nozzle_diameter_for_filament(object.print()->config(), (unsigned int) extruder_id),
            multi_nozzle_diameter_mode_enabled(object.print()->full_print_config()));
        for (auto expoly : layerm->raw_slices) {
            if (offset_ex(expoly, -0.2 * scale_(object_line_width)).empty())
                continue;

            double contour_area = expoly.contour.area();
            auto iter = min_areas_per_extruder.find(extruder_id);
            if (iter == min_areas_per_extruder.end()) {
                min_areas_per_extruder.insert({ extruder_id, contour_area });
            }
            else {
                if (contour_area < min_areas_per_extruder.at(extruder_id)) {
                    min_areas_per_extruder[extruder_id] = contour_area;
                }
            }
        }
    }

    double max_minimal_area = 0.;
    for (auto ape : min_areas_per_extruder) {
        auto iter = tool_order.begin();
        for (; iter != tool_order.end(); iter++) {
            if (min_areas_per_extruder.at(*iter) < min_areas_per_extruder.at(ape.first))
                break;
        }

        tool_order.insert(iter, ape.first);
    }

    const ConfigOptionInts* first_layer_print_sequence_op = object.print()->full_print_config().option<ConfigOptionInts>("first_layer_print_sequence");
    if (first_layer_print_sequence_op) {
        const std::vector<int>& print_sequence_1st = first_layer_print_sequence_op->values;
        if (print_sequence_1st.size() >= tool_order.size()) {
            std::sort(tool_order.begin(), tool_order.end(), [&print_sequence_1st](int lh, int rh) {
                auto lh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), lh);
                auto rh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), rh);

                if (lh_it == print_sequence_1st.end() || rh_it == print_sequence_1st.end())
                    return false;

                return lh_it < rh_it;
            });
        }
    }

    return tool_order;
}

void ToolOrdering::initialize_layers(std::vector<coordf_t> &zs)
{
    sort_remove_duplicates(zs);
    // Merge numerically very close Z values.
    for (size_t i = 0; i < zs.size();) {
        // Find the last layer with roughly the same print_z.
        size_t j = i + 1;
        coordf_t zmax = zs[i] + EPSILON;
        for (; j < zs.size() && zs[j] <= zmax; ++ j) ;
        // Assign an average print_z to the set of layers with nearly equal print_z.
        m_layer_tools.emplace_back(LayerTools(0.5 * (zs[i] + zs[j-1])));
        i = j;
    }
}

// Resolves the requests of collect_extruders() once every object has added its filaments, so that a usable
// filament of another object on the layer is seen regardless of object order and no idle filament is added.
void ToolOrdering::add_support_fallback_filaments()
{
    for (const SupportFallbackRequest &request : m_support_fallback_requests) {
        LayerTools                 &layer_tools = m_layer_tools[request.layer_idx];
        const PrintObject          &object      = *request.object;
        const PrintConfig          &config      = object.print()->config();
        const SupportFilamentRanks &ranks       = object.support_filament_ranks;
        // Same restrictions as support_layer_filaments() applies when it re-ranks a "don't care" pick.
        const bool has_usable = std::any_of(layer_tools.extruders.begin(), layer_tools.extruders.end(),
            [&](unsigned int filament_1based) {
                if (filament_1based == 0)
                    return false;
                const unsigned int filament_id = filament_1based - 1;
                return ! config.filament_soluble.get_at(filament_id) && ! config.filament_is_support.get_at(filament_id) &&
                       filament_1based != request.fixed_interface && ! ranks.should_avoid(filament_id, request.is_interface) &&
                       filament_can_print_height(config, filament_id, request.height);
            });
        if (has_usable)
            continue;

        // 取能打此层高、分数最低的本对象耗材；主体可退而用 TPU，接触面只接受非 TPU。
        unsigned int best         = (unsigned int) -1;
        int          best_penalty = request.is_interface ? 1 : 2;
        for (unsigned int filament_id : ranks.own_filaments) {
            const int penalty = ranks.penalty(filament_id, request.is_interface);
            if (penalty < best_penalty && filament_can_print_height(config, filament_id, request.height)) {
                best         = filament_id;
                best_penalty = penalty;
            }
        }
        // collect_extruders() 已对各层排序去重，这里补入后需再做一次。
        if (best != (unsigned int) -1) {
            layer_tools.extruders.push_back(best + 1);
            sort_remove_duplicates(layer_tools.extruders);
        }
    }
    m_support_fallback_requests.clear();
}

// Collect extruders reuqired to print layers.
void ToolOrdering::collect_extruders(const PrintObject &object, const std::vector<std::pair<double, unsigned int>> &per_layer_extruder_switches)
{
    // Extruder overrides are ordered by print_z.
    std::vector<std::pair<double, unsigned int>>::const_iterator it_per_layer_extruder_override;
	it_per_layer_extruder_override = per_layer_extruder_switches.begin();
    unsigned int extruder_override = 0;

    // Pre-compute 1-based IDs of mixed filament slots for per-object tracking.
    // mixed_slots_1based covers ALL mixed slots (needed by calc_slot_lh for
    // accurate layer height when a slot skips layers). gradient_slots_1based
    // and per_part_slots_1based are subsets for gradient-specific logic.
    std::set<unsigned int> mixed_slots_1based;
    std::set<unsigned int> gradient_slots_1based;
    std::set<unsigned int> per_part_slots_1based;
    {
        const PrintConfig &cfg       = object.print()->config();
        const auto        &is_mixed  = cfg.filament_is_mixed.values;
        const auto        &grad_flags = cfg.filament_mixed_gradient.values;
        const auto        &per_part_flags = cfg.filament_mixed_gradient_per_part.values;
        const auto        &comp_strs = cfg.filament_mixed_components.values;
        for (size_t i = 0; i < is_mixed.size(); ++i) {
            if (!is_mixed[i])
                continue;
            auto comps = parse_mixed_components(i < comp_strs.size() ? comp_strs[i] : "");
            if (comps.size() < 2)
                continue;
            mixed_slots_1based.insert(static_cast<unsigned int>(i + 1));
            // Gradient/per-part are only defined for 2-component slots; keep their
            // tracking limited to them (mirrors the is_gradient guard at resolve time).
            if (comps.size() != 2)
                continue;
            if (i >= grad_flags.size() || !grad_flags[i])
                continue;
            gradient_slots_1based.insert(static_cast<unsigned int>(i + 1));
            if (i < per_part_flags.size() && per_part_flags[i])
                per_part_slots_1based.insert(static_cast<unsigned int>(i + 1));
        }
    }

    // BBS: collect first layer extruders of an object's wall, which will be used by brim generator
    int layerCount = 0;
    std::vector<int> firstLayerExtruders;
    firstLayerExtruders.clear();
    // The lowest of them, the one whose print_z the brim is printed at.
    int    brim_filament = 0;
    double brim_print_z  = 0.;
    // A merged first band may reach the bed while being emitted above the physical first print layer.
    // Only filaments actually emitted on the first print layer may schedule a brim-layer tower visit.
    std::vector<unsigned int> bed_contact_extruders;

    // Only adaptive merging moves bed contact above the physical first layer; without it the first layer stays
    // the only bed contact. Above max_contact_z no path can reach the bed: a first band is at most 1.0 x nozzle
    // tall, thick bridges sqrt(bridge_flow) x nozzle and support bottom interfaces bridge_flow x nozzle.
    coordf_t max_contact_z = -1.;
    if (object.print()->uses_multiple_nozzle_diameters()) {
        const PrintConfig &print_config = object.print()->config();
        double max_nozzle = 0.;
        for (size_t filament = 0; filament < print_config.filament_diameter.values.size(); ++filament)
            max_nozzle = std::max(max_nozzle, double(nozzle_diameter_for_filament(print_config, unsigned(filament + 1))));
        double max_bridge_flow = 1.;
        for (size_t region_id = 0; region_id < object.num_printing_regions(); ++region_id)
            max_bridge_flow = std::max(max_bridge_flow, object.printing_region(region_id).config().bridge_flow.value);
        max_contact_z = max_nozzle * max_bridge_flow + EPSILON;
    }

    // Collect the object extruders.
    for (auto layer : object.layers()) {
        LayerTools &layer_tools = this->tools_for_layer(layer->print_z);
        const size_t layer_idx = static_cast<size_t>(&layer_tools - m_layer_tools.data());
        const bool may_touch_bed = layer->print_z <= max_contact_z;
        auto record_mixed_height = [&](unsigned int filament_1based, const LayerRegion &region) {
            if (!mixed_slots_1based.count(filament_1based))
                return;
            double height = layer->height;
            for (const AdaptiveMergePatch &patch : region.adaptive_merge_patches)
                if (patch.group_top && !patch.area().empty())
                    height = std::max(height, patch.merged_height);
            if (height <= 0.)
                return;
            double &stored = m_mixed_layer_heights[filament_1based - 1][layer_idx];
            stored = std::max(stored, height);
        };

        // Adaptive merging leaves the swallowed grid layers in object.layers(), but moves all
        // of their extrusion to the group top. Treating those empty layers as real gaps resets
        // gradient runs and makes the mixed sublayer height fall back to one grid step.
        if (layer->has_extrusions())
            m_object_all_layer_indices[&object].push_back(
                static_cast<size_t>(&layer_tools - m_layer_tools.data()));

        // Override extruder with the next
    	for (; it_per_layer_extruder_override != per_layer_extruder_switches.end() && it_per_layer_extruder_override->first < layer->print_z + EPSILON; ++ it_per_layer_extruder_override)
    		extruder_override = (int)it_per_layer_extruder_override->second;

        // Store the current extruder override (set to zero if no overriden), so that layer_tools.wiping_extrusions().is_overridable_and_mark() will use it.
        layer_tools.extruder_override = extruder_override;

        // Snapshot extruders before this object's regions to track new additions.
        const size_t ext_snapshot = layer_tools.extruders.size();

        // What extruders are required to print this object layer?
        for (const LayerRegion *layerm : layer->regions()) {
            const PrintRegion &region = layerm->region();
            const bool starts_at_object_base = std::any_of(
                layerm->adaptive_merge_patches.begin(), layerm->adaptive_merge_patches.end(),
                [](const AdaptiveMergePatch &patch) {
                    return patch.group_top && patch.bottom_idx == 0;
                });

            if (! layerm->perimeters.entities.empty()) {
                bool something_nonoverriddable = true;

                if (m_print_config_ptr) { // in this case print->config().print_sequence != PrintSequence::ByObject (see ToolOrdering constructors)
                    something_nonoverriddable = false;
                    for (const auto& eec : layerm->perimeters.entities) // let's check if there are nonoverriddable entities
                        if (!layer_tools.wiping_extrusions().is_overriddable_and_mark(dynamic_cast<const ExtrusionEntityCollection&>(*eec), *m_print_config_ptr, object, region))
                            something_nonoverriddable = true;
                }else{
                    something_nonoverriddable = false;
                    for (const auto &eec : layerm->perimeters.entities) // let's check if there are nonoverriddable entities
                        if (!layer_tools.wiping_extrusions().is_obj_overriddable_and_mark(dynamic_cast<const ExtrusionEntityCollection &>(*eec), object))
                            something_nonoverriddable = true;
                }

                if (something_nonoverriddable){
                    const unsigned int wall_filament =
                        (extruder_override == 0) ? region.config().wall_filament.value : extruder_override;
                    layer_tools.extruders.emplace_back(wall_filament);
                    record_mixed_height(wall_filament, *layerm);
                    if (may_touch_bed && wall_filament > 0 && extrusion_touches_bed(layerm->perimeters, layer->print_z))
                        m_bed_contact_filaments.emplace_back(layer->print_z, wall_filament);
                    if (layerCount == 0 || starts_at_object_base) {
                        firstLayerExtruders.emplace_back(wall_filament);
                        // Only a band starting on the bed is as tall as its print_z, e.g. not the first layer above a raft.
                        if (std::abs(object.layers().front()->bottom_z()) <= EPSILON &&
                            (brim_filament == 0 || layer->print_z < brim_print_z - EPSILON ||
                             (layer->print_z < brim_print_z + EPSILON && int(wall_filament) < brim_filament))) {
                            brim_filament = int(wall_filament);
                            brim_print_z  = layer->print_z;
                        }
                    }
                    if ((layerCount == 0 || starts_at_object_base) &&
                        ! object.layers().empty() &&
                        std::abs(object.layers().front()->bottom_z()) <= EPSILON &&
                        ! m_layer_tools.empty() &&
                        std::abs(layer->print_z - m_layer_tools.front().print_z) <= EPSILON)
                        bed_contact_extruders.emplace_back(wall_filament);
                }

                layer_tools.has_object = true;
            }

            bool something_nonoverriddable = false;
            // The filament every fill collection will actually be printed with, read back through the
            // very decision GCode::process_layer() makes. Classifying a collection by the role of its
            // first entity alone misses one that leads with a gap fill - neither solid nor sparse - and
            // leaves this region's filament unregistered for the whole layer. process_layer() finds no
            // registration either and falls back to the last tool of the layer, so the region comes out
            // in a filament it was never assigned, at the line width of the one it was. The walls of the
            // same region register that filament anyway on an ordinary layer, which is why this only
            // surfaces once adaptive merging has decimated them away and the fill stands there alone.
            std::vector<unsigned int> fill_slots;
            std::vector<unsigned int> bed_fill_slots;
            for (const ExtrusionEntity *ee : layerm->fills.entities) {
                // fill represents infill extrusions of a single island.
                const auto *fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                if (! fill->entities.empty()) {
                    fill_slots.emplace_back(layer_tools.filament_slot(*fill, region));
                    if (may_touch_bed && fill_slots.back() > 0 && extrusion_touches_bed(*fill, layer->print_z))
                        bed_fill_slots.emplace_back(fill_slots.back());
                }

                if (m_print_config_ptr) {
                    if (! layer_tools.wiping_extrusions().is_overriddable_and_mark(*fill, *m_print_config_ptr, object, region))
                        something_nonoverriddable = true;
                }else{
                    if (!layer_tools.wiping_extrusions().is_obj_overriddable_and_mark(*fill, object))
                        something_nonoverriddable = true;
                }
            }

            if (something_nonoverriddable) {
                for (unsigned int slot : fill_slots) {
                    layer_tools.extruders.emplace_back(slot);
                    record_mixed_height(slot, *layerm);
                }
                for (unsigned int slot : bed_fill_slots)
                    m_bed_contact_filaments.emplace_back(layer->print_z, slot);
            }
            if (! fill_slots.empty())
                layer_tools.has_object = true;
        }

        // Record mixed slot usage for this object at this layer.
        // All mixed slots are tracked (not just gradient) so that calc_slot_lh
        // can compute accurate layer heights even when a slot skips layers.
        if (!mixed_slots_1based.empty()) {
            std::set<unsigned int> seen;
            for (size_t ei = ext_snapshot; ei < layer_tools.extruders.size(); ++ei) {
                unsigned int ext_1based = layer_tools.extruders[ei];
                if (mixed_slots_1based.count(ext_1based) && seen.insert(ext_1based).second)
                    m_mixed_object_layers[ext_1based - 1][&object].push_back(layer_idx);
            }

            // A region swallowed by its own adaptive band emits nothing here, but its slot is still
            // printed through this step by the group top above. Record it so that a group top of another
            // nozzle landing on this layer is not mistaken for the slot being absent.
            // Marker copies also reach below a floor raised by an obstruction; the slab does not stand there.
            const size_t object_layer_idx = layer->id() - object.slicing_parameters().raft_layers();
            for (const LayerRegion *layerm : layer->regions()) {
                const bool swallowed = std::any_of(
                    layerm->adaptive_merge_patches.begin(), layerm->adaptive_merge_patches.end(),
                    [object_layer_idx](const AdaptiveMergePatch &patch) {
                        return !patch.group_top && !patch.area().empty() && object_layer_idx >= patch.bottom_idx;
                    });
                if (!swallowed)
                    continue;
                const PrintRegion       &region = layerm->region();
                const PrintRegionConfig &rcfg   = region.config();
                const unsigned int role_slots[3] = {
                    extruder_override != 0 ? extruder_override : (unsigned int)rcfg.wall_filament.value,
                    extruder_override != 0 ? extruder_override : (unsigned int)rcfg.sparse_infill_filament.value,
                    extruder_override != 0 ? extruder_override : (unsigned int)rcfg.solid_infill_filament.value,
                };
                const ObjectID vol_id = region.gradient_volume_id();
                for (unsigned int ext_1based : role_slots) {
                    if (!mixed_slots_1based.count(ext_1based))
                        continue;
                    m_mixed_swallowed_layers[ext_1based - 1][&object].insert(layer_idx);
                    if (vol_id.valid() && per_part_slots_1based.count(ext_1based))
                        m_gradient_volume_swallowed_layers[ext_1based - 1][{&object, vol_id}].insert(layer_idx);
                }
            }
        }

        // Per-part gradient: walk LayerRegions and record which (slot, ModelVolume) pairs
        // contributed to this layer. Only regions tagged by PrintApply.cpp's get_create_region
        // (i.e. gradient_volume_id().valid()) are considered, so this loop is a strict no-op
        // unless per_part_gradient is enabled for at least one slot AND the corresponding
        // ModelObject has >=2 model-part volumes using that slot. The per-object pass above is
        // unaffected — both runs the same layer's data through orthogonal containers.
        if (!per_part_slots_1based.empty()) {
            size_t layer_idx = static_cast<size_t>(&layer_tools - m_layer_tools.data());
            std::set<std::pair<unsigned int, ObjectID>> vol_seen;
            for (const LayerRegion *layerm : layer->regions()) {
                if (layerm->slices.empty())
                    continue;
                const PrintRegion &region = layerm->region();
                ObjectID vol_id = region.gradient_volume_id();
                if (! vol_id.valid())
                    continue;
                const PrintRegionConfig &rcfg = region.config();
                const unsigned int role_slots[3] = {
                    static_cast<unsigned int>(rcfg.wall_filament.value),
                    static_cast<unsigned int>(rcfg.sparse_infill_filament.value),
                    static_cast<unsigned int>(rcfg.solid_infill_filament.value),
                };
                for (unsigned int ext_1based : role_slots) {
                    if (ext_1based >= 1
                        && per_part_slots_1based.count(ext_1based)
                        && vol_seen.insert({ext_1based, vol_id}).second)
                        m_gradient_volume_layers[ext_1based - 1][{&object, vol_id}].push_back(layer_idx);
                }
            }
        }

        layerCount++;
    }

    sort_remove_duplicates(firstLayerExtruders);
    sort_remove_duplicates(bed_contact_extruders);
    if (! bed_contact_extruders.empty() && object.has_brim()) {
        const std::vector<unsigned int> adhesion_extruders{ bed_contact_extruders.front() };
        LayerTools &adhesion_layer = m_layer_tools.front();
        adhesion_layer.extruders.insert(
            adhesion_layer.extruders.end(), adhesion_extruders.begin(), adhesion_extruders.end());
        sort_remove_duplicates(adhesion_layer.extruders);
    }
    const_cast<PrintObject&>(object).object_first_layer_wall_extruders = firstLayerExtruders;
    const_cast<PrintObject&>(object).object_brim_filament = brim_filament;
    const_cast<PrintObject&>(object).object_brim_print_z  = brim_print_z;

    // Collect the support extruders.
    const_cast<PrintObject&>(object).support_filament_ranks = make_support_filament_ranks(*object.print(), object);
    const SupportFilamentRanks &ranks = object.support_filament_ranks;
    // 盘上有本对象该避开的耗材时，自动支撑才可能落到它上面，才需要登记补料。
    const std::vector<unsigned int> plate_filaments = object.print()->extruders();
    auto plate_has_worse = [&](bool interface_role) {
        return std::any_of(plate_filaments.begin(), plate_filaments.end(),
                           [&](unsigned int filament_id) { return ranks.should_avoid(filament_id, interface_role); });
    };
    const bool base_may_go_worse      = object.config().support_filament.value == 0 && plate_has_worse(false);
    const bool interface_may_go_worse = object.config().support_interface_filament.value == 0 && plate_has_worse(true);
    for (auto support_layer : object.support_layers()) {
        LayerTools   &layer_tools   = this->tools_for_layer(support_layer->print_z);
        ExtrusionRole role          = support_layer->support_fills.role();
        bool          has_support   = false;
        bool          has_interface = false;
        bool          support_touches_bed   = false;
        bool          interface_touches_bed = false;
        const bool    may_touch_bed         = support_layer->print_z <= max_contact_z;
        for (const ExtrusionEntity *ee : support_layer->support_fills.entities) {
            ExtrusionRole er = ee->role();
            if (er == erSupportMaterial || er == erSupportTransition) {
                has_support = true;
                support_touches_bed |= may_touch_bed && extrusion_touches_bed(*ee, support_layer->print_z);
            }
            if (er == erSupportMaterialInterface) {
                has_interface = true;
                interface_touches_bed |= may_touch_bed && extrusion_touches_bed(*ee, support_layer->print_z);
            }
            if (has_support && has_interface && ! may_touch_bed) break;
        }
        unsigned int extruder_support   = object.config().support_filament.value;
        unsigned int extruder_interface = object.config().support_interface_filament.value;
        // support_interface_not_for_body keeps the base off a filament the user dedicated to the interface.
        // BBS multi-diameter: the merge plan pins the interface to a filament the object prints in this slab,
        // which is not that. Keeping the base off it can leave the layer without another usable filament and
        // send the base to the min-flush pick below, which may choose any filament of the plate.
        bool         interface_not_for_body = object.config().support_interface_not_for_body &&
                                              object.config().support_interface_filament.value > 0;
        // BBS multi-diameter: this support layer is thicker than the object layers, so only the filament it was
        // planned for can extrude it. Report it as a fixed filament instead of the "don't care" placeholder,
        // otherwise the tool change and the wipe tower would not be planned for it.
        if (extruder_support == 0 && support_layer->planned_filament_id > 0)
            extruder_support = (unsigned int) support_layer->planned_filament_id;
        if (extruder_interface == 0 && support_layer->planned_interface_filament_id > 0)
            extruder_interface = (unsigned int) support_layer->planned_interface_filament_id;
        if (has_support) {
            auto has_reusable_layer_extruder = [&]() -> bool {
                for (unsigned int extruder_id : layer_tools.extruders) {
                    if (extruder_id == 0) continue;
                    if (interface_not_for_body && extruder_id == extruder_interface) continue;
                    if (object.print()->config().filament_soluble.get_at(extruder_id - 1)) continue;
                    return true;
                }
                return false;
            };
            if (extruder_support > 0 || extruder_interface == 0 || has_reusable_layer_extruder())
                layer_tools.extruders.push_back(extruder_support);
            else {
                auto all_extruders     = object.print()->extruders();
                auto get_next_extruder = [&](int current_extruder, const std::vector<unsigned int> &extruders) {
                    std::vector<float> flush_matrix(
                        cast<float>(get_flush_volumes_matrix(object.print()->config().flush_volumes_matrix.values, 0, object.print()->config().nozzle_diameter.values.size())));
                    const unsigned int number_of_extruders = (unsigned int) (sqrt(flush_matrix.size()) + EPSILON);
                    // Extract purging volumes for each extruder pair:
                    std::vector<std::vector<float>> wipe_volumes;
                    for (unsigned int i = 0; i < number_of_extruders; ++i)
                        wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));
                    int   next_extruder = current_extruder;
                    float min_flush     = std::numeric_limits<float>::max();
                    int   min_penalty   = std::numeric_limits<int>::max();
                    for (auto extruder_id : extruders) {
                        if (object.print()->config().filament_soluble.get_at(extruder_id) || extruder_id == current_extruder) continue;
                        // Prefer the best support base rank (suitable, then not TPU), then the least flush.
                        const int penalty = ranks.penalty(extruder_id, false);
                        if (penalty < min_penalty || (penalty == min_penalty && wipe_volumes[extruder_interface - 1][extruder_id] < min_flush)) {
                            next_extruder = extruder_id;
                            min_penalty   = penalty;
                            min_flush     = wipe_volumes[extruder_interface - 1][extruder_id];
                        }
                    }
                    return next_extruder;
                };
                layer_tools.extruders.push_back(get_next_extruder(interface_not_for_body ? extruder_interface - 1 : -1, all_extruders) + 1);
            }
            if (support_touches_bed && layer_tools.extruders.back() > 0)
                m_bed_contact_filaments.emplace_back(support_layer->print_z, layer_tools.extruders.back());
            // 本对象在此层可能无出料，先登记；所有对象收集完后，若该层仍无可用耗材再补本对象耗材。
            if (layer_tools.extruders.back() == 0 && base_may_go_worse)
                m_support_fallback_requests.push_back({ size_t(&layer_tools - m_layer_tools.data()), &object,
                    support_layer->base_slab_height > EPSILON ? support_layer->base_slab_height : support_layer->height, false,
                    extruder_interface });
        }
        if (has_interface) {
            layer_tools.extruders.push_back(extruder_interface);
            if (interface_touches_bed && extruder_interface > 0)
                m_bed_contact_filaments.emplace_back(support_layer->print_z, extruder_interface);
            // 自动接触面同理：盘上有本对象应避开的 TPU 时，延后确认该层有可用的非 TPU 耗材。
            if (extruder_interface == 0 && interface_may_go_worse)
                m_support_fallback_requests.push_back({ size_t(&layer_tools - m_layer_tools.data()), &object,
                    support_layer->interface_slab_height > EPSILON ? support_layer->interface_slab_height : support_layer->height, true, 0 });
        }
        if (has_support || has_interface) {
            layer_tools.has_support = true;
            layer_tools.wiping_extrusions().is_support_overriddable_and_mark(role, object);
        }
    }

    for (auto& layer : m_layer_tools) {
        // Sort and remove duplicates
        sort_remove_duplicates(layer.extruders);

        // make sure that there are some tools for each object layer (e.g. tall wiping object will result in empty extruders vector)
        if (layer.extruders.empty() && layer.has_object)
            layer.extruders.emplace_back(0); // 0="dontcare" extruder - it will be taken care of in reorder_extruders
    }
}


void ToolOrdering::fill_wipe_tower_partitions(const PrintConfig &config, coordf_t object_bottom_z, coordf_t max_layer_height)
{
    if (m_layer_tools.empty())
        return;

    // Count the minimum number of tool changes per layer.
    size_t last_extruder = size_t(-1);
    for (LayerTools &lt : m_layer_tools) {
        lt.wipe_tower_partitions = lt.extruders.size();
        if (! lt.extruders.empty()) {
            if (last_extruder == size_t(-1) || last_extruder == lt.extruders.front())
                // The first extruder on this layer is equal to the current one, no need to do an initial tool change.
                -- lt.wipe_tower_partitions;
            last_extruder = lt.extruders.back();
        }
    }

    // Propagate the wipe tower partitions down to support the upper partitions by the lower partitions.
    for (int i = int(m_layer_tools.size()) - 2; i >= 0; -- i)
        m_layer_tools[i].wipe_tower_partitions = std::max(m_layer_tools[i + 1].wipe_tower_partitions, m_layer_tools[i].wipe_tower_partitions);


    int wrapping_layer_nums = config.wrapping_detection_layers;
    for (size_t i = 0; i < wrapping_layer_nums; ++i) {
        if (i >= m_layer_tools.size())
            break;
        LayerTools &lt    = m_layer_tools[i];
        lt.has_wipe_tower = config.enable_wrapping_detection;
    }

    for (LayerTools &lt : m_layer_tools) {
        const bool tower_needed = config.timelapse_type == TimelapseType::tlSmooth || lt.wipe_tower_partitions > 0;
        // Below the object bottom sit raft layers and, with multi-diameter adaptive merging, empty grid layers
        // swallowed by the first band. They only carry the tower down to the bed when a tower is needed at all;
        // wipe_tower_partitions was propagated downwards above, so any tool change higher up reaches them.
        lt.has_wipe_tower |= (lt.has_object || lt.has_support || lt.print_z < object_bottom_z + EPSILON) && tower_needed;
    }

    // Test for a raft, insert additional wipe tower layer to fill in the raft separation gap.
    for (size_t i = 0; i + 1 < m_layer_tools.size(); ++ i) {
        const LayerTools &lt      = m_layer_tools[i];
        const LayerTools &lt_next = m_layer_tools[i + 1];
        if (lt.print_z < object_bottom_z + EPSILON && lt_next.print_z >= object_bottom_z + EPSILON) {
            // lt is the last raft layer. Find the 1st object layer.
            size_t j = i + 1;
            for (; j < m_layer_tools.size() && ! m_layer_tools[j].has_wipe_tower; ++ j);
            if (j < m_layer_tools.size()) {
                const LayerTools &lt_object = m_layer_tools[j];
                coordf_t gap = lt_object.print_z - lt.print_z;
                assert(gap > 0.f);
                if (gap > max_layer_height + EPSILON) {
                    // Insert one additional wipe tower layer between lh.print_z and lt_object.print_z.
                    LayerTools lt_new(0.5f * (lt.print_z + lt_object.print_z));
                    // Find the 1st layer above lt_new.
                    for (j = i + 1; j < m_layer_tools.size() && m_layer_tools[j].print_z < lt_new.print_z - EPSILON; ++ j);
                    if (std::abs(m_layer_tools[j].print_z - lt_new.print_z) < EPSILON) {
						m_layer_tools[j].has_wipe_tower = true;
					} else {
						LayerTools &lt_extra = *m_layer_tools.insert(m_layer_tools.begin() + j, lt_new);
                        //LayerTools &lt_prev  = m_layer_tools[j];
                        LayerTools &lt_next  = m_layer_tools[j + 1];
                        assert(! m_layer_tools[j - 1].extruders.empty() && ! lt_next.extruders.empty());
                        // FIXME: Following assert tripped when running combine_infill.t. I decided to comment it out for now.
                        // If it is a bug, it's likely not critical, because this code is unchanged for a long time. It might
                        // still be worth looking into it more and decide if it is a bug or an obsolete assert.
                        //assert(lt_prev.extruders.back() == lt_next.extruders.front());
                        lt_extra.has_wipe_tower = true;
                        lt_extra.extruders.push_back(lt_next.extruders.front());
                        lt_extra.wipe_tower_partitions = lt_next.wipe_tower_partitions;
                    }
                }
            }
            break;
        }
    }

    // Ensure wipe tower vertical continuity:
    //
    // (1) Any existing LayerTools sandwiched between two has_wipe_tower layers must itself be a
    //     wipe-tower layer. The LayerTools entry already exists, but it has neither object nor
    //     support geometry (has_object == false && has_support == false), so the marking pass
    //     above leaves has_wipe_tower == false. Happens e.g. when one object is fully floating
    //     above another and the support_top_z_distance / support_bottom_z_distance gap leaves an
    //     interior layer with no object and no support (e.g. B top z=20.4, A first layer z=20.8,
    //     the z=20.6 LayerTools entry exists but stays unmarked).
    //
    // (2) When two adjacent has_wipe_tower layers are farther apart than max_layer_height and no
    //     LayerTools entry exists between them, insert virtual wipe-tower-only layers to bridge
    //     the gap. Happens with raft: BambuStudio's raft contact layer can be thicker than
    //     max_layer_height (e.g. raft base top z=0.2, raft contact top z=0.5 — gap 0.3 > 0.28),
    //     and there is no LayerTools entry between those two z values.
    //
    // wipe_tower_partitions has already been max-propagated downward above, so partition counts
    // on the filled-in / inserted layers stay consistent.
    {
        int first_wt_idx = -1;
        int last_wt_idx  = -1;
        for (int i = 0; i < (int)m_layer_tools.size(); ++i)
            if (m_layer_tools[i].has_wipe_tower) {
                if (first_wt_idx < 0) first_wt_idx = i;
                last_wt_idx = i;
            }
        for (int i = first_wt_idx + 1; i < last_wt_idx; ++i) {
            LayerTools &lt = m_layer_tools[i];
            lt.has_wipe_tower = true;
            // GCode::process_layer emits wipe-tower G-code inside `for (extruder_id : layer_tools.extruders)`.
            // An empty extruders vector here would silently skip wipe tower output, leaving the tower
            // physically floating. Seed from the nearest non-empty neighbor so the loop actually runs.
            if (lt.extruders.empty()) {
                unsigned int seed_extruder = 0;
                bool         found_seed    = false;
                for (int j = i - 1; j >= 0; --j)
                    if (!m_layer_tools[j].extruders.empty()) {
                        seed_extruder = m_layer_tools[j].extruders.back();
                        found_seed = true;
                        break;
                    }
                if (!found_seed)
                    for (int j = i + 1; j < (int)m_layer_tools.size(); ++j)
                        if (!m_layer_tools[j].extruders.empty()) {
                            seed_extruder = m_layer_tools[j].extruders.front();
                            found_seed = true;
                            break;
                        }
                if (found_seed)
                    lt.extruders.push_back(seed_extruder);
            }
        }

        // Walk adjacent has_wipe_tower pairs and split oversized gaps. Re-evaluate the same i
        // after each insertion so very large gaps get split into multiple layers.
        for (int i = 0; i + 1 < (int)m_layer_tools.size(); ) {
            LayerTools &lt      = m_layer_tools[i];
            LayerTools &lt_next = m_layer_tools[i + 1];
            if (!lt.has_wipe_tower || !lt_next.has_wipe_tower) {
                ++i;
                continue;
            }
            coordf_t gap = lt_next.print_z - lt.print_z;
            if (gap <= max_layer_height + EPSILON) {
                ++i;
                continue;
            }
            LayerTools lt_new(0.5 * (lt.print_z + lt_next.print_z));
            lt_new.has_wipe_tower = true;
            if (!lt_next.extruders.empty())
                lt_new.extruders.push_back(lt_next.extruders.front());
            else if (!lt.extruders.empty())
                lt_new.extruders.push_back(lt.extruders.back());
            lt_new.wipe_tower_partitions = lt_next.wipe_tower_partitions;
            m_layer_tools.insert(m_layer_tools.begin() + i + 1, lt_new);
        }
    }

    // If the model contains empty layers (such as https://github.com/prusa3d/Slic3r/issues/1266), there might be layers
    // that were not marked as has_wipe_tower, even when they should have been. This produces a crash with soluble supports
    // and maybe other problems. We will therefore go through layer_tools and detect and fix this.
    // So, if there is a non-object layer starting with different extruder than the last one ended with (or containing more than one extruder),
    // we'll mark it with has_wipe tower.
    for (unsigned int i=0; i+1<m_layer_tools.size(); ++i) {
        LayerTools& lt = m_layer_tools[i];
        LayerTools& lt_next = m_layer_tools[i+1];
        if (lt.extruders.empty() || lt_next.extruders.empty())
            break;
        if (!lt_next.has_wipe_tower && (lt_next.extruders.front() != lt.extruders.back() || lt_next.extruders.size() > 1))
            lt_next.has_wipe_tower = true;
        // We should also check that the next wipe tower layer is no further than max_layer_height:
        unsigned int j = i+1;
        double last_wipe_tower_print_z = lt_next.print_z;
        while (++j < m_layer_tools.size()-1 && !m_layer_tools[j].has_wipe_tower)
            if (m_layer_tools[j+1].print_z - last_wipe_tower_print_z > max_layer_height + EPSILON) {
                if (!config.enable_wrapping_detection)
                    m_layer_tools[j].has_wipe_tower = true;
                last_wipe_tower_print_z = m_layer_tools[j].print_z;
            }
    }

    // Calculate the wipe_tower_layer_height values.
    coordf_t wipe_tower_print_z_last = 0.;
    for (LayerTools &lt : m_layer_tools)
        if (lt.has_wipe_tower) {
            lt.wipe_tower_layer_height = lt.print_z - wipe_tower_print_z_last;
            wipe_tower_print_z_last = lt.print_z;
        }
}

void ToolOrdering::seed_first_tower_layer(unsigned int filament)
{
    auto first = std::find_if(m_layer_tools.begin(), m_layer_tools.end(), [](const LayerTools &lt) { return lt.has_wipe_tower; });
    if (first == m_layer_tools.end() || ! first->extruders.empty())
        return;
    first->extruders.push_back(filament);
}

void ToolOrdering::collect_extruder_statistics(bool prime_multi_material)
{
    m_first_printing_extruder = (unsigned int)-1;
    for (const auto &lt : m_layer_tools)
        if (! lt.extruders.empty()) {
            m_first_printing_extruder = lt.extruders.front();
            break;
        }

    m_last_printing_extruder = (unsigned int)-1;
    for (auto lt_it = m_layer_tools.rbegin(); lt_it != m_layer_tools.rend(); ++ lt_it)
        if (! lt_it->extruders.empty()) {
            m_last_printing_extruder = lt_it->extruders.back();
            break;
        }

    m_all_printing_extruders.clear();
    for (const auto &lt : m_layer_tools) {
        append(m_all_printing_extruders, lt.extruders);
        sort_remove_duplicates(m_all_printing_extruders);
    }

    if (prime_multi_material && ! m_all_printing_extruders.empty()) {
        // Reorder m_all_printing_extruders in the sequence they will be primed, the last one will be m_first_printing_extruder.
        // Then set m_first_printing_extruder to the 1st extruder primed.
        m_all_printing_extruders.erase(
            std::remove_if(m_all_printing_extruders.begin(), m_all_printing_extruders.end(),
                [ this ](const unsigned int eid) { return eid == m_first_printing_extruder; }),
            m_all_printing_extruders.end());
        m_all_printing_extruders.emplace_back(m_first_printing_extruder);
        m_first_printing_extruder = m_all_printing_extruders.front();
    }
}

void ToolOrdering::calc_most_used_extruder(const PrintConfig &config)
{
    // record
    std::vector<int> extruder_count;
    extruder_count.resize(config.nozzle_diameter.size(), 0);
    auto group_result = m_print->get_layered_nozzle_group_result();
    if (!group_result) {
        return;
    }
    int  layer_idx    = 0;
    for (LayerTools &layer_tools : m_layer_tools) {
        std::vector<unsigned int> filaments = layer_tools.extruders;
        std::set<int> layer_extruder_count;
        //count once only
        for (unsigned int &filament : filaments) {
            layer_extruder_count.insert(group_result->get_extruder_id(filament,layer_idx));
        }
        layer_idx++;

        //record
        for (int extruder_id : layer_extruder_count) {
            extruder_count[extruder_id]++;
        }
    }

    // set key for most used extruder
    // count most used extruder
    int most_used_extruder = 0;
    for (int extruder_id = 1; extruder_id < extruder_count.size(); extruder_id++) {
        if (extruder_count[extruder_id] >= extruder_count[most_used_extruder])
            most_used_extruder = extruder_id;
    }

    m_most_used_extruder = most_used_extruder;
}

float ToolOrdering::cal_max_additional_fan(const PrintConfig &config)
{
    // record
    float max_fan = 0;
    for (LayerTools &layer_tools : m_layer_tools) {
        std::vector<unsigned int> filaments = layer_tools.extruders;
        std::set<int>             layer_extruder_count;
        // count once only
        for (unsigned int &filament : filaments) {
            max_fan = std::max(max_fan, float(config.additional_cooling_fan_speed.get_at(filament)));
            max_fan = std::max(max_fan, float(config.optional_cooling_fan_speed.get_at(filament)));
        }
    }
    return max_fan;
}


// BBS: find first non support filament
bool ToolOrdering::cal_non_support_filaments(const PrintConfig &config,
                                             unsigned int      &first_non_support_filament,
                                             std::vector<int>  &initial_non_support_filaments,
                                             std::vector<int>  &initial_filaments)
{
    int  find_count                 = 0;
    int  find_first_filaments_count = 0;
    bool has_non_support            = has_non_support_filament(config);

    // When dynamic filament map is enabled, config.filament_map is not updated by the grouping
    // result (update_to_config_by_nozzle_group_result does not write filament_map). Use
    // m_nozzle_group_result to resolve the extruder for each filament instead.
    bool use_dynamic_map = m_nozzle_group_result.is_support_dynamic_nozzle_map() && m_nozzle_group_result.get_layer_count() > 0;

    // Returns the 0-based extruder id for a filament, or -1 when unavailable.
    auto get_extruder_for_filament = [&](unsigned int filament, int layer_id) -> int {
        if (use_dynamic_map) return m_nozzle_group_result.get_extruder_id(static_cast<int>(filament), layer_id);
        if (!config.filament_map.values.empty()) return config.filament_map.values[filament] - 1; // filament_map is 1-based
        return -1;
    };

    int layer_idx = 0;
    for (const LayerTools &layer_tool : m_layer_tools) {
        for (const unsigned int &filament : layer_tool.extruders) {
            int extruder_id = get_extruder_for_filament(filament, use_dynamic_map ? layer_idx : -1);

            // check first filament
            if (extruder_id >= 0 && extruder_id < (int) initial_filaments.size() && initial_filaments[extruder_id] == -1) {
                initial_filaments[extruder_id] = filament;
                find_first_filaments_count++;
            }

            if (has_non_support) {
                // check first non support filaments
                if (config.filament_is_support.get_at(filament)) continue;

                if (first_non_support_filament == (unsigned int) -1) first_non_support_filament = filament;

                // params missing, add protection
                // filament map missing means single nozzle, no need to set initial_non_support_filaments
                if (!use_dynamic_map && config.filament_map.values.empty()) return true;

                if (extruder_id >= 0 && extruder_id < (int) initial_non_support_filaments.size() && initial_non_support_filaments[extruder_id] == -1) {
                    initial_non_support_filaments[extruder_id] = filament;
                    find_count++;
                }

                if (find_count == (int) initial_non_support_filaments.size()) return true;
            } else if (find_first_filaments_count == (int) initial_filaments.size() || (!use_dynamic_map && config.filament_map.values.empty())) {
                return false;
            }
        }
        ++layer_idx;
    }

    return false;
}

bool ToolOrdering::has_non_support_filament(const PrintConfig &config) {
    for (const unsigned int &filament : m_all_printing_extruders) {
        if (!config.filament_is_support.get_at(filament)) {
            return true;
        }
    }

    return false;
}


namespace GroupReorder{
std::function<bool(int, std::vector<int>&)> create_custom_seq_function(
    const PrintConfig& print_config,
    bool include_first_layer,
    const std::vector<unsigned int>& first_layer_filaments)
{
    std::vector<LayerPrintSequence> other_layers_seqs = get_other_layers_print_sequence(
        print_config.other_layers_print_sequence_nums.value,
        print_config.other_layers_print_sequence.values);

    return [other_layers_seqs, include_first_layer, first_layer_filaments](int layer_idx, std::vector<int>& out_seq) ->bool{
        if(include_first_layer && layer_idx == 0 && !first_layer_filaments.empty()){
            out_seq.resize(first_layer_filaments.size());
            std::transform(first_layer_filaments.begin(), first_layer_filaments.end(), out_seq.begin(), [](int v) { return v + 1; });
            return true;
        }

        for (size_t idx = other_layers_seqs.size() - 1; idx != size_t(-1); --idx) {
            const auto& other_layers_seq = other_layers_seqs[idx];
            if (layer_idx + 1 >= other_layers_seq.first.first && layer_idx + 1 <= other_layers_seq.first.second) {
                out_seq = other_layers_seq.second;
                return true;
            }
        }
        return false;
    };
}


std::vector<MultiNozzleUtils::NozzleGroupInfo> build_nozzle_groups(
    const PrintConfig& print_config,
    size_t extruder_nums)
{
    std::vector<MultiNozzleUtils::NozzleGroupInfo> nozzle_groups;
    auto extruder_nozzle_counts = get_extruder_nozzle_stats(print_config.extruder_nozzle_stats.values);
    auto nozzle_volume_types = print_config.nozzle_volume_type.values;

    for(size_t idx = 0; idx < extruder_nums; ++idx){
        if (idx >= extruder_nozzle_counts.size() || extruder_nozzle_counts[idx].empty()) {
            nozzle_groups.emplace_back(format_diameter_to_str(print_config.nozzle_diameter.values[idx]), NozzleVolumeType(print_config.nozzle_volume_type.values[idx]), idx,
                                       print_config.extruder_max_nozzle_count.values[idx]);
        }
        else {
            NozzleVolumeType type = NozzleVolumeType(nozzle_volume_types[idx]);
            if (type == nvtHybrid) {
                for (auto [volume_type, count] : extruder_nozzle_counts[idx]) {
                    nozzle_groups.emplace_back(format_diameter_to_str(print_config.nozzle_diameter.values[idx]), volume_type, idx, count);
                }
            }
            else
                nozzle_groups.emplace_back(format_diameter_to_str(print_config.nozzle_diameter.values[idx]), type, idx, extruder_nozzle_counts[idx][type]);
        }
    }
    return nozzle_groups;
}

// N1X manual modes: AMS-group filaments use AMS; fixed-group filaments use compatible fixed nozzles
// or appended virtual nozzles.
std::vector<int> build_manual_nozzle_map(const PrintConfig &print_config,
                                             std::vector<MultiNozzleUtils::NozzleInfo> &nozzle_list,
                                             const std::vector<unsigned int> &used_filaments,
                                             FilamentMapMode mode, int ams_nozzle_idx, int ams_capacity,
                                             size_t filament_nums)
{
    std::vector<int> fnmap(filament_nums, ams_nozzle_idx >= 0 ? ams_nozzle_idx : 0);
    const auto& ufnm          = print_config.filament_nozzle_map.values;
    const auto& fvmap         = print_config.filament_volume_map.values;
    const auto& selected_diameters = print_config.filament_diameter_map.values;

    auto compatible = [](int nozzle_vt, int filament_vt) {
        return nozzle_vt == nvtHybrid || filament_vt == nvtHybrid || nozzle_vt == filament_vt;
    };

    auto in_ams_group = [&](unsigned int f) {
        if (ams_nozzle_idx < 0) return false;
        if (mode == FilamentMapMode::fmmManual)
            return f < ufnm.size() && ufnm[f] == ams_nozzle_idx;
        return f < ufnm.size() && ufnm[f] == ams_nozzle_idx;
    };

    std::set<int> used_fixed;   // fixed nozzle group_ids already taken
    int ams_group_count = 0;
    const std::string virtual_diameter = print_config.nozzle_diameter.values.empty()
        ? std::string() : format_diameter_to_str(print_config.nozzle_diameter.values.front());

    for (auto f : used_filaments) {
        int req_vol = (f < fvmap.size()) ? fvmap[f] : (int) nvtStandard;
        if (req_vol < 0 || req_vol >= static_cast<int>(NozzleVolumeType::nvtCount))
            req_vol = static_cast<int>(NozzleVolumeType::nvtStandard);

        // Stay on the AMS nozzle only when it can print this filament's flow. A TPU285 filament
        // whose nozzle map still points at the AMS slot must not be forced onto a Standard AMS
        // hotend; fall through and take a compatible fixed nozzle.
        const bool ams_flow_ok = ams_nozzle_idx >= 0 &&
            ams_nozzle_idx < static_cast<int>(nozzle_list.size()) &&
            compatible((int) nozzle_list[ams_nozzle_idx].volume_type, req_vol);
        if (in_ams_group(f) && ams_flow_ok) {
            if (f < selected_diameters.size() && !selected_diameters[f].empty() &&
                nozzle_list[ams_nozzle_idx].diameter != selected_diameters[f])
                return {};
            fnmap[f] = ams_nozzle_idx;
            ++ams_group_count;
            continue;
        }

        int chosen   = -1;
        for (const auto& n : nozzle_list) {
            if (!n.installed || n.group_id == ams_nozzle_idx || used_fixed.count(n.group_id))
                continue;
            if (f < selected_diameters.size() && !selected_diameters[f].empty() &&
                n.diameter != selected_diameters[f])
                continue;
            if (compatible((int) n.volume_type, req_vol)) {
                chosen = n.group_id;
                break;
            }
        }
        if (chosen >= 0) {
            used_fixed.insert(chosen);
            fnmap[f] = chosen;
        } else {
            MultiNozzleUtils::NozzleInfo virtual_nozzle;
            virtual_nozzle.diameter    = f < selected_diameters.size() && !selected_diameters[f].empty()
                ? selected_diameters[f] : virtual_diameter;
            virtual_nozzle.volume_type = NozzleVolumeType(req_vol);
            virtual_nozzle.extruder_id = 0;
            virtual_nozzle.group_id    = static_cast<int>(nozzle_list.size());
            virtual_nozzle.installed   = true;
            chosen = virtual_nozzle.group_id;
            nozzle_list.emplace_back(std::move(virtual_nozzle));
            used_fixed.insert(chosen);
            fnmap[f] = chosen;
        }
    }

    if (ams_nozzle_idx >= 0 && ams_capacity > 0 && ams_group_count > ams_capacity)
        return {}; // AMS group exceeds AMS slot count

    return fnmap;
}

std::vector<MultiNozzleUtils::NozzleInfo> build_default_nozzle_list(const PrintConfig &print_config, size_t extruder_nums)
{
    using namespace MultiNozzleUtils;
    std::vector<NozzleInfo> nozzle_list;
    for(size_t idx = 0 ; idx < extruder_nums; ++idx){
        NozzleInfo tmp;
        tmp.diameter = format_diameter_to_str(print_config.nozzle_diameter.values[idx]);
        tmp.group_id = idx;
        tmp.extruder_id = idx;
        tmp.volume_type = NozzleVolumeType(print_config.nozzle_volume_type.values[idx]);

        nozzle_list.emplace_back(std::move(tmp));
    }
    return nozzle_list;
}

FilamentGroupContext build_filament_group_context(
    Print* print,
    const std::vector<std::vector<unsigned int>>& layer_filaments,
    const std::vector<std::set<int>>& physical_unprintables,
    const std::vector<std::set<int>>& geometric_unprintables,
    const std::map<int, std::set<NozzleVolumeType>>& unprintable_volumes,
    FilamentMapMode mode,
    const std::unordered_map<int, int>& nozzle_status)
{
    using namespace MultiNozzleUtils;
    using namespace FilamentGroupUtils;

    FilamentGroupContext context;

    const auto& print_config = print->config();
    const size_t filament_nums = print_config.filament_colour.values.size();
    const size_t extruder_nums = print_config.nozzle_diameter.values.size();
    bool         has_multiple_nozzle = std::any_of(print_config.extruder_max_nozzle_count.values.begin(), print_config.extruder_max_nozzle_count.values.end(),
                                                   [](int v) { return v > 1; });

    auto nozzle_flush_mtx = prepare_flush_matrices(print_config);

    int ams_nozzle_idx_ctx = get_effective_ams_nozzle_idx(print_config);
    // Single-extruder multi-nozzle (N1X): one physical extruder driving several nozzles. AMS presence
    // is a separate runtime fact: ams_nozzle_idx_ctx >= 0 means the AMS-fed nozzle exists at that slot;
    // when no AMS is connected every nozzle is a dedicated fixed nozzle (one filament each, no flush).
    bool single_ext_multi_nozzle = is_single_ext_multi_nozzle(print_config);

    // 收集不可打印限制
    std::vector<std::set<int>> ext_unprintable_filaments(2);
    collect_unprintable_limits(physical_unprintables, geometric_unprintables, ext_unprintable_filaments);

    // PA calibration on machines with a Bowden extruder: force the calibration
    // filament onto the user-selected extruder by marking it as unprintable on
    // every other extruder.  Skipped for non-Bowden machines and manual mode.
    {
        const auto &calib = print->calib_params();
        if (calib.has_bowden_extruder && calib.extruder_id >= 0 && calib.extruder_id < (int) ext_unprintable_filaments.size()) {
            bool is_manual = (print_config.filament_map_mode.value == FilamentMapMode::fmmManual);
            if (!is_manual) {
                auto used_filaments_tmp = collect_sorted_used_filaments(layer_filaments);
                for (int ext = 0; ext < (int) ext_unprintable_filaments.size(); ++ext) {
                    if (ext == calib.extruder_id)
                        continue;
                    for (auto f : used_filaments_tmp)
                        ext_unprintable_filaments[ext].insert(f);
                }
            }
        }
    }

    // 生成机器信息
    bool ignore_ext_filament = false;
    std::vector<std::string> extruder_ams_count_str = print_config.extruder_ams_count.values;
    auto extruder_ams_counts = get_extruder_ams_count(extruder_ams_count_str);
    std::vector<int> group_size = calc_max_group_size(extruder_ams_counts, ignore_ext_filament);

    // Single real extruder model: AMS-head capacity = external AMS slots + the native Ext slot
    // (1 when no AMS). Captured here before group_size is collapsed to a single group.
    int ams_nozzle_capacity = 1;
    if (single_ext_multi_nozzle) {
        if (ams_nozzle_idx_ctx >= 0) {
            const int ams_slots = group_size.empty() ? 0 : group_size[0];
            ams_nozzle_capacity = std::max(1, ams_slots + 1);
        }
        // One real extruder holding all filaments; the per-nozzle capacity limits each physical nozzle.
        group_size = { (int) filament_nums };
    }

    // When filament switcher is connected, disable AMS capacity limit for grouping
    if (print_config.has_filament_switcher) {
        int total_filaments = (int)filament_nums;
        for (auto& s : group_size)
            s = std::max(s, total_filaments);
    }

    // Single real extruder for N1X: size by the real extruder count and skip the per-extruder Bowden
    // preference (it does not apply to the single-extruder multi-nozzle model).
    std::vector<bool> prefer_non_model_filament(extruder_nums, false);
    if (!single_ext_multi_nozzle) {
        for (size_t idx = 0; idx < extruder_nums; ++idx)
            prefer_non_model_filament[idx] = (print_config.extruder_type.values[idx] == ExtruderType::etBowden);
    }

    auto machine_filament_info = build_machine_filaments(print->get_extruder_filament_info(), extruder_ams_counts, ignore_ext_filament);

    std::vector<std::string> filament_types = print_config.filament_type.values;
    std::vector<std::string> filament_colours = print_config.filament_colour.values;
    std::vector<unsigned char> filament_is_support = print_config.filament_is_support.values;
    std::vector<std::string> filament_ids = print_config.filament_ids.values;
    std::vector<FilamentUsageType> filament_usage_types = print->get_filament_usage_type();

    FGMode fg_mode = mode == FilamentMapMode::fmmAutoForMatch ? FGMode::MatchMode: FGMode::FlushMode;
    // N1X uses a single real extruder with one real flush matrix: the AMS nozzle (capacity > 1) gets
    // real flush between its filaments; fixed nozzles (capacity 1) hold a single filament so no
    // intra-nozzle flush applies. No virtual-extruder flush duplication/zeroing is needed.
    context.model_info.flush_matrix = std::move(nozzle_flush_mtx);
    context.model_info.unprintable_filaments = ext_unprintable_filaments;
    context.model_info.layer_filaments = layer_filaments;
    context.model_info.filament_ids = filament_ids;
    context.model_info.selected_nozzle_diameters = print_config.filament_diameter_map.values;
    context.model_info.selected_nozzle_diameters.resize(filament_nums);
    context.model_info.unprintable_volumes = unprintable_volumes;

    for (size_t idx = 0; idx < filament_types.size(); ++idx) {
        FilamentGroupUtils::FilamentInfo info;
        info.color = filament_colours[idx];
        info.type = filament_types[idx];
        info.is_support = filament_is_support[idx];
        info.usage_type = filament_usage_types[idx];
        if (idx < print_config.filament_diameter.size())
            info.diameter = float(print_config.filament_diameter.get_at(idx));
        context.model_info.filament_info.emplace_back(std::move(info));
    }

    context.speed_info.filament_print_time = print->get_filament_print_time();
    context.speed_info.group_with_time = print->config().group_algo_with_time;
    context.speed_info.filament_change_time  = print->config().machine_load_filament_time + print->config().machine_unload_filament_time;
    context.speed_info.extruder_change_time = print->config().machine_switch_extruder_time;
    {
        double load_time   = print->config().machine_load_filament_time;
        double unload_time = print->config().machine_unload_filament_time;
        context.speed_info.change_time_params.standard_load_time   = static_cast<float>(load_time);
        context.speed_info.change_time_params.standard_unload_time = static_cast<float>(unload_time);
        context.speed_info.change_time_params.selector_load_time   = static_cast<float>(load_time / 2);
        context.speed_info.change_time_params.selector_unload_time = static_cast<float>(unload_time / 2);
    }

    context.machine_info.machine_filament_info = machine_filament_info;
    context.machine_info.nozzle_loaded_filaments = print->get_nozzle_loaded_filament_info();
    context.machine_info.max_group_size = std::move(group_size);
    context.machine_info.master_extruder_id = print_config.master_extruder_id.value - 1;
    context.machine_info.prefer_non_model_filament = prefer_non_model_filament;

    context.group_info.total_filament_num = (int)(filament_nums);
    context.group_info.max_gap_threshold = 0.01;
    context.group_info.strategy = FGStrategy::BestCost;
    context.group_info.mode = fg_mode;
    context.group_info.ignore_ext_filament = ignore_ext_filament;
    context.group_info.has_filament_switcher = print_config.has_filament_switcher.value;
    auto used_filaments = collect_sorted_used_filaments(layer_filaments);

    // With multi-diameter mode enabled, the filament list exposes a per-filament nozzle selector in every
    // map mode, so filament_volume_map is the flow the user picked (as in fmmManual) and acts as a hard
    // constraint. Otherwise auto modes must stay on Hybrid: there filament_volume_map is the grouping
    // *result* written back after a slice, and feeding it back in would pin every later run to the old
    // assignment.
    const bool user_selected_nozzle_flow = mode == FilamentMapMode::fmmManual ||
        multi_nozzle_diameter_mode_enabled(print->full_print_config());
    if (user_selected_nozzle_flow) {
        context.group_info.filament_volume_map = print_config.filament_volume_map.values;
        // Consumers index this by filament id without bounds checks. Hybrid is the right padding: it
        // means "no request", which is what a slot the user never selected should contribute.
        context.group_info.filament_volume_map.resize(filament_nums, (int)(NozzleVolumeType::nvtHybrid));
    }
    else    // Hybrid means no requested nozzle volume type in auto modes.
        context.group_info.filament_volume_map = std::vector<int>(filament_nums,(int)(NozzleVolumeType::nvtHybrid));

    // Build the global nozzle list. For ALL machine types, prefer the per-slot nozzle params.
    // Real nozzle group_id stays aligned with the physical slot; virtual nozzles append later.
    {
        auto ordered = build_nozzle_list_from_extruder_nozzles(print_config);
        // For N1X, the AMS slot must actually carry a nozzle; otherwise the per-slot data is invalid.
        const bool ams_slot_ok = !single_ext_multi_nozzle || ams_nozzle_idx_ctx < 0 ||
            (ams_nozzle_idx_ctx < static_cast<int>(ordered.size()) && ordered[ams_nozzle_idx_ctx].installed);

        if (!ordered.empty() && ams_slot_ok) {
            context.nozzle_info.nozzle_list = std::move(ordered);
        }
        else if (single_ext_multi_nozzle) {
            // N1X must always have valid per-slot params (and, when AMS is connected, a nozzle on the
            // AMS slot) by the time slicing runs. The aggregate-count offline fallback was removed; if
            // this path is ever reached the per-slot data is genuinely broken, so fail loudly instead of
            // silently building a semantically wrong multi-extruder list.
            // There are four distinct ways to land here: empty extruder_nozzle_count, a volume-type
            // list whose length differs from the summed nozzle count, an out-of-range slot id (all
            // three make build_nozzle_list_from_extruder_nozzles() return an empty list), or an AMS
            // slot carrying no nozzle. They share one message, so dump the raw inputs to tell them
            // apart from a field log.
            {
                auto join = [](const auto &values) {
                    std::ostringstream oss;
                    for (size_t i = 0; i < values.size(); ++i)
                        oss << (i ? "," : "") << values[i];
                    return oss.str();
                };
                const auto &counts = print_config.extruder_nozzle_count.values;
                int         count_sum = 0;
                for (int c : counts)
                    count_sum += c;
                BOOST_LOG_TRIVIAL(error)
                    << "no valid nozzle."
                    << " ordered_size=" << ordered.size()
                    << " ams_slot_ok=" << ams_slot_ok
                    << " ams_nozzle_idx=" << ams_nozzle_idx_ctx
                    << " nozzle_count=[" << join(counts) << "]"
                    << " nozzle_count_sum=" << count_sum
                    << " volume_type=[" << join(print_config.extruder_nozzle_volume_type.values) << "]"
                    << " slot=[" << join(print_config.extruder_nozzle_slot.values) << "]"
                    << " slot_diameter=[" << join(print_config.extruder_nozzle_diameter.values) << "]"
                    << " extruder_diameter=[" << join(print_config.nozzle_diameter.values) << "]";
            }
            throw Slic3r::RuntimeError(_L("No valid nozzle found. Please check nozzle count."));
        }
        else {
            // Multi-extruder fallback: real per-extruder nozzle groups, no remap.
            context.nozzle_info.nozzle_list = build_nozzle_list(build_nozzle_groups(print_config, extruder_nums));
        }
    }

    // Keep every authoritative per-slot nozzle available in multi-diameter mode and apply the per-filament
    // restriction in the nozzle-level grouping solver. With the project gate off, only slots matching the
    // active printer preset diameter remain available. Legacy multi-extruder configurations still expose one
    // working diameter per extruder and disable slots that disagree with that representative diameter.
    {
        std::vector<MultiNozzleUtils::NozzleInfo>& nozzle_list        = context.nozzle_info.nozzle_list;
        const std::vector<double>&                 extruder_diameters = print_config.nozzle_diameter.values;
        const bool use_per_slot_diameters = has_authoritative_per_slot_nozzle_diameters(
            print_config.handle_hotend_as_extruder, print_config.extruder_nozzle_count.values,
            print_config.extruder_nozzle_diameter.values);
        if (!multi_nozzle_diameter_mode_enabled(print->full_print_config())) {
            double active_diameter = primary_nozzle_diameter(print->full_print_config());
            if (active_diameter <= EPSILON && !extruder_diameters.empty())
                active_diameter = extruder_diameters.front();
            const std::string active_diameter_str = format_diameter_to_str(active_diameter);
            for (MultiNozzleUtils::NozzleInfo& nozzle : nozzle_list)
                if (nozzle.diameter != active_diameter_str)
                    nozzle.installed = false;
        } else if (!use_per_slot_diameters) {
            for (MultiNozzleUtils::NozzleInfo& nozzle : nozzle_list)
                if (nozzle.extruder_id < 0 || nozzle.extruder_id >= static_cast<int>(extruder_diameters.size()) ||
                    nozzle.diameter != format_diameter_to_str(extruder_diameters[nozzle.extruder_id]))
                    nozzle.installed = false;//wrong-diameter nozzle: not usable for this print
        }

        int ams_logical_group_id = -1;
        if (single_ext_multi_nozzle && ams_nozzle_idx_ctx >= 0 &&
            ams_nozzle_idx_ctx < static_cast<int>(nozzle_list.size()) && nozzle_list[ams_nozzle_idx_ctx].installed)
            ams_logical_group_id = ams_nozzle_idx_ctx;

        // 非便捷自动模式在这里补槽。便捷模式有已装料时不补，等匹配溢出后再补。
        // 便捷模式没有可用已装料时会退回冲刷分配，分配本身不补槽，所以这里先补。
        // fmmNozzleManual under multi-diameter mode joins the auto modes here: its per-filament
        // (diameter, flow) selection still needs one capacity unit per filament, otherwise same-spec
        // filaments get over-packed onto a single physical nozzle and are charged real flush against
        // each other. Non-multi-diameter fmmNozzleManual (CLI / calibration) uses explicit nozzle maps.
        const bool match_without_loaded_nozzle = mode == FilamentMapMode::fmmAutoForMatch
            && !used_filaments.empty()
            && !has_installed_loaded_nozzle(context);
        const bool needs_virtual_nozzle_padding = single_ext_multi_nozzle &&
            ((is_auto_filament_map_mode(mode) && mode != FilamentMapMode::fmmAutoForMatch) ||
             match_without_loaded_nozzle ||
             (mode == FilamentMapMode::fmmNozzleManual && multi_nozzle_diameter_mode_enabled(print->full_print_config())));
        if (needs_virtual_nozzle_padding) {
            const std::string virtual_diameter = extruder_diameters.empty()
                ? std::string() : format_diameter_to_str(extruder_diameters.front());

            const int  ams_capacity = std::max(1, ams_nozzle_capacity);

            auto nozzle_capacity = [ams_logical_group_id, ams_capacity](const MultiNozzleUtils::NozzleInfo& nozzle) {
                if (!nozzle.installed)
                    return 0;

                const bool is_ams_nozzle = ams_logical_group_id >= 0 && nozzle.group_id == ams_logical_group_id;
                return is_ams_nozzle ? ams_capacity : 1;
            };

            // 统计当前真实/有效入口数。
            auto usable_slot_count = [&nozzle_list, &nozzle_capacity]() {
                int count = 0;
                for (const auto& nozzle : nozzle_list)
                    count += nozzle_capacity(nozzle);
                return count;
            };

            // Clone a real nozzle so the virtual slot inherits its diameter / flow / extruder_id and only
            // takes a new group_id -- same shape as FilamentGroup.cpp's append_virtual_nozzle(). Takes the
            // source by value: emplace_back below can reallocate nozzle_list out from under a reference
            // into it.
            auto append_virtual_nozzle = [&nozzle_list](MultiNozzleUtils::NozzleInfo virtual_nozzle) {
                virtual_nozzle.group_id  = static_cast<int>(nozzle_list.size());
                virtual_nozzle.installed = true;
                nozzle_list.emplace_back(std::move(virtual_nozzle));
            };

            // Per-spec padding. A filament that requested a concrete (diameter, flow) needs a capacity
            // unit of exactly that spec, so pad each spec's shortfall from one of its real nozzles.
            // These are virtual filaments that get mapped onto physical trays when the print starts, so
            // one filament per capacity-1 slot is what makes their mutual flush correctly zero.
            // Auto modes leave every flow on Hybrid unless multi-diameter mode is on; otherwise nothing
            // lands here and the total-count fallback below keeps its existing behavior.
            {
                using NozzleSpec = std::pair<std::string, int>;
                std::map<NozzleSpec, int> spec_demand;
                for (unsigned int fil : used_filaments) {
                    if (fil >= filament_nums)
                        continue;
                    const std::string &diameter = context.model_info.selected_nozzle_diameters[fil];
                    const int          volume   = context.group_info.filament_volume_map[fil];
                    if (diameter.empty() || volume == (int)(NozzleVolumeType::nvtHybrid))
                        continue;
                    ++spec_demand[{diameter, volume}];
                }

                std::map<NozzleSpec, int>                          spec_supply;
                std::map<NozzleSpec, MultiNozzleUtils::NozzleInfo> spec_source;
                for (const auto &nozzle : nozzle_list) {
                    const int capacity = nozzle_capacity(nozzle);
                    if (capacity <= 0)
                        continue;
                    const NozzleSpec spec{nozzle.diameter, (int)(nozzle.volume_type)};
                    spec_supply[spec] += capacity;
                    spec_source.emplace(spec, nozzle);
                }

                for (const auto &[spec, demand] : spec_demand) {
                    // No installed nozzle of that spec: there is nothing to inherit from, and inventing
                    // one would hide the real problem. Leave it to the nozzle assignment to report.
                    const auto source = spec_source.find(spec);
                    if (source == spec_source.end())
                        continue;
                    for (int supplied = spec_supply[spec]; supplied < demand; ++supplied)
                        append_virtual_nozzle(source->second);
                }
            }

            // 总容量或某种流量类型仍有短缺时，按未满足的流量需求补虚拟喷嘴；没有明确流量需求时才补 Standard。
            while (true) {
                // 统计每种流量类型的耗材需求，Hybrid 表示未指定流量，不计入。
                std::map<int, int> volume_demand;
                for (unsigned int fil : used_filaments) {
                    if (fil >= filament_nums)
                        continue;
                    const int volume = context.group_info.filament_volume_map[fil];
                    if (volume != (int) NozzleVolumeType::nvtHybrid)
                        ++volume_demand[volume];
                }

                // 统计每种流量类型当前可用的喷嘴容量。
                std::map<int, int> volume_supply;
                for (const auto &nozzle : nozzle_list)
                    volume_supply[(int) nozzle.volume_type] += nozzle_capacity(nozzle);

                // 每补一支就重算供需，始终补当前短缺最大的流量类型；没有短缺时补 Standard。
                int pad_volume    = (int) NozzleVolumeType::nvtStandard;
                int max_shortfall = 0;
                for (const auto &[volume, demand] : volume_demand) {
                    const int shortfall = demand - volume_supply[volume];
                    if (shortfall > max_shortfall) {
                        max_shortfall = shortfall;
                        pad_volume    = volume;
                    }
                }

                // 总容量已够且没有任何流量短缺时，补位结束。
                if (usable_slot_count() >= static_cast<int>(used_filaments.size()) && max_shortfall == 0)
                    break;

                MultiNozzleUtils::NozzleInfo virtual_nozzle;
                virtual_nozzle.diameter    = virtual_diameter;
                virtual_nozzle.volume_type = NozzleVolumeType(pad_volume);
                virtual_nozzle.extruder_id = 0;
                append_virtual_nozzle(virtual_nozzle);
            }
        }

        // Per-nozzle filament capacity (indexed by nozzle group_id) for every machine, so both the enum and
        // clustering solvers consume one nozzle-level capacity instead of the per-extruder max_group_size:
        std::vector<int> caps(nozzle_list.size(), 1);
        for (size_t i = 0; i < nozzle_list.size(); ++i) {
            const auto& nz = nozzle_list[i];
            if (!nz.installed)
                caps[i] = 0;
            else if (single_ext_multi_nozzle)
                caps[i] = (ams_logical_group_id >= 0 && nz.group_id == ams_logical_group_id) ? std::max(1, ams_nozzle_capacity) : 1;
            else
                caps[i] = (nz.extruder_id >= 0 && nz.extruder_id < (int) group_size.size()) ? std::max(1, group_size[nz.extruder_id]) : 1;
        }
        context.nozzle_info.per_nozzle_capacity = std::move(caps);
    }

    context.nozzle_info.extruder_nozzle_list = build_extruder_nozzle_list(context.nozzle_info.nozzle_list);

    if(context.nozzle_info.nozzle_list.empty())
        throw Slic3r::RuntimeError(_L("No valid nozzle found. Please check nozzle count."));

    if (!nozzle_status.empty())
        context.nozzle_info.nozzle_status = nozzle_status;

        // add_volume_type_limits, only for o1d
    if (!has_multiple_nozzle) {
        std::vector<std::set<int>> ext_unprintable_filaments_with_volume = ext_unprintable_filaments;

        for (auto &nozzle : context.nozzle_info.nozzle_list) {
            for (auto fil_id : used_filaments) {
                auto unprintable_volumes = context.model_info.unprintable_volumes[fil_id];
                if (unprintable_volumes.count(nozzle.volume_type))
                    ext_unprintable_filaments_with_volume[nozzle.extruder_id].insert(fil_id);
            }
        }

        for (auto fil_id : used_filaments) {
            if (ext_unprintable_filaments_with_volume[0].count(fil_id) && ext_unprintable_filaments_with_volume[1].count(fil_id)) {
                ext_unprintable_filaments_with_volume[0].erase(fil_id);
                ext_unprintable_filaments_with_volume[1].erase(fil_id);
            }
        }
        context.model_info.unprintable_filaments = ext_unprintable_filaments_with_volume;
    }

    if (print_config.filament_map_mode == FilamentMapMode::fmmAutoForQuality) {
        std::vector<int> prefer_support_extruders;
        std::vector<int> non_prefer_support_extruders;
        for (size_t idx = 0; idx < prefer_non_model_filament.size(); ++idx) {
            if (prefer_non_model_filament[idx])
                prefer_support_extruders.emplace_back((int)idx);
            else
                non_prefer_support_extruders.emplace_back((int)idx);
        }

        if (!prefer_support_extruders.empty()) {
            auto &unprintable_filaments = context.model_info.unprintable_filaments;
            for (auto fil_id : used_filaments) {
                bool is_support_filament = context.model_info.filament_info[fil_id].usage_type == FilamentUsageType::SupportOnly;
                if (is_support_filament) {
                    // 若存在可打印的偏好支撑喷嘴，则限制该支撑料只在偏好喷嘴上打印
                    std::vector<int> printable_preferred_extruders;
                    for (auto extruder_id : prefer_support_extruders) {
                        if (unprintable_filaments[extruder_id].count(fil_id) == 0)
                            printable_preferred_extruders.emplace_back(extruder_id);
                    }
                    if (!printable_preferred_extruders.empty()) {
                        for (auto extruder_id : non_prefer_support_extruders)
                            unprintable_filaments[extruder_id].insert(fil_id);
                    }
                } else {
                    // 若存在可打印的非偏好喷嘴，则限制模型料尽量避开偏好支撑喷嘴
                    std::vector<int> printable_non_preferred_extruders;
                    for (auto extruder_id : non_prefer_support_extruders) {
                        if (unprintable_filaments[extruder_id].count(fil_id) == 0)
                            printable_non_preferred_extruders.emplace_back(extruder_id);
                    }
                    if (!printable_non_preferred_extruders.empty()) {
                        for (auto extruder_id : prefer_support_extruders)
                            unprintable_filaments[extruder_id].insert(fil_id);
                    }
                }
            }

            if (!has_multiple_nozzle && unprintable_filaments.size() >= 2) {
                for (auto fil_id : used_filaments) {
                    if (unprintable_filaments[0].count(fil_id) && unprintable_filaments[1].count(fil_id)) {
                        unprintable_filaments[0].erase(fil_id);
                        unprintable_filaments[1].erase(fil_id);
                    }
                }
            }
        }
    }

    // Multi-diameter restriction: keep each filament on an extruder that carries the diameter explicitly
    // selected before slicing. This only tightens the solver's per-extruder unprintable set and leaves
    // flush/time scoring untouched. The match mode first picks an extruder from this set alone, so an extruder
    // whose nozzles all have other diameters has to be ruled out here; the nozzle on the extruder is then
    // constrained against the nozzle list.
    //
    // Only while the multi-diameter mode is on: outside it filament_diameter_map holds whatever the project
    // was last saved with, every nozzle of another diameter is already marked not installed above, and
    // ruling filaments out against those stale values leaves the solver nothing to place them on.
    if (extruder_nums >= 2 && multi_nozzle_diameter_mode_enabled(print->full_print_config())) {
        std::vector<std::set<std::string>> extruder_diameters(extruder_nums);
        for (const MultiNozzleUtils::NozzleInfo &nozzle : context.nozzle_info.nozzle_list)
            if (nozzle.installed && nozzle.extruder_id >= 0 && nozzle.extruder_id < static_cast<int>(extruder_nums))
                extruder_diameters[nozzle.extruder_id].insert(nozzle.diameter);

        const auto &selected = print_config.filament_diameter_map.values;
        auto &unprintable_filaments = context.model_info.unprintable_filaments;
        for (auto fil_id : used_filaments) {
            if (fil_id >= selected.size() || selected[fil_id].empty())
                continue;
            const std::string allowed = format_diameter_to_str(string_to_double_decimal_point(selected[fil_id].c_str()));
            // A diameter no extruder carries would rule the filament out everywhere and leave the solver
            // with nothing to place it on; the nozzle-level check reports that case with its own message.
            const bool any_extruder_carries = std::any_of(extruder_diameters.begin(), extruder_diameters.end(),
                                                          [&allowed](const std::set<std::string> &diameters) { return diameters.count(allowed) > 0; });
            if (!any_extruder_carries)
                continue;
            for (size_t e = 0; e < extruder_nums && e < unprintable_filaments.size(); ++e)
                if (extruder_diameters[e].count(allowed) == 0)
                    unprintable_filaments[e].insert(fil_id);
        }
    }

    return context;
}


std::vector<FlushMatrix> prepare_flush_matrices(const PrintConfig& print_config)
{
    size_t extruder_nums = print_config.nozzle_diameter.values.size();
    size_t filament_nums = print_config.filament_colour.values.size();
    std::vector<FlushMatrix> nozzle_flush_mtx;
    for (size_t nozzle_id = 0; nozzle_id < extruder_nums; ++nozzle_id) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(print_config.flush_volumes_matrix.values, nozzle_id, extruder_nums)));
        std::vector<std::vector<float>> wipe_volumes;
        for (unsigned int i = 0; i < filament_nums; ++i)
            wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * filament_nums, flush_matrix.begin() + (i + 1) * filament_nums));

        nozzle_flush_mtx.emplace_back(wipe_volumes);
    }

    auto flush_multiplies = (print_config.prime_volume_mode == PrimeVolumeMode::pvmFast) ? print_config.flush_multiplier_fast.values : print_config.flush_multiplier.values;
    flush_multiplies.resize(extruder_nums, 1);
    for (size_t nozzle_id = 0; nozzle_id < extruder_nums; ++nozzle_id) {
        for (auto& vec : nozzle_flush_mtx[nozzle_id]) {
            for (auto& v : vec)
                v *= flush_multiplies[nozzle_id];
        }
    }

    return nozzle_flush_mtx;
}

}

MultiNozzleUtils::LayeredNozzleGroupResult refine_groups_by_Nozzle_State(const FilamentGroupContext& ctx,
                                                                         const MultiNozzleUtils::LayeredNozzleGroupResult& group,
                                                                         const std::unordered_map<int, int> &nozzles_state)
{
    std::vector<std::vector<int>> nozzle_fils(ctx.nozzle_info.nozzle_list.size());
    auto fils        = group.get_used_filaments(0);
    auto fil_noz_map = group.get_layer_filament_nozzle_map(0);

    for (auto fil : fils)
        nozzle_fils[fil_noz_map[fil]].emplace_back(fil);

    // 1、收集每个材料不可使用的喷嘴
    std::map<int, std::set<int>> fil_unplaceable_nozs;
    for (auto fil : fils) {
        std::set<NozzleVolumeType> unprintable_volumes;
        if (ctx.model_info.unprintable_volumes.count(fil))
            unprintable_volumes = ctx.model_info.unprintable_volumes.at(fil);
        auto expected_volume     = ctx.group_info.filament_volume_map[fil];

        for (int noz = 0; noz < ctx.nozzle_info.nozzle_list.size(); noz++) {
            auto noz_info             = ctx.nozzle_info.nozzle_list[noz];
            int  ext_id               = noz_info.extruder_id;
            auto ext_unprintable_fils = ctx.model_info.unprintable_filaments[ext_id];
            const bool diameter_mismatch = fil < ctx.model_info.selected_nozzle_diameters.size() &&
                !ctx.model_info.selected_nozzle_diameters[fil].empty() &&
                ctx.model_info.selected_nozzle_diameters[fil] != noz_info.diameter;
            if (ext_unprintable_fils.count(fil) > 0 ||
                diameter_mismatch || (expected_volume != nvtHybrid && expected_volume != noz_info.volume_type) ||
                (unprintable_volumes.count(noz_info.volume_type) != 0))
                fil_unplaceable_nozs[fil].insert(noz);
        }
    }

    // 2、存储全局喷嘴匹配结果
    std::unordered_map<int, int> global_uv_match;

    // 3、按挤出机分组处理，每个挤出机单独跑费用流
    for (const auto& [ext_id, ext_nozzles] : ctx.nozzle_info.extruder_nozzle_list) {
        if (ext_nozzles.empty()) continue;

        // 3.1、构建该挤出机的 u_nodes 和 v_nodes
        std::vector<int> u_nodes = ext_nozzles;
        std::vector<int> v_nodes = ext_nozzles;

        // 3.2、构建局部索引映射 (全局喷嘴id -> 局部索引)
        std::unordered_map<int, int> global_to_local;
        for (size_t i = 0; i < ext_nozzles.size(); ++i)
            global_to_local[ext_nozzles[i]] = static_cast<int>(i);

        // 3.3、构建该挤出机的费用矩阵
        std::vector<std::vector<float>>           cost_matrix(u_nodes.size(), std::vector<float>(v_nodes.size(), std::numeric_limits<float>::max()));
        std::unordered_map<int, std::vector<int>> uv_unlink_limits;

        for (size_t local_u = 0; local_u < u_nodes.size(); ++local_u) {
            int           u_node = u_nodes[local_u];
            std::set<int> unlink_v_local;
            auto          u_fils = nozzle_fils[u_node];

            // 收集不可连接的 v_node (转换为局部索引)
            for (auto fil : u_fils) {
                for (auto unplaceable_noz : fil_unplaceable_nozs[fil]) {
                    if (global_to_local.count(unplaceable_noz))
                        unlink_v_local.insert(global_to_local[unplaceable_noz]);
                }
            }
            uv_unlink_limits[static_cast<int>(local_u)].assign(unlink_v_local.begin(), unlink_v_local.end());

            // 3.4、计算费用
            for (size_t local_v = 0; local_v < v_nodes.size(); ++local_v) {
                int   v_node = v_nodes[local_v];
                float cost   = 0;
                if (unlink_v_local.count(static_cast<int>(local_v))) continue;

                std::optional<unsigned int> v_fil_opt = std::nullopt;
                if (nozzles_state.count(v_node))
                    v_fil_opt = nozzles_state.at(v_node);

                if (!v_fil_opt.has_value() || v_fil_opt.value() >= ctx.model_info.filament_info.size()) {
                    cost = 0;
                }
                else {
                    int v_fil = v_fil_opt.value();
                    if (std::find(u_fils.begin(), u_fils.end(), v_fil) != u_fils.end())
                        cost = -1;
                    else {
                        for (auto u_fil : u_fils)
                            cost += ctx.model_info.flush_matrix[ext_id][u_fil][v_fil];
                        if (u_fils.size() > 0)
                            cost /= u_fils.size();
                    }
                }

                cost_matrix[local_u][local_v] = cost;
            }
        }

        // 3.5、使用费用流求解该挤出机的喷嘴匹配
        std::vector<int> local_u_nodes(u_nodes.size());
        std::vector<int> local_v_nodes(v_nodes.size());
        std::iota(local_u_nodes.begin(), local_u_nodes.end(), 0);
        std::iota(local_v_nodes.begin(), local_v_nodes.end(), 0);

        MinFlushFlowSolver solver(cost_matrix, local_u_nodes, local_v_nodes, {}, uv_unlink_limits);
        auto               local_match = solver.solve();

        // 3.6、将局部匹配结果转换为全局匹配
        for (size_t local_u = 0; local_u < u_nodes.size(); ++local_u) {
            int global_u = u_nodes[local_u];
            int local_v  = local_match[static_cast<int>(local_u)];
            if (local_v == MaxFlowGraph::INVALID_ID || local_v < 0 || local_v >= static_cast<int>(v_nodes.size()))
                continue;
            int global_v = v_nodes[local_v];
            global_uv_match[global_u] = global_v;
        }
    }

    // 4、构建新的group_result
    std::vector<int> new_default_filament_nozzle_maps = group.get_layer_filament_nozzle_map(-1);

    for (auto fil : fils) {
        int ori_noz = new_default_filament_nozzle_maps[fil];
        if (global_uv_match.count(ori_noz))
            new_default_filament_nozzle_maps[fil] = global_uv_match[ori_noz];
    }

    auto new_group = MultiNozzleUtils::LayeredNozzleGroupResult::create(
        new_default_filament_nozzle_maps, ctx.nozzle_info.nozzle_list, fils, group.is_handle_nozzle_as_extruder());
    if (!new_group.has_value()) new_group = group;

    return *new_group;
}

// 用于 std::vector<unsigned int> 作为 unordered_map 的 key
struct VectorHash {
    size_t operator()(const std::vector<unsigned int>& v) const {
        size_t seed = v.size();
        for (auto& elem : v) {
            seed ^= std::hash<unsigned int>()(elem) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        }
        return seed;
    }
};

std::vector<FilamentPlanRes> plan_filament_mapping_and_order_by_combo_ranges(
    Print*                                             print,
    const FilamentGroupContext&                        ctx,
    const ToolOrdering::OrderingContext&               order_ctx,
    const FilamentMapMode                              mode,
    const std::vector<std::set<int>>&                  physical_unprintables,
    const std::vector<std::set<int>>&                  geometric_unprintables,
    const std::map<int, std::set<NozzleVolumeType>>&   unprintable_volumes,
    MultiNozzleUtils::NozzleStatusRecorder*            io_nozzle_status = nullptr)
{
    std::vector<FilamentPlanRes> results;

    const auto& layer_fils = ctx.model_info.layer_filaments;
    if (layer_fils.empty()) {
        return results;
    }

    results.resize(layer_fils.size());

    // key: 某一层使用的所有材料id组合 (排序后的vector)
    // value: 具有相同材料组合的连续层区间列表 [(start, end), ...]
    std::unordered_map<std::vector<unsigned int>, std::vector<std::pair<int, int>>, VectorHash> filament_combo_ranges;
    for (int layer_idx = 0; layer_idx < static_cast<int>(layer_fils.size()); ++layer_idx) {
        std::vector<unsigned int> cur_combo = layer_fils[layer_idx];
        std::sort(cur_combo.begin(), cur_combo.end());
        cur_combo.erase(std::unique(cur_combo.begin(), cur_combo.end()), cur_combo.end());
        if (cur_combo.empty())
            continue;

        auto& ranges = filament_combo_ranges[cur_combo];
        if (ranges.empty() || ranges.back().second != layer_idx - 1) {
            ranges.emplace_back(layer_idx, layer_idx);
        } else {
            ranges.back().second = layer_idx;
        }
    }

    std::map<std::pair<int,int>, std::vector<unsigned int>> range_filas_map;
    for (auto& [combo, ranges] : filament_combo_ranges) {
        for (auto & range : ranges)
            range_filas_map[range] = combo;
    }


    std::set<int> used_filaments;   // 收集所有使用的材料set

    // 对每个材料组合的每个连续区间，构建新的 layer_filaments 并调用 get_recommended_filament_maps
    MultiNozzleUtils::NozzleStatusRecorder tool_status;
    if (io_nozzle_status) tool_status = *io_nozzle_status;

    std::vector<int> fil_noz_map(ctx.group_info.total_filament_num, -1);    //全局的材料到喷嘴的映射
    std::unordered_map<int, int> fil_first_nozzle_map;  // 记录每个材料首次使用的喷嘴id (key: 材料id, value: 首次分配的喷嘴id)
    for (auto &[range, combo] : range_filas_map) {
        auto [start_layer, end_layer] = range;
        // 1、构建区间的 layer_filaments
        std::vector<std::vector<unsigned int>> range_layer_fils;
        range_layer_fils.reserve(end_layer - start_layer + 1);
        for (int layer_idx = start_layer; layer_idx <= end_layer; ++layer_idx) { range_layer_fils.push_back(layer_fils[layer_idx]); }
        used_filaments.insert(combo.begin(), combo.end());

        // 2、生成区间分组结果
        auto nozzle_filament_map = tool_status.get_nozzle_filament_map();
        auto group_result = ToolOrdering::get_recommended_filament_maps(print, range_layer_fils, mode, physical_unprintables, geometric_unprintables, unprintable_volumes, nozzle_filament_map);

        // 3、动态调整分组id
        auto new_group_result = refine_groups_by_Nozzle_State(ctx, group_result, nozzle_filament_map);
        //auto new_group_result = group_result;
        auto range_seq_function = [&order_ctx, start_layer_ = start_layer, end_layer_ = end_layer](int layer_idx, std::vector<int> &out_seq) -> bool {
            if (layer_idx <= end_layer_ - start_layer_) {
                int global_idx = start_layer_ + layer_idx;
                return order_ctx.get_custom_seq(global_idx, out_seq);
            }
            return false;
        };

        // 4、区间分组排序
        std::vector<std::vector<unsigned int>> fils_sequences;
        reorder_filaments_for_multi_nozzle_extruder(range_layer_fils.front(), new_group_result, range_layer_fils, ctx.model_info.flush_matrix, range_seq_function,
                                                    &fils_sequences, tool_status);

        // 5、存储区间结果
        for (auto fil_id : fils_sequences.back()) {
            auto noz = new_group_result.get_nozzle_for_filament(fil_id);
            if (noz.has_value()) {
                int noz_id = noz->group_id;
                int ext_id = noz->extruder_id;

                fil_noz_map[fil_id] = noz_id;

                // 记录材料首次使用的喷嘴id（仅首次插入）
                fil_first_nozzle_map.emplace(static_cast<int>(fil_id), noz_id);

                tool_status.set_current_extruder_id(ext_id);
                tool_status.set_nozzle_status(noz_id, fil_id, ext_id);
            }
        }

        assert(fils_sequences.size() == range_layer_fils.size());
        for (size_t layer_id = 0; layer_id < fils_sequences.size(); ++layer_id) {
            int g_layer_id                       = start_layer + static_cast<int>(layer_id);
            results[g_layer_id].fil_nozzle_match = fil_noz_map;
            results[g_layer_id].fil_order        = std::vector<int>(fils_sequences[layer_id].begin(), fils_sequences[layer_id].end());
        }
    }

    // A layer printing no filament at all forms no combo, so it joins no range and keeps the map this
    // result was default-constructed with, which is empty. Give it the mapping the rest of the plate
    // settled on: consumers read the first layer's map as the plate-wide default, and an empty one there
    // leaves every filament unmapped for the whole print.
    for (auto& res : results)
        if (res.fil_nozzle_match.empty())
            res.fil_nozzle_match = fil_noz_map;

    for (auto& res : results){
        for (int fil_id = 0; fil_id < res.fil_nozzle_match.size(); fil_id++){
            auto& noz_id = res.fil_nozzle_match[fil_id];
            if (noz_id == -1)
                noz_id = (used_filaments.count(fil_id) && fil_first_nozzle_map.count(fil_id)) ? fil_first_nozzle_map[fil_id] : 0;
        }
    }

    if (io_nozzle_status) *io_nozzle_status = tool_status;

    return results;
}



// Multi-diameter manual safety net: reject a manual filament -> extruder assignment that disagrees
// with the filament's completed selected diameter. This guards CLI/scripted paths that set filament_map
// directly and bypass the UI drag-drop restriction.
static void validate_manual_diameter_or_throw(const PrintConfig                &print_config,
                                              const std::vector<unsigned int> &used_filaments,
                                              const std::vector<int>          &extruder_map_0based,
                                              bool                             multi_nozzle_diameter_mode)
{
    if (!multi_nozzle_diameter_mode)
        return;

    // The diameters each extruder can print with. The per-slot list is the real hardware where it is
    // authoritative, and it is the only source that follows a nozzle swap: nozzle_diameter stays on the
    // printer preset's value, which on an extruder carrying another nozzle describes nothing. An extruder
    // with several nozzles contributes all of them, and the exact nozzle is picked by the nozzle-level
    // manual grouping path.
    const size_t              extruder_nums = print_config.nozzle_diameter.values.size();
    std::vector<std::set<std::string>> extruder_diameters(extruder_nums);
    if (has_authoritative_per_slot_nozzle_diameters(print_config.handle_hotend_as_extruder, print_config.extruder_nozzle_count.values,
                                                    print_config.extruder_nozzle_diameter.values)) {
        size_t flat = 0;
        for (size_t e = 0; e < print_config.extruder_nozzle_count.values.size(); ++e)
            for (int slot = 0; slot < print_config.extruder_nozzle_count.values[e]; ++slot, ++flat)
                if (e < extruder_nums && flat < print_config.extruder_nozzle_diameter.values.size())
                    extruder_diameters[e].insert(format_diameter_to_str(print_config.extruder_nozzle_diameter.values[flat]));
    }
    for (size_t e = 0; e < extruder_nums; ++e)
        if (extruder_diameters[e].empty())
            extruder_diameters[e].insert(format_diameter_to_str(print_config.nozzle_diameter.values[e]));

    const auto &selected = print_config.filament_diameter_map.values;
    for (auto fid : used_filaments) {
        if (fid >= selected.size() || selected[fid].empty())
            continue;
        const std::string allowed = format_diameter_to_str(string_to_double_decimal_point(selected[fid].c_str()));
        if (fid >= extruder_map_0based.size())
            continue;
        const int e = extruder_map_0based[fid];
        if (e < 0 || e >= (int) extruder_nums)
            continue;
        if (extruder_diameters[e].count(allowed) == 0)
            throw Slic3r::RuntimeError(_L("Filament assigned to a nozzle of incompatible diameter. Please regroup so each "
                                          "filament stays on a nozzle whose diameter it supports."));
    }
}

MultiNozzleUtils::LayeredNozzleGroupResult ToolOrdering::get_recommended_filament_maps(Print                                           *print,
                                                                                     const std::vector<std::vector<unsigned int>> &layer_filaments,
                                                                                     const FilamentMapMode                         mode,
                                                                                     const std::vector<std::set<int>>             &physical_unprintables,
                                                                                     const std::vector<std::set<int>>             &geometric_unprintables,
                                                                                     const std::map<int, std::set<NozzleVolumeType>>   &unprintable_volumes,
                                                                                     const std::unordered_map<int, int>& nozzle_status)
{
    using namespace FilamentGroupUtils;
    using namespace MultiNozzleUtils;
    using namespace GroupReorder;

    if (!print || layer_filaments.empty())
        return LayeredNozzleGroupResult();

    const auto& print_config = print->config();
    const bool multi_diameter_mode = multi_nozzle_diameter_mode_enabled(print->full_print_config());
    size_t filament_nums = print_config.filament_colour.values.size();
    size_t extruder_nums = print_config.nozzle_diameter.values.size();
    auto used_filaments = collect_sorted_used_filaments(layer_filaments);
    bool has_multiple_nozzle = std::any_of(
        print_config.extruder_max_nozzle_count.values.begin(),
        print_config.extruder_max_nozzle_count.values.end(),
        [](int v) { return v>1;});
    bool has_multiple_extruder = extruder_nums > 1;
    bool single_ext_multi_nozzle = is_single_ext_multi_nozzle(print_config);

    // N1X fmmManual stores only AMS/fixed grouping; the backend assigns concrete compatible nozzles.
    // fmmNozzleManual remains an explicit filament -> logical nozzle map.
    auto build_manual_map_or_throw = [&](FilamentGroupContext& context) -> std::vector<int> {
        int ams_idx = get_effective_ams_nozzle_idx(print_config);
        if (ams_idx < 0 || ams_idx >= static_cast<int>(context.nozzle_info.nozzle_list.size()) ||
            !context.nozzle_info.nozzle_list[ams_idx].installed)
            ams_idx = -1;
        int ams_cap = ams_idx >= 0 ? static_cast<int>(used_filaments.size()) : 0;
        auto map = build_manual_nozzle_map(print_config, context.nozzle_info.nozzle_list, used_filaments,
                                           mode, ams_idx, ams_cap, filament_nums);
        if (map.empty())
            throw Slic3r::RuntimeError(_L("Nozzle assignment error: no compatible fixed nozzle is available for the fixed filament group. Please check the nozzle setup or regroup."));
        return map;
    };

    auto nozzle_list = build_default_nozzle_list(print_config, extruder_nums);

    // 处理非H2C的手动模式，此时可以直接退出
    if (mode == FilamentMapMode::fmmManual && !has_multiple_nozzle){
        auto manual_filament_map = print_config.filament_map.values;
        std::transform(manual_filament_map.begin(), manual_filament_map.end(), manual_filament_map.begin(), [](int v) { return v - 1; });
        validate_manual_diameter_or_throw(print_config, used_filaments, manual_filament_map, multi_diameter_mode);
        auto result = LayeredNozzleGroupResult::create(manual_filament_map, nozzle_list, used_filaments, print_config.handle_hotend_as_extruder);
        return result ? *result : LayeredNozzleGroupResult();
    }


    if (mode == FilamentMapMode::fmmNozzleManual && has_multiple_nozzle) {
        auto context = build_filament_group_context(
            print, layer_filaments, physical_unprintables, geometric_unprintables, unprintable_volumes, mode, nozzle_status);

        std::vector<int> ret;
        // Auto flow calibration pins each filament to the nozzle it calibrates through filament_nozzle_map.
        if (single_ext_multi_nozzle && multi_diameter_mode &&
            print->calib_params().mode != CalibMode::Calib_Auto_PA_Line) {
            // Assign from the user's per-filament (diameter, flow) rather than copying
            // filament_nozzle_map: that map is built in the filament panel against physical slots only,
            // so several same-spec filaments all point at one nozzle and end up charged flush against
            // each other. build_filament_group_context() has already padded a capacity-1 virtual slot
            // for each such filament, and same-spec slots are interchangeable because a virtual slot
            // inherits its source's diameter and flow -- so a plain queue assignment is optimal here and
            // leaves one filament per slot, i.e. zero intra-nozzle flush.
            const auto      &nozzles   = context.nozzle_info.nozzle_list;
            std::vector<int> remaining = context.nozzle_info.per_nozzle_capacity;
            remaining.resize(nozzles.size(), 0);
            const int ams_idx = get_effective_ams_nozzle_idx(print_config);

            ret.assign(filament_nums, 0);
            for (auto fil : used_filaments) {
                const std::string diameter = fil < context.model_info.selected_nozzle_diameters.size()
                    ? context.model_info.selected_nozzle_diameters[fil] : std::string();
                const int         volume   = fil < context.group_info.filament_volume_map.size()
                    ? context.group_info.filament_volume_map[fil] : (int)(NozzleVolumeType::nvtHybrid);

                auto fits = [&](int noz) {
                    const auto &nozzle = nozzles[noz];
                    if (!nozzle.installed || remaining[noz] <= 0)
                        return false;
                    if (multi_diameter_mode && !diameter.empty() && nozzle.diameter != diameter)
                        return false;
                    return volume == (int)(NozzleVolumeType::nvtHybrid) || (int)(nozzle.volume_type) == volume;
                };

                // Two passes so the AMS nozzle is only taken once the single-filament slots of that spec
                // are used up: filaments sharing the AMS nozzle really do flush against each other.
                int chosen = -1;
                for (int noz = 0; noz < static_cast<int>(nozzles.size()) && chosen < 0; ++noz)
                    if (noz != ams_idx && fits(noz))
                        chosen = noz;
                if (chosen < 0 && ams_idx >= 0 && ams_idx < static_cast<int>(nozzles.size()) && fits(ams_idx))
                    chosen = ams_idx;
                if (chosen < 0)
                    throw Slic3r::RuntimeError(_L("Nozzle assignment error: no nozzle matches the diameter and flow selected for one of the filaments. Please check the nozzle setup."));

                ret[fil] = chosen;
                remaining[chosen] -= 1;
            }
        } else {
            const auto& user_nozzle_map = print_config.filament_nozzle_map.values;
            const int   nozzle_cnt      = static_cast<int>(context.nozzle_info.nozzle_list.size());
            ret.assign(filament_nums, 0);
            for (auto fil : used_filaments) {
                if (fil >= user_nozzle_map.size() || user_nozzle_map[fil] < 0 || user_nozzle_map[fil] >= nozzle_cnt)
                    throw Slic3r::RuntimeError(_L("Nozzle assignment error: invalid per-filament nozzle map. Please check the nozzle setup or regroup."));
                const int nozzle_id = user_nozzle_map[fil];
                if (!context.nozzle_info.nozzle_list[nozzle_id].installed)
                    throw Slic3r::RuntimeError(_L("Nozzle assignment error: per-filament nozzle map points to an empty or unavailable nozzle."));
                const std::string &diameter = context.model_info.selected_nozzle_diameters[fil];
                if (multi_diameter_mode && !diameter.empty() && context.nozzle_info.nozzle_list[nozzle_id].diameter != diameter)
                    throw Slic3r::RuntimeError(_L("Nozzle assignment error: no nozzle matches the diameter and flow selected for one of the filaments. Please check the nozzle setup."));
                ret[fil] = nozzle_id;
            }
        }
        auto result_opt = LayeredNozzleGroupResult::create(ret, context.nozzle_info.nozzle_list, used_filaments, print_config.handle_hotend_as_extruder);
        if (result_opt)
            return *result_opt;
        return LayeredNozzleGroupResult();
    }

    int master_extruder_id = print_config.master_extruder_id.value - 1;
    std::vector<int> ret(filament_nums, master_extruder_id);

    if(has_multiple_extruder || has_multiple_nozzle){
        auto context = build_filament_group_context(
            print,layer_filaments,physical_unprintables,geometric_unprintables, unprintable_volumes, mode, nozzle_status);

        if (has_multiple_nozzle) {
            if (single_ext_multi_nozzle) {
                if (mode == FilamentMapMode::fmmManual) {
                    ret = build_manual_map_or_throw(context);
                } else if (mode == FilamentMapMode::fmmAutoForMatch) {
                    ret = calc_filament_group_for_nozzle_match(context);
                } else {
                    // Single-extruder multi-nozzle auto: unified FilamentGroup with per-nozzle capacity.
                    FilamentGroup fg(context);
                    ret = fg.calc_filament_group();
                }
            }
            else if(mode == FilamentMapMode::fmmManual){
                auto manual_filament_map = print_config.filament_map.values;
                std::transform(manual_filament_map.begin(), manual_filament_map.end(), manual_filament_map.begin(), [](int v) { return v - 1; });
                ret = calc_filament_group_for_manual_multi_nozzle(manual_filament_map,context);
            }
            else if(mode == FilamentMapMode::fmmAutoForMatch){
                ret = calc_filament_group_for_match_multi_nozzle(context);
            }
            else{
                FilamentGroup fg(context);
                ret = fg.calc_filament_group();
            }
            auto result_opt = LayeredNozzleGroupResult::create(ret, context.nozzle_info.nozzle_list, used_filaments, print_config.handle_hotend_as_extruder);
            if (!result_opt) return LayeredNozzleGroupResult();
            auto result = *result_opt;
            // Manual-mode extruder validation only applies to the virtual-extruder model; the
            // single-extruder multi-nozzle model uses one real extruder (filament_map stays all-1,
            // AMS/fixed is a nozzle-level constraint).
            if (mode == FilamentMapMode::fmmManual && !single_ext_multi_nozzle) {
                auto result_map = result.get_extruder_map();
                for (auto fid : used_filaments) {
                    if (result_map[fid] != print_config.filament_map.values[fid] - 1) {
                        throw Slic3r::RuntimeError(_L("Group error in manual mode. Please check nozzle count or regroup."));
                    }
                }
                validate_manual_diameter_or_throw(print_config, used_filaments, result_map, multi_diameter_mode);
            }
            return result;
        } else {
            FilamentGroup fg(context);
            fg.get_custom_seq = create_custom_seq_function(print_config, false);
            ret = fg.calc_filament_group();
        }
    }

    auto result_opt = LayeredNozzleGroupResult::create(ret, nozzle_list, used_filaments, print_config.handle_hotend_as_extruder);
    return result_opt ? *result_opt : LayeredNozzleGroupResult();
}

FilamentChangeStats ToolOrdering::get_filament_change_stats(FilamentChangeMode mode) const
{
    switch (mode)
    {
    case Slic3r::ToolOrdering::SingleExt:
        return m_stats_by_single_extruder;
    case Slic3r::ToolOrdering::MultiExtBest:
        return m_stats_by_multi_extruder_best;
    case Slic3r::ToolOrdering::MultiExtCurr:
        return m_stats_by_multi_extruder_curr;
    default:
        break;
    }
    return m_stats_by_single_extruder;
}


void ToolOrdering::calculate_and_store_statistics(const PrintConfig                              &print_config,
                                                  const MultiNozzleUtils::LayeredNozzleGroupResult &grouping_result,
                                                  const LayerData                                &layer_data,
                                                  const OrderingContext                          &ordering_context,
                                                  const std::vector<FlushMatrix>                 &nozzle_flush_mtx,
                                                  const std::vector<std::vector<unsigned int>>   &filament_sequences)
{
    size_t extruder_num = print_config.nozzle_diameter.values.size();

    auto curr_flush_info = calc_filament_change_info_by_toolorder(print_config, grouping_result, nozzle_flush_mtx, filament_sequences);

    if (extruder_num <= 1) {
        m_stats_by_single_extruder = curr_flush_info;
    } else {
        m_stats_by_multi_extruder_curr = curr_flush_info;
        if (print_config.filament_map_mode == fmmAutoForFlush) m_stats_by_multi_extruder_best = curr_flush_info;
    }

    // 多喷嘴时，计算单挤出机与最优分组下（如果需要）的信息
    if (extruder_num > 1) {
        {
            std::vector<std::vector<unsigned int>> single_extruder_sequences;
            std::vector<int>                       maps_without_group(print_config.filament_colour.size(), 0);

            MultiNozzleUtils::NozzleInfo tmp;
            tmp.diameter    = print_config.nozzle_diameter.get_at(0);
            tmp.group_id    = 0;
            tmp.extruder_id = 0;
            tmp.volume_type = NozzleVolumeType::nvtStandard;

            auto result_opt = MultiNozzleUtils::LayeredNozzleGroupResult::create(maps_without_group, {tmp}, layer_data.used_filaments, false);
            if (!result_opt) return;
            auto result = *result_opt;

            reorder_filaments_for_multi_nozzle_extruder(ordering_context.filament_lists, result, layer_data.layer_filaments, nozzle_flush_mtx, ordering_context.get_custom_seq,
                                                        &single_extruder_sequences);
            m_stats_by_single_extruder = calc_filament_change_info_by_toolorder(print_config, result, nozzle_flush_mtx, single_extruder_sequences);
        }

        if (print_config.filament_map_mode != fmmAutoForFlush) {
            std::vector<std::vector<unsigned int>> best_seq;

            // 如果支持选料器
            if (m_print->is_dynamic_group_reorder()) {
                auto grouping_context = GroupReorder::build_filament_group_context(m_print, layer_data.layer_filaments, layer_data.physical_unprintables,
                                                                                   layer_data.geometric_unprintables, layer_data.filament_unprintable_volumes, FilamentMapMode::fmmAutoForFlush,
                                                                                   m_initial_nozzle_status.get_nozzle_filament_map());

                MultiNozzleUtils::NozzleStatusRecorder best_nozzle_status = m_initial_nozzle_status;
                auto dynamic_plan_res = plan_filament_mapping_and_order_by_combo_ranges(m_print, grouping_context, ordering_context, FilamentMapMode::fmmAutoForFlush,
                                                                                layer_data.physical_unprintables, layer_data.geometric_unprintables, layer_data.filament_unprintable_volumes,
                                                                                &best_nozzle_status);

                std::vector<std::vector<int>> nozzle_map_per_layer;
                for (auto &res : dynamic_plan_res) {
                    best_seq.emplace_back(cast<unsigned int>(res.fil_order));
                    nozzle_map_per_layer.emplace_back(res.fil_nozzle_match);
                }

                auto result = MultiNozzleUtils::LayeredNozzleGroupResult::create(nozzle_map_per_layer, grouping_context.nozzle_info.nozzle_list,
                                                                                 layer_data.used_filaments, filament_sequences,
                                                                                 print_config.handle_hotend_as_extruder);

                if (result)
                    m_stats_by_multi_extruder_best = calc_filament_change_info_by_toolorder(print_config, *result, nozzle_flush_mtx, best_seq);
            }
            else {
                auto group_result_auto = get_recommended_filament_maps(m_print, layer_data.layer_filaments, fmmAutoForFlush, layer_data.physical_unprintables,
                                                                       layer_data.geometric_unprintables, layer_data.filament_unprintable_volumes);

                reorder_filaments_for_multi_nozzle_extruder(ordering_context.filament_lists, group_result_auto, layer_data.layer_filaments, nozzle_flush_mtx,
                                                            ordering_context.get_custom_seq, &best_seq);

                m_stats_by_multi_extruder_best = calc_filament_change_info_by_toolorder(print_config, group_result_auto, nozzle_flush_mtx, best_seq);
            }

        }
    }
}

ToolOrdering::LayerData ToolOrdering::collect_layer_and_unprintable_data()
{
    LayerData data;

    // 收集层信息
    for (auto& lt : m_layer_tools) {
        data.layer_filaments.emplace_back(lt.extruders);
    }

    data.used_filaments = collect_sorted_used_filaments(data.layer_filaments);

    data.geometric_unprintables = m_print->get_geometric_unprintable_filaments();

    const auto &is_mixed  = m_print->config().filament_is_mixed.values;
    const auto &comp_strs = m_print->config().filament_mixed_components.values;
    if (has_any_mixed_filament(is_mixed))
        expand_mixed_slots_in_unprintables(data.geometric_unprintables, is_mixed, comp_strs);

    data.physical_unprintables = m_print->get_physical_unprintable_filaments(data.used_filaments);
    data.filament_unprintable_volumes = m_print->get_filament_unprintable_flow(data.used_filaments);

    return data;
}



ToolOrdering::OrderingContext ToolOrdering::prepare_ordering_context(const PrintConfig& print_config, bool reorder_first_layer){
    using namespace GroupReorder;
    OrderingContext context;
    size_t filament_nums = print_config.filament_colour.size();

    context.filament_lists.resize(filament_nums);
    std::iota(context.filament_lists.begin(), context.filament_lists.end(), 0);

    std::vector<unsigned int> first_layer_filaments;
    if(!m_layer_tools.empty())
        first_layer_filaments = m_layer_tools[0].extruders;

    context.get_custom_seq = create_custom_seq_function(print_config, !reorder_first_layer, first_layer_filaments);

    {
        bool has_multi_nozzle = std::any_of(
            print_config.extruder_max_nozzle_count.values.begin(),
            print_config.extruder_max_nozzle_count.values.end(),
            [](auto v){ return v>1;});
        context.support_multi_nozzle = has_multi_nozzle &&
            (print_config.handle_hotend_as_extruder || print_config.nozzle_diameter.values.size() > 1);
    }

    context.support_dynamic_map = print_config.enable_filament_dynamic_map.value;
    context.lookahead           = tool_order_lookahead(print_config);

    return context;
}


std::vector<unsigned int> mixed_component_order(const std::vector<unsigned int>                   &extruders,
                                                       const std::vector<LayerTools::MixedSubLayerGroup> &groups)
{
    // Build a set of the layer's extruders for fast lookup.
    std::set<unsigned int> ext_set(extruders.begin(), extruders.end());

    // 1. Build DAG from mixed group constraints.
    //    For each group [c0, c1, c2, ...], add edges c0->c1, c1->c2, ...
    //    Only between components that are both present in extruders.
    //    Use an edge set to avoid duplicate edges inflating in-degree.
    std::map<unsigned int, std::vector<unsigned int>> adj;
    std::map<unsigned int, int> in_degree;
    std::set<std::pair<unsigned int, unsigned int>> edge_set;

    for (unsigned int ext : extruders)
        in_degree[ext] = 0;

    for (const auto &grp : groups) {
        for (size_t i = 0; i + 1 < grp.components_0based.size(); ++i) {
            unsigned int a = grp.components_0based[i];
            unsigned int b = grp.components_0based[i + 1];
            if (!ext_set.count(a) || !ext_set.count(b))
                continue;
            if (edge_set.insert({a, b}).second) {
                adj[a].push_back(b);
                in_degree[b] += 1;
            }
        }
    }

    // 2. Record original position (from flush optimizer) as priority.
    std::map<unsigned int, size_t> orig_pos;
    for (size_t i = 0; i < extruders.size(); ++i)
        orig_pos[extruders[i]] = i;

    // 3. Kahn's topological sort with priority queue (prefer original position).
    auto cmp = [&orig_pos](unsigned int lhs, unsigned int rhs) {
        return orig_pos[lhs] > orig_pos[rhs]; // min-heap by orig_pos
    };
    std::priority_queue<unsigned int, std::vector<unsigned int>, decltype(cmp)> pq(cmp);

    for (unsigned int ext : extruders) {
        if (in_degree[ext] == 0)
            pq.push(ext);
    }

    std::vector<unsigned int> ordered;
    ordered.reserve(extruders.size());
    while (!pq.empty()) {
        unsigned int ext = pq.top();
        pq.pop();
        ordered.push_back(ext);
        if (auto it = adj.find(ext); it != adj.end()) {
            for (unsigned int next : it->second) {
                if (--in_degree[next] == 0)
                    pq.push(next);
            }
        }
    }

    // Safety: if topological sort didn't produce all elements, keep original order.
    if (ordered.size() != extruders.size())
        ordered = extruders;

    // 4. Verify: every mixed group's component order is preserved as subsequence.
    for (const auto &grp : groups) {
        size_t prev_pos = 0;
        bool valid = true;
        for (unsigned int c : grp.components_0based) {
            if (!ext_set.count(c))
                continue;
            auto it = std::find(ordered.begin() + prev_pos, ordered.end(), c);
            if (it == ordered.end()) { valid = false; break; }
            prev_pos = (it - ordered.begin()) + 1;
        }
        assert(valid && "enforce_mixed_component_order: mixed group subsequence violated");
        (void)valid;
    }

    return ordered;
}

bool tool_order_lookahead_requested(const PrintConfig &config)
{
    // One extruder (per-layer nozzle mapping needs more, so it never applies here) whose hotends are the
    // tools, so the tool order is planned per nozzle.
    return config.tool_order_lookahead.value != ToolOrderLookaheadMode::Off && is_single_ext_multi_nozzle(config);
}

ToolOrderLookahead make_tool_order_lookahead(const PrintConfig &config, bool has_wipe_tower, const std::vector<size_t> &mixed_layers)
{
    ToolOrderLookahead lookahead;
    if (!tool_order_lookahead_requested(config))
        return lookahead;
    lookahead.fixed_layers = mixed_layers;
    switch (config.tool_order_lookahead.value) {
    case ToolOrderLookaheadMode::Off: return lookahead; // excluded by tool_order_lookahead_requested; listed for -Wswitch
    case ToolOrderLookaheadMode::Balanced: lookahead.priority = ToolOrderPriority::Balanced; break;
    case ToolOrderLookaheadMode::LeastWaste: lookahead.priority = ToolOrderPriority::LeastWaste; break;
    case ToolOrderLookaheadMode::FewestChanges: lookahead.priority = ToolOrderPriority::FewestChanges; break;
    }
    lookahead.enabled = true;
    // On these printers every hotend is its own extruder to the wipe tower. The look-ahead only acts with
    // one nozzle per used filament (tool_order_lookahead_applies), so every change swaps the nozzle and the
    // tower primes the incoming filament's filament-change volume and rams the outgoing filament's
    // filament_change_length, never the _nc variants (WipeTower::plan_toolchange, is_need_ramming). If the
    // look-ahead is ever widened to shared nozzles, these costs must follow. Without a tower every change
    // counts the same.
    if (has_wipe_tower)
        for (unsigned int filament = 0; filament < config.filament_colour.values.size(); ++filament) {
            lookahead.costs.into.emplace_back(Print::tower_prime_volumes(config, filament).first);
            lookahead.costs.out_of.emplace_back(Print::tower_ramming_volume(config, filament));
        }
    return lookahead;
}

ToolOrderLookahead ToolOrdering::tool_order_lookahead(const PrintConfig &print_config) const
{
    // The scans below (layers, wipe tower) are only worth it when the option can act.
    if (!tool_order_lookahead_requested(print_config))
        return {};
    std::vector<size_t> mixed_layers;
    for (size_t layer = 0; layer < m_layer_tools.size(); ++layer)
        if (!m_layer_tools[layer].mixed_sub_layer_groups.empty())
            mixed_layers.emplace_back(layer);
    return make_tool_order_lookahead(print_config, m_print && m_print->has_wipe_tower(), mixed_layers);
}

std::vector<std::vector<unsigned int>> ToolOrdering::execute_filament_ordering(
    const PrintConfig* print_config,
    const MultiNozzleUtils::LayeredNozzleGroupResult& grouping_result,
    const LayerData& layer_data,
    const OrderingContext& ordering_context,
    const std::vector<FlushMatrix>& nozzle_flush_mtx)
{
    std::vector<std::vector<unsigned int>> filament_sequences;
    if(ordering_context.support_multi_nozzle){
        reorder_filaments_for_multi_nozzle_extruder(
            ordering_context.filament_lists,
            grouping_result,
            layer_data.layer_filaments,
            nozzle_flush_mtx,
            ordering_context.get_custom_seq,
            &filament_sequences
        );
        // Mixed-filament layers get their final order now (it is applied again later and does not change
        // then), so the look-ahead plans the layers around them against their real first and last tool.
        if (ordering_context.lookahead.enabled)
            for (size_t layer : ordering_context.lookahead.fixed_layers)
                if (layer < filament_sequences.size() && layer < m_layer_tools.size())
                    filament_sequences[layer] = mixed_component_order(filament_sequences[layer], m_layer_tools[layer].mixed_sub_layer_groups);
        if (apply_tool_order_lookahead(filament_sequences, grouping_result, layer_data.layer_filaments, ordering_context.get_custom_seq,
                                       ordering_context.lookahead) == ToolOrderLookaheadResult::NotApplicable)
            BOOST_LOG_TRIVIAL(debug) << "Tool order look-ahead is not applied: it needs all used filaments on one extruder, each with its own nozzle.";
    }
    else{
        reorder_filaments_for_minimum_flush_volume(
            ordering_context.filament_lists,
            grouping_result.get_extruder_map(true),
            layer_data.layer_filaments,
            nozzle_flush_mtx,
            ordering_context.get_custom_seq,
            &filament_sequences
        );
    }
    return filament_sequences;
}

static double snap_to_simple_fraction(double r, int max_denom = 10)
{
    double best_r = r;
    double best_err = 1.0;
    for (int q = 1; q <= max_denom; ++q) {
        int p = (int)std::round(r * q);
        if (p < 0) p = 0;
        if (p > q) p = q;
        double candidate = (double)p / q;
        double err = std::abs(candidate - r);
        if (err < best_err) {
            best_err = err;
            best_r = candidate;
        }
    }
    return best_r;
}

void ToolOrdering::resolve_mixed_filaments(const PrintConfig &config)
{
    const auto &is_mixed = config.filament_is_mixed.values;
    const auto &comp_strs = config.filament_mixed_components.values;
    const auto &ratio_strs = config.filament_mixed_sublayer_ratios.values;

    // Capture mixed slots that actually appear on layers before they are expanded to
    // physical components. Assigned-but-unused mixed slots never enter layer_tools.
    m_used_mixed_filaments.clear();
    m_directly_used_filaments.clear();
    if (has_any_mixed_filament(is_mixed)) {
        std::set<unsigned int> used;
        for (const LayerTools &lt : m_layer_tools)
            for (unsigned int ext : lt.extruders)
                if (ext < is_mixed.size() && is_mixed[ext])
                    used.insert(ext);
        m_used_mixed_filaments.assign(used.begin(), used.end());
    }
    {
        std::set<unsigned int> direct;
        for (const LayerTools &lt : m_layer_tools)
            for (unsigned int ext : lt.extruders)
                if (ext >= is_mixed.size() || !is_mixed[ext])
                    direct.insert(ext);
        m_directly_used_filaments.assign(direct.begin(), direct.end());
    }

    if (!has_any_mixed_filament(is_mixed))
        return;

    const bool sublayer_enabled = config.enable_mixed_color_sublayer.value;

    struct SlotInfo {
        std::vector<unsigned int> components; // 1-based
        std::vector<double>       ratios;
        std::vector<long long>    accum;     // deficit accumulator (integer, unit: 1e-6 mm)
    };
    std::vector<SlotInfo> slots(is_mixed.size());
    for (size_t i = 0; i < is_mixed.size(); ++i) {
        if (!is_mixed[i])
            continue;
        slots[i].components = parse_mixed_components(i < comp_strs.size() ? comp_strs[i] : "");
        if (slots[i].components.size() < 2) {
            slots[i].components.clear();
            continue;
        }
        for (unsigned int cid : slots[i].components) {
            unsigned int idx0 = cid - 1;
            if (idx0 >= is_mixed.size() || (idx0 < is_mixed.size() && is_mixed[idx0])) {
                slots[i].components.clear();
                break;
            }
        }
        if (slots[i].components.empty())
            continue;
        slots[i].ratios = parse_mixed_ratios(
            i < ratio_strs.size() ? ratio_strs[i] : "", slots[i].components.size());
        if (!sublayer_enabled) {
            for (double &r : slots[i].ratios)
                r = snap_to_simple_fraction(r);
            double sum = 0;
            for (double r : slots[i].ratios) sum += r;
            if (sum > 0)
                for (double &r : slots[i].ratios) r /= sum;
        }
        slots[i].accum.assign(slots[i].components.size(), 0LL);
    }

    // Parse gradient settings per slot
    const auto &gradient_flags = config.filament_mixed_gradient.values;
    const auto &gradient_range_strs = config.filament_mixed_gradient_range.values;
    const auto &gradient_curve_strs = config.filament_mixed_gradient_curve.values;
    struct GradientInfo {
        double        start = 0.10;
        double        end_val = 0.90;
        GradientCurve curve;  // empty -> use linear (start, end_val); non-empty wins
    };
    std::vector<bool> is_gradient(is_mixed.size(), false);
    std::vector<GradientInfo> gradient_info(is_mixed.size());
    for (size_t i = 0; i < is_mixed.size(); ++i) {
        if (!is_mixed[i] || slots[i].components.size() != 2)
            continue;
        if (i >= gradient_flags.size() || !gradient_flags[i])
            continue;
        is_gradient[i] = true;
        if (i < gradient_range_strs.size() && !gradient_range_strs[i].empty()) {
            CNumericLocalesSetter c_locale_setter;
            float v0 = 0, v1 = 0;
            if (std::sscanf(gradient_range_strs[i].c_str(), "%f,%f", &v0, &v1) == 2 &&
                v0 > 0 && v0 < 1.0 && v1 > 0 && v1 < 1.0) {
                gradient_info[i].start   = v0;
                gradient_info[i].end_val = v1;
            }
        }
        if (i < gradient_curve_strs.size() && !gradient_curve_strs[i].empty())
            gradient_info[i].curve = parse_gradient_curve(gradient_curve_strs[i]);
    }

    // Pass 1: identify continuous runs for each gradient slot (Per-Run).
    // A "run" is a maximal sequence of consecutive layers where the slot appears.
    struct GradientRunInfo {
        std::vector<size_t> run_lengths;
        int                 current_run = -1;
        size_t              current_idx = 0;
        bool                prev_appeared = false;
        bool                last_absent_was_relevant = false;
    };
    std::map<unsigned int, GradientRunInfo> gradient_runs;
    for (size_t i = 0; i < is_mixed.size(); ++i)
        if (is_gradient[i]) gradient_runs[static_cast<unsigned int>(i)] = {};

    // Build per-slot sets of all layer indices where any slot-owning object has
    // actual extrusion. Used by gradient run detection (a gap is real only if the
    // slot is absent while one of its objects prints something) and by calc_slot_lh
    // to keep prev_relevant_z_for_slot current across genuine material gaps.
    // Layers where the slot is swallowed by its own adaptive band are excluded: the
    // slot is still being printed there, whatever other nozzles emit on that layer.
    auto find_swallowed = [](const auto &swallowed_map, unsigned int slot, const auto &key) -> const std::set<size_t> * {
        auto slot_it = swallowed_map.find(slot);
        if (slot_it == swallowed_map.end())
            return nullptr;
        auto key_it = slot_it->second.find(key);
        return key_it == slot_it->second.end() ? nullptr : &key_it->second;
    };
    auto relevant_layers = [](const std::vector<size_t> &layers, const std::set<size_t> *swallowed) {
        std::set<size_t> out;
        for (size_t li : layers)
            if (swallowed == nullptr || !swallowed->count(li))
                out.insert(li);
        return out;
    };
    std::map<unsigned int, std::set<size_t>> slot_relevant_layers;
    for (auto &[slot_idx, obj_map] : m_mixed_object_layers) {
        for (auto &[obj, _] : obj_map) {
            auto it = m_object_all_layer_indices.find(obj);
            if (it != m_object_all_layer_indices.end()) {
                const std::set<size_t> relevant =
                    relevant_layers(it->second, find_swallowed(m_mixed_swallowed_layers, slot_idx, obj));
                slot_relevant_layers[slot_idx].insert(relevant.begin(), relevant.end());
            }
        }
    }

    if (!gradient_runs.empty()) {
        for (size_t li = 0; li < m_layer_tools.size(); ++li) {
            if (li == 0) continue;
            const auto &lt = m_layer_tools[li];
            for (auto &[slot, run] : gradient_runs) {
                bool here = std::find(lt.extruders.begin(), lt.extruders.end(), slot) != lt.extruders.end();
                if (here) {
                    bool real_gap = false;
                    if (!run.prev_appeared && !run.run_lengths.empty()) {
                        real_gap = run.last_absent_was_relevant;
                    }
                    if (run.run_lengths.empty() || real_gap)
                        run.run_lengths.push_back(0);
                    run.run_lengths.back()++;
                    run.last_absent_was_relevant = false;
                } else if (!run.run_lengths.empty()) {
                    auto rel_it = slot_relevant_layers.find(slot);
                    if (rel_it != slot_relevant_layers.end() && rel_it->second.count(li))
                        run.last_absent_was_relevant = true;
                }
                run.prev_appeared = here;
            }
        }
        for (auto &[slot, run] : gradient_runs) {
            run.current_run = -1;
            run.current_idx = 0;
            run.prev_appeared = false;
            run.last_absent_was_relevant = false;
        }
    }

    // Per-object gradient: pre-compute per-object runs (respecting Z gaps within each object).
    struct PerObjRunState {
        std::vector<size_t> run_start_offsets; // index into layer_indices where each run starts
        std::vector<size_t> run_lengths;
        int                 current_run = -1;
        size_t              current_idx = 0;
    };

    // Detect whether a gap between two consecutive gradient-slot appearances is a
    // real run break. A gap is real only if the object has extrusion inside the gap
    // that does NOT use the gradient slot (i.e. the slot was genuinely absent).
    // Uses lower_bound to skip global indices that don't belong to the object.
    auto has_real_gap = [](size_t prev_idx, size_t cur_idx,
                           const std::set<size_t>& obj_set,
                           const std::set<size_t>& slot_set) -> bool {
        for (auto it = obj_set.lower_bound(prev_idx + 1);
             it != obj_set.end() && *it < cur_idx; ++it) {
            if (!slot_set.count(*it))
                return true;
        }
        return false;
    };

    // Segment a sorted list of layer indices into runs, using has_real_gap to decide
    // where to break.  Shared by the per-object and per-volume paths below.
    auto segment_runs = [&](const std::vector<size_t>& layer_indices,
                            const std::set<size_t>& obj_set,
                            const std::set<size_t>& slot_set) -> PerObjRunState {
        PerObjRunState st;
        for (size_t i = 0; i < layer_indices.size(); ++i) {
            bool new_run = (i == 0) ||
                           has_real_gap(layer_indices[i - 1], layer_indices[i], obj_set, slot_set);
            if (new_run) {
                st.run_start_offsets.push_back(i);
                st.run_lengths.push_back(0);
            }
            st.run_lengths.back()++;
        }
        return st;
    };

    std::map<unsigned int, std::map<const PrintObject*, PerObjRunState>> per_obj_runs;
    for (auto &[slot, obj_map] : m_mixed_object_layers) {
        if (slot >= is_gradient.size() || !is_gradient[slot])
            continue;
        for (auto &[obj, layer_indices] : obj_map) {
            sort_remove_duplicates(layer_indices);
            // Erase layer 0 — this mutation is also relied upon by the Pass 2 binary_search below.
            if (!layer_indices.empty() && layer_indices.front() == 0)
                layer_indices.erase(layer_indices.begin());

            const std::set<size_t> all_obj_set = relevant_layers(
                m_object_all_layer_indices[obj], find_swallowed(m_mixed_swallowed_layers, slot, obj));
            std::set<size_t> grad_set(layer_indices.begin(), layer_indices.end());

            per_obj_runs[slot][obj] = segment_runs(layer_indices, all_obj_set, grad_set);
        }
    }

    // Per-volume gradient: mirror the per-object run-segmentation logic above for
    // m_gradient_volume_layers. When per_part_gradient is off (or no qualifying volume exists),
    // m_gradient_volume_layers is empty and per_vol_runs ends up empty too — so all subsequent
    // checks of `per_vol_runs.find(slot) != end()` will fail and the legacy per-object path
    // remains the only path taken.
    using VolumeKey = LayerTools::MixedSubLayerGroup::VolumeKey;
    std::map<unsigned int, std::map<VolumeKey, PerObjRunState>> per_vol_runs;
    for (auto &[slot, vol_map] : m_gradient_volume_layers) {
        if (slot >= is_gradient.size() || !is_gradient[slot])
            continue;
        for (auto &[vkey, layer_indices] : vol_map) {
            sort_remove_duplicates(layer_indices);
            if (!layer_indices.empty() && layer_indices.front() == 0)
                layer_indices.erase(layer_indices.begin());

            const std::set<size_t> all_obj_set = relevant_layers(
                m_object_all_layer_indices[vkey.obj], find_swallowed(m_gradient_volume_swallowed_layers, slot, vkey));
            std::set<size_t> vol_grad_set(layer_indices.begin(), layer_indices.end());

            per_vol_runs[slot][vkey] = segment_runs(layer_indices, all_obj_set, vol_grad_set);
        }
    }
    // Pass 2: resolve per layer
    coordf_t prev_print_z = 0.;
    // Track last print_z per mixed slot so that layer height is computed from the
    // slot's own previous appearance, not from a global Z that may include layers
    // belonging only to other objects with different layer heights.
    std::map<unsigned int, coordf_t> prev_print_z_for_slot;
    // Track the last Z where a slot-owning object had any extrusion (regardless of
    // whether the slot was present). Used to detect genuine gaps: if the slot was
    // absent but its owner objects printed, prev_relevant_z advances while
    // prev_print_z_for_slot stays stale. Taking the max of both gives correct lh.
    std::map<unsigned int, coordf_t> prev_relevant_z_for_slot;

    // Prefer the logical layer or adaptive-band height recorded for the mixed slot.
    // ExtrusionPath::height is deliberately not used: bridge flow may use the nozzle
    // diameter as its path height even though it still belongs to a thinner layer.
    // Fall back to the historical Z-based calculation when no band height is available.
    auto calc_slot_lh = [&](unsigned int ext, coordf_t print_z, size_t layer_idx) -> double {
        auto height_slot_it = m_mixed_layer_heights.find(ext);
        if (height_slot_it != m_mixed_layer_heights.end()) {
            auto height_it = height_slot_it->second.find(layer_idx);
            if (height_it != height_slot_it->second.end() && height_it->second > 0.)
                return height_it->second;
        }

        auto slot_pz_it = prev_print_z_for_slot.find(ext);
        auto rel_pz_it  = prev_relevant_z_for_slot.find(ext);
        coordf_t base_z = prev_print_z;
        if (slot_pz_it != prev_print_z_for_slot.end()) {
            base_z = slot_pz_it->second;
            if (rel_pz_it != prev_relevant_z_for_slot.end())
                base_z = std::max(base_z, rel_pz_it->second);
        }
        double lh = print_z - base_z;
        return (lh > 0.) ? lh : 0.2;  // 0.2mm safety fallback; should not trigger in normal operation
    };

    for (LayerTools &lt : m_layer_tools) {
        size_t layer_idx = static_cast<size_t>(&lt - m_layer_tools.data());

        // Update gradient run state (skip first layer to match counting).
        if (layer_idx > 0) {
            for (auto &[slot, run] : gradient_runs) {
                bool here = std::find(lt.extruders.begin(), lt.extruders.end(), slot) != lt.extruders.end();
                if (here) {
                    if (!run.prev_appeared) {
                        if (run.last_absent_was_relevant || run.current_run < 0) {
                            run.current_run++;
                            run.current_idx = 0;
                        }
                    }
                    run.last_absent_was_relevant = false;
                } else {
                    auto rel_it = slot_relevant_layers.find(slot);
                    if (rel_it != slot_relevant_layers.end() && rel_it->second.count(layer_idx))
                        run.last_absent_was_relevant = true;
                }
                run.prev_appeared = here;
            }
        }

        std::vector<unsigned int> new_extruders;
        for (unsigned int ext : lt.extruders) {
            if (ext >= slots.size() || slots[ext].components.empty()) {
                new_extruders.push_back(ext);
                continue;
            }
            auto &s = slots[ext];

            // Skip sublayer splitting for the first layer to preserve bed adhesion.
            if (sublayer_enabled && layer_idx > 0) {
                double lh = calc_slot_lh(ext, lt.print_z, layer_idx);
                size_t n = s.components.size();

                std::vector<double> sub_heights;
                bool gradient_last_no_split = false;
                unsigned int gradient_last_dominant_0b = 0;
                if (is_gradient[ext] && n == 2) {
                    auto gr_it = gradient_runs.find(ext);
                    if (gr_it != gradient_runs.end() && gr_it->second.current_run >= 0 &&
                        static_cast<size_t>(gr_it->second.current_run) < gr_it->second.run_lengths.size()) {
                        auto &run  = gr_it->second;
                        size_t N   = run.run_lengths[run.current_run];
                        size_t idx = run.current_idx++;
                        double t   = (N > 0) ? (2.0 * idx + 1.0) / (2.0 * N) : 0.5;
                        // Custom curve wins over linear range when present; OFF path stays bit-identical.
                        double r1  = gradient_info[ext].curve.empty()
                                     ? (gradient_info[ext].start + (gradient_info[ext].end_val - gradient_info[ext].start) * t)
                                     : sample_gradient_curve(gradient_info[ext].curve, t);
                        double r2  = 1.0 - r1;
                        sub_heights.push_back(r1 * lh);
                        sub_heights.push_back(r2 * lh);
                        // The sublayer split path sorts components by physical ID ascending;
                        // the higher-ID component ends up on top (visible surface). If the
                        // gradient's dominant component has the lower physical ID, splitting
                        // would put the non-dominant color on the visible top surface. In
                        // that case, skip the split and print this final run-layer as pure
                        // dominant color to preserve the gradient appearance.
                        if (idx == N - 1) {
                            // When r1 == r2 (exactly 50/50), component[0] is treated as dominant.
                            size_t dominant = (r1 >= r2) ? 0 : 1;
                            unsigned int dom_0b = s.components[dominant] - 1;
                            unsigned int oth_0b = s.components[1 - dominant] - 1;
                            if (dom_0b < oth_0b) {
                                gradient_last_no_split = true;
                                gradient_last_dominant_0b = dom_0b;
                            }
                        }
                    } else {
                        for (double r : s.ratios)
                            sub_heights.push_back(r * lh);
                    }
                } else {
                    for (double r : s.ratios)
                        sub_heights.push_back(r * lh);
                }

                // Per-part gradient: when this slot has any qualifying volume, the global
                // no-split short-circuit must NOT bypass MixedSubLayerGroup creation — each
                // volume needs its own no-split decision in GCode.cpp (a per-volume "last
                // run-layer" can occur on a different layer index than the per-object one). We
                // still keep the per-object short-circuit when per_vol_runs[ext] is empty, which
                // covers the legacy path bit-identically.
                bool per_vol_active_for_slot = per_vol_runs.find(ext) != per_vol_runs.end()
                                                && !per_vol_runs[ext].empty();

                if (gradient_last_no_split && !per_vol_active_for_slot) {
                    lt.mixed_filament_resolution[ext] = gradient_last_dominant_0b;
                    new_extruders.push_back(gradient_last_dominant_0b);
                    prev_print_z_for_slot[ext] = lt.print_z;
                    continue;
                }

                LayerTools::MixedSubLayerGroup grp;
                grp.mixed_slot_0based = ext;
                grp.layer_height = lh;
                grp.is_gradient = is_gradient[ext];
                for (size_t k = 0; k < s.components.size(); ++k) {
                    unsigned int comp_0based = s.components[k] - 1;
                    grp.components_0based.push_back(comp_0based);
                }
                grp.sub_heights = sub_heights;

                // Write gradient metadata (run-aware). Both per_object_gradient and
                // per_volume_gradient are populated independently from their own run-state
                // machines; the GCode emitter chooses per-region:
                //  - tagged region (gradient_volume_id valid)  -> per_volume_gradient[{obj, vol}]
                //  - untagged region (modifier / painted / etc.) -> per_object_gradient[obj]
                // Populating both keeps the per-object run state correct even when per-volume
                // takes over for the same (slot, obj), and lets untagged geometry (which is
                // explicitly NOT split per-volume in v1 per the design doc) keep its legacy
                // per-object gradient ratios.
                if (grp.is_gradient) {
                    auto vol_runs_slot_it = per_vol_runs.find(ext);
                    if (vol_runs_slot_it != per_vol_runs.end()) {
                        auto vol_slot_it = m_gradient_volume_layers.find(ext);
                        for (auto &[vkey, st] : vol_runs_slot_it->second) {
                            auto &layer_indices = vol_slot_it->second[vkey];
                            if (!std::binary_search(layer_indices.begin(), layer_indices.end(), layer_idx))
                                continue;
                            if (st.current_run < 0 ||
                                st.current_idx >= st.run_lengths[st.current_run]) {
                                st.current_run++;
                                st.current_idx = 0;
                            }
                            size_t run_N   = st.run_lengths[st.current_run];
                            size_t run_idx = st.current_idx++;
                            grp.per_volume_gradient[vkey] = {
                                run_N,
                                run_idx,
                                gradient_info[ext].start,
                                gradient_info[ext].end_val,
                                gradient_info[ext].curve,
                            };
                        }
                    }

                    auto runs_slot_it = per_obj_runs.find(ext);
                    if (runs_slot_it != per_obj_runs.end()) {
                        auto slot_it = m_mixed_object_layers.find(ext);
                        for (auto &[obj, st] : runs_slot_it->second) {
                            auto &layer_indices = slot_it->second[obj];
                            if (!std::binary_search(layer_indices.begin(), layer_indices.end(), layer_idx))
                                continue;
                            if (st.current_run < 0 ||
                                st.current_idx >= st.run_lengths[st.current_run]) {
                                st.current_run++;
                                st.current_idx = 0;
                            }
                            size_t run_N  = st.run_lengths[st.current_run];
                            size_t run_idx = st.current_idx++;
                            grp.per_object_gradient[obj] = {
                                run_N,
                                run_idx,
                                gradient_info[ext].start,
                                gradient_info[ext].end_val,
                                gradient_info[ext].curve,
                            };
                        }
                    }
                }

                if (grp.components_0based.size() > 1) {
                    unsigned int first_comp_0based = s.components[0] - 1;
                    std::vector<size_t> idx(grp.components_0based.size());
                    std::iota(idx.begin(), idx.end(), 0);
                    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
                        return grp.components_0based[a] < grp.components_0based[b];
                    });
                    std::vector<unsigned int> sorted_comps;
                    std::vector<double> sorted_heights;
                    for (size_t i : idx) {
                        sorted_comps.push_back(grp.components_0based[i]);
                        sorted_heights.push_back(grp.sub_heights[i]);
                    }
                    grp.components_0based = std::move(sorted_comps);
                    grp.sub_heights = std::move(sorted_heights);
                    if (grp.is_gradient) {
                        for (size_t i = 0; i < grp.components_0based.size(); ++i) {
                            if (grp.components_0based[i] == first_comp_0based) {
                                grp.gradient_first_sorted_idx = static_cast<int>(i);
                                break;
                            }
                        }
                    }
                }

                for (unsigned int comp : grp.components_0based)
                    new_extruders.push_back(comp);
                lt.mixed_sub_layer_groups.push_back(std::move(grp));
                prev_print_z_for_slot[ext] = lt.print_z;
            } else {
                // Deficit Round-Robin: pick one component per layer.
                // Weight by layer height so volume ratios stay accurate
                // even with adaptive layer heights.
                double lh = calc_slot_lh(ext, lt.print_z, layer_idx);
                long long lh_i = std::llround(lh * 1e6);

                // For 2-component gradient on the first layer, use the gradient's
                // starting ratio instead of the configured mixing ratio so the
                // selected filament matches the gradient's "from" end.
                // Only affects the first layer; when sublayer splitting is enabled
                // (required for gradient), layers 1+ take the sublayer path and
                // do not touch the DRR accumulator.
                if (layer_idx == 0 && is_gradient[ext] && s.components.size() == 2) {
                    double r0 = gradient_info[ext].start;
                    s.accum[0] += std::llround(r0 * lh_i);
                    s.accum[1] += std::llround((1.0 - r0) * lh_i);
                } else {
                    for (size_t k = 0; k < s.ratios.size(); ++k)
                        s.accum[k] += std::llround(s.ratios[k] * lh_i);
                }
                size_t sel = 0;
                for (size_t k = 1; k < s.accum.size(); ++k)
                    if (s.accum[k] > s.accum[sel])
                        sel = k;
                s.accum[sel] -= lh_i;
                unsigned int resolved = s.components[sel] - 1;
                lt.mixed_filament_resolution[ext] = resolved;
                new_extruders.push_back(resolved);
                prev_print_z_for_slot[ext] = lt.print_z;
            }
        }
        lt.extruders = new_extruders;
        sort_remove_duplicates(lt.extruders);

        // Update prev_relevant_z: for each slot that has relevant-layer tracking,
        // advance if the current layer belongs to a slot-owning object.
        for (auto &[slot, rel_set] : slot_relevant_layers) {
            if (rel_set.count(layer_idx))
                prev_relevant_z_for_slot[slot] = lt.print_z;
        }

        prev_print_z = lt.print_z;
    }
}

void ToolOrdering::enforce_mixed_component_order()
{
    for (LayerTools &lt : m_layer_tools)
        if (!lt.mixed_sub_layer_groups.empty())
            lt.extruders = mixed_component_order(lt.extruders, lt.mixed_sub_layer_groups);
}

void ToolOrdering::reorder_extruders_for_minimum_flush_volume(bool reorder_first_layer)
{
    using namespace GroupReorder;
    const PrintConfig* print_config = m_print_config_ptr;
    if (!print_config && m_print_object_ptr) {
        print_config = &(m_print_object_ptr->print()->config());
    }

    if (!print_config || m_layer_tools.empty())
        return;

    std::vector<std::vector<unsigned int>> filament_sequences;

    MultiNozzleUtils::LayeredNozzleGroupResult grouping_result;

    // Stage 1: 准备冲刷矩阵
    auto nozzle_flush_mtx = prepare_flush_matrices(*print_config);
    // Stage 2: 准备层信息与不可打印限制
    auto layer_data = collect_layer_and_unprintable_data();
    // Stage 3: 生成排序所需的context
    auto ordering_context = prepare_ordering_context(*print_config, reorder_first_layer);

    // 不支持选料器或手动模式
    if(!m_print->is_dynamic_group_reorder()){
        // 逐层打印时，在生成toolodering时分组，统计相关信息并写回
        if(!m_print->is_sequential_print()){
            // fmmNozzleManual(H2C)：在整盘全集上把旧分组 key 的 filament_nozzle_map 解析成下标，
            // 供后续按层分组读取（其他模式/机型为空操作）。
            m_print->resolve_manual_nozzle_map(layer_data.used_filaments);
            // Stage 4: 计算分组
            grouping_result = ToolOrdering::get_recommended_filament_maps(
                m_print,
                layer_data.layer_filaments,
                print_config->filament_map_mode.value,
                layer_data.physical_unprintables,
                layer_data.geometric_unprintables,
                layer_data.filament_unprintable_volumes
            );
        }
        else{
            // 逐件打印时，分组已经被调用过了，直接从print获取结果
            grouping_result = *(m_print->get_layered_nozzle_group_result());
        }
        // 计算排序
        filament_sequences = execute_filament_ordering(
            print_config,
            grouping_result,
            layer_data,
            ordering_context,
            nozzle_flush_mtx
        );
    }

    // 支持选料器且为自动模式
    if (m_print->is_dynamic_group_reorder()) {
        auto grouping_context =build_filament_group_context(
            m_print,
            layer_data.layer_filaments,
            layer_data.physical_unprintables,
            layer_data.geometric_unprintables,
            layer_data.filament_unprintable_volumes,
            m_print->config().filament_map_mode.value,
            m_initial_nozzle_status.get_nozzle_filament_map()
        );

        // 时间预估器中存储的材料在不同挤出机的打印时间是全局的，不适用于当前分区间的分组方法
        grouping_context.speed_info.group_with_time = false;

        m_nozzle_status = m_initial_nozzle_status;
        auto dynamic_plan_res = plan_filament_mapping_and_order_by_combo_ranges(m_print,
                                                                       grouping_context,
                                                                       ordering_context,
                                                                       FilamentMapMode::fmmAutoForFlush,
                                                                       layer_data.physical_unprintables,
                                                                       layer_data.geometric_unprintables,
                                                                       layer_data.filament_unprintable_volumes,
                                                                       &m_nozzle_status);
         //auto dynamic_plan_res = plan_filament_nozzle_mapping_and_order(grouping_context);


        std::vector<std::vector<int>> nozzle_map_per_layer;
        for (auto &res : dynamic_plan_res){
            filament_sequences.emplace_back(cast<unsigned int>(res.fil_order));
            nozzle_map_per_layer.emplace_back(res.fil_nozzle_match);
        }

        auto result = MultiNozzleUtils::LayeredNozzleGroupResult::create(nozzle_map_per_layer, grouping_context.nozzle_info.nozzle_list,
                                                                         layer_data.used_filaments, filament_sequences,
                                                                         print_config->handle_hotend_as_extruder);
        grouping_result = result ? *result : MultiNozzleUtils::LayeredNozzleGroupResult();
    }

    if (!m_print->is_sequential_print()) {
        m_print->set_nozzle_group_result(std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(grouping_result));
        if (!grouping_result.is_support_dynamic_nozzle_map()) {
            // fmmNozzleManual keeps explicit user nozzle-map semantics. fmmManual may write back
            // the computed concrete nozzle map because its custom grouping can be resolved by backend.
            bool keep_user_nozzle_map = print_config->handle_hotend_as_extruder
                && print_config->filament_map_mode.value == FilamentMapMode::fmmNozzleManual;
            m_print->update_filament_maps_to_config(FilamentGroupUtils::update_used_filament_values(print_config->filament_map.values, grouping_result.get_extruder_map(false),
                                                                                                    layer_data.used_filaments),
                                                    FilamentGroupUtils::update_used_filament_values(print_config->filament_volume_map.values, grouping_result.get_volume_map(),
                                                                                                    layer_data.used_filaments),
                                                    keep_user_nozzle_map ? print_config->filament_nozzle_map.values : grouping_result.get_nozzle_map());
        } else {
            m_print->update_to_config_by_nozzle_group_result(grouping_result);
        }
    }

    m_nozzle_group_result = grouping_result;

    // Stage 6: 统计其它模式的信息
    calculate_and_store_statistics(
        *print_config,
        grouping_result,
        layer_data,
        ordering_context,
        nozzle_flush_mtx,
        filament_sequences
    );

    // Stage 7: 应用排序结果
    for (size_t i = 0; i < filament_sequences.size(); ++i)
        m_layer_tools[i].extruders = std::move(filament_sequences[i]);
}
// Layers are marked for infinite skirt aka draft shield. Not all the layers have to be printed.
void ToolOrdering::mark_skirt_layers(const PrintConfig &config, coordf_t max_layer_height)
{
    if (m_layer_tools.empty())
        return;

    size_t i = 0;
    if (m_layer_tools.front().extruders.empty()) {
        // BBS multi-diameter: when every bed band is merged, the first grid layers print nothing and the skirt
        // starts with the first band top instead.
        if (m_print != nullptr && m_print->uses_multiple_nozzle_diameters()) {
            while (i < m_layer_tools.size() && m_layer_tools[i].extruders.empty())
                ++ i;
        }
        if (i == 0 || i == m_layer_tools.size()) {
            // Empty first layer, no skirt will be printed.
            //FIXME throw an exception?
            return;
        }
    }

    for (;;) {
        m_layer_tools[i].has_skirt = true;
        size_t j = i + 1;
        for (; j < m_layer_tools.size() && ! m_layer_tools[j].has_object; ++ j);
        // i and j are two successive layers printing an object.
        if (j == m_layer_tools.size())
            // Don't print skirt above the last object layer.
            break;
        // Mark some printing intermediate layers as having skirt.
        double last_z = m_layer_tools[i].print_z;
        for (size_t k = i + 1; k < j; ++ k) {
            if (m_layer_tools[k + 1].print_z - last_z > max_layer_height + EPSILON) {
                // Layer k is the last one not violating the maximum layer height.
                // Don't extrude skirt on empty layers.
                while (m_layer_tools[k].extruders.empty())
                    -- k;
                if (m_layer_tools[k].has_skirt) {
                    // Skirt cannot be generated due to empty layers, there would be a missing layer in the skirt.
                    //FIXME throw an exception?
                    break;
                }
                m_layer_tools[k].has_skirt = true;
                last_z = m_layer_tools[k].print_z;
            }
        }
        i = j;
    }
}

// Assign a pointer to a custom G-code to the respective ToolOrdering::LayerTools.
// Ignore color changes, which are performed on a layer and for such an extruder, that the extruder will not be printing above that layer.
// If multiple events are planned over a span of a single layer, use the last one.

// BBS: replace model custom gcode with current plate custom gcode
static CustomGCode::Info custom_gcode_per_print_z;
void ToolOrdering::assign_custom_gcodes(const Print& print)
{
    // Only valid for non-sequential print.
    assert(print.config().print_sequence == PrintSequence::ByLayer);

    custom_gcode_per_print_z = print.model().get_curr_plate_custom_gcodes();
    if (custom_gcode_per_print_z.gcodes.empty())
        return;

    // BBS
    auto num_filaments = unsigned(print.config().filament_diameter.size());
    CustomGCode::Mode mode =
        (num_filaments == 1) ? CustomGCode::SingleExtruder :
        print.object_extruders().size() == 1 ? CustomGCode::MultiAsSingle : CustomGCode::MultiExtruder;
    CustomGCode::Mode           model_mode = print.model().get_curr_plate_custom_gcodes().mode;
    auto custom_gcode_it = custom_gcode_per_print_z.gcodes.rbegin();
    // Tool changes and color changes will be ignored, if the model's tool/color changes were entered in mm mode and the print is in non mm mode
    // or vice versa.
    bool ignore_tool_and_color_changes = (mode == CustomGCode::MultiExtruder) != (model_mode == CustomGCode::MultiExtruder);
    // If printing on a single extruder machine, make the tool changes trigger color change (M600) events.
    bool tool_changes_as_color_changes = mode == CustomGCode::SingleExtruder && model_mode == CustomGCode::MultiAsSingle;

    auto apply_custom_gcode_to_layer = [mode,
        ignore_tool_and_color_changes,
        tool_changes_as_color_changes,
        num_filaments](LayerTools& lt, const std::vector<unsigned char>& extruder_printing_above, const CustomGCode::Item& item)
        {
            bool color_change = item.type == CustomGCode::ColorChange;
            bool tool_change = item.type == CustomGCode::ToolChange;
            bool pause_or_custom_gcode = !color_change && !tool_change;
            bool apply_color_change = !ignore_tool_and_color_changes &&
                // If it is color change, it will actually be useful as the exturder above will print.
                // BBS
                (color_change ?
                    mode == CustomGCode::SingleExtruder ||
                    (item.extruder <= int(num_filaments) && extruder_printing_above[unsigned(item.extruder - 1)]) :
                    tool_change && tool_changes_as_color_changes);
            if (pause_or_custom_gcode || apply_color_change)
                lt.custom_gcode = &item;
        };

    std::unordered_map<int, std::vector<unsigned char>> extruder_print_above_by_layer;
    {
        std::vector<unsigned char> extruder_printing_above(num_filaments, false);
        for (auto iter = m_layer_tools.rbegin(); iter != m_layer_tools.rend(); ++iter) {
            for (unsigned int i : iter->extruders)
                extruder_printing_above[i] = true;
            int layer_idx = m_layer_tools.rend() - iter - 1;
            extruder_print_above_by_layer.emplace(layer_idx, extruder_printing_above);
        }
    }

    for (auto custom_gcode_it = custom_gcode_per_print_z.gcodes.rbegin(); custom_gcode_it != custom_gcode_per_print_z.gcodes.rend(); ++custom_gcode_it) {
        if (custom_gcode_it->type == CustomGCode::ToolChange)
            continue;

        auto layer_it_upper = std::upper_bound(m_layer_tools.begin(), m_layer_tools.end(), custom_gcode_it->print_z, [](double z,const LayerTools& lt) {
            return z < lt.print_z;
            });

        int upper_layer_idx = layer_it_upper - m_layer_tools.begin();
        if (layer_it_upper == m_layer_tools.begin()) {
            apply_custom_gcode_to_layer(*layer_it_upper, extruder_print_above_by_layer[0], *custom_gcode_it);
        }
        else if (layer_it_upper == m_layer_tools.end()) {
            auto layer_it_lower = std::prev(layer_it_upper);
            int lower_layer_idx = layer_it_lower - m_layer_tools.begin();
            // Custom G-code Z strictly above the top print layer: cannot be reached; skip (do not clamp to top).
            if (custom_gcode_it->print_z > layer_it_lower->print_z + EPSILON)
                continue;
            apply_custom_gcode_to_layer(*layer_it_lower, extruder_print_above_by_layer[lower_layer_idx], *custom_gcode_it);
        }
        else {
            auto layer_it_lower = std::prev(layer_it_upper);
            int lower_layer_idx = layer_it_lower - m_layer_tools.begin();
            double gap_to_lower = std::fabs(custom_gcode_it->print_z - layer_it_lower->print_z);
            double gap_to_upper = std::fabs(custom_gcode_it->print_z - layer_it_upper->print_z);
            if (gap_to_lower < gap_to_upper)
                apply_custom_gcode_to_layer(*layer_it_lower, extruder_print_above_by_layer[lower_layer_idx], *custom_gcode_it);
            else
                apply_custom_gcode_to_layer(*layer_it_upper, extruder_print_above_by_layer[upper_layer_idx], *custom_gcode_it);
        }
    }
}

const LayerTools& ToolOrdering::tools_for_layer(coordf_t print_z) const
{
    auto it_layer_tools = std::lower_bound(m_layer_tools.begin(), m_layer_tools.end(), LayerTools(print_z - EPSILON));
    assert(it_layer_tools != m_layer_tools.end());
    coordf_t dist_min = std::abs(it_layer_tools->print_z - print_z);
    for (++ it_layer_tools; it_layer_tools != m_layer_tools.end(); ++ it_layer_tools) {
        coordf_t d = std::abs(it_layer_tools->print_z - print_z);
        if (d >= dist_min)
            break;
        dist_min = d;
    }
    -- it_layer_tools;
    assert(dist_min < EPSILON);
    return *it_layer_tools;
}

std::vector<unsigned int> ToolOrdering::first_layer_extruders() const
{
    std::vector<unsigned int> extruders;
    if (m_layer_tools.empty())
        return extruders;
    extruders = m_layer_tools.front().extruders;
    for (const auto &[print_z, filament_1based] : m_bed_contact_filaments) {
        const LayerTools  &layer_tools = this->tools_for_layer(print_z);
        const unsigned int filament    = filament_1based - 1;
        if (const LayerTools::MixedSubLayerGroup *group = layer_tools.mixed_group_by_slot(filament))
            append(extruders, group->components_0based);
        else
            extruders.emplace_back(layer_tools.resolve_mixed(filament));
    }
    sort_remove_duplicates(extruders);
    return extruders;
}

// This function is called from Print::mark_wiping_extrusions and sets extruder this entity should be printed with (-1 .. as usual)
void WipingExtrusions::set_extruder_override(const ExtrusionEntity* entity, const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;

    auto entity_map_it = (entity_map.emplace(std::make_tuple(entity, object), ExtruderPerCopy())).first; // (add and) return iterator
    ExtruderPerCopy& copies_vector = entity_map_it->second;
    copies_vector.resize(num_of_copies, -1);

    if (copies_vector[copy_id] != -1)
        BOOST_LOG_TRIVIAL(error) << "Entity extruder overriden multiple times!!!";    // A debugging message - this must never happen.

    copies_vector[copy_id] = extruder;
}

// BBS
void WipingExtrusions::set_support_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;
    support_map.emplace(object, extruder);
}

void WipingExtrusions::set_support_interface_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;
    support_intf_map.emplace(object, extruder);
}

// Finds first non-soluble extruder on the layer
int WipingExtrusions::first_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const
{
    const LayerTools& lt = *m_layer_tools;
    for (auto extruders_it = lt.extruders.begin(); extruders_it != lt.extruders.end(); ++extruders_it)
        if (!print_config.filament_soluble.get_at(*extruders_it) && !print_config.filament_is_support.get_at(*extruders_it))
            return (*extruders_it);

    return (-1);
}

// Finds last non-soluble extruder on the layer
int WipingExtrusions::last_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const
{
    const LayerTools& lt = *m_layer_tools;
    for (auto extruders_it = lt.extruders.rbegin(); extruders_it != lt.extruders.rend(); ++extruders_it)
        if (!print_config.filament_soluble.get_at(*extruders_it) && !print_config.filament_is_support.get_at(*extruders_it))
            return (*extruders_it);

    return (-1);
}

// Decides whether this entity could be overridden
bool WipingExtrusions::is_overriddable(const ExtrusionEntityCollection& eec, const PrintConfig& print_config, const PrintObject& object, const PrintRegion& region) const
{
    if (print_config.filament_soluble.get_at(m_layer_tools->extruder(eec, region)))
        return false;

    if (object.config().flush_into_objects)
        return true;

    if (!object.config().flush_into_infill || eec.role() != erInternalInfill)
        return false;

    return true;
}
bool WipingExtrusions::is_obj_overriddable(const ExtrusionEntityCollection &eec, const PrintObject &object) const
{
    if (object.config().flush_into_objects)
        return true;

    if (object.config().flush_into_infill && eec.role() == erInternalInfill)
        return true;

    return false;
}

// BBS
bool WipingExtrusions::is_support_overriddable(const ExtrusionRole role, const PrintObject& object) const
{
    if (!object.config().flush_into_support)
        return false;

    if (role == erMixed) {
        return object.config().support_filament == 0 || object.config().support_interface_filament == 0;
    }
    else if (role == erSupportMaterial || role == erSupportTransition) {
        return object.config().support_filament == 0;
    }
    else if (role == erSupportMaterialInterface) {
        return object.config().support_interface_filament == 0;
    }

    return false;
}

// Following function iterates through all extrusions on the layer, remembers those that could be used for wiping after toolchange
// and returns volume that is left to be wiped on the wipe tower.
float WipingExtrusions::mark_wiping_extrusions(const Print& print, unsigned int old_extruder, unsigned int new_extruder, float volume_to_wipe)
{
    const LayerTools& lt = *m_layer_tools;
    const float min_infill_volume = 0.f; // ignore infill with smaller volume than this

    if (! this->something_overridable || volume_to_wipe <= 0. || print.config().filament_soluble.get_at(old_extruder) || print.config().filament_soluble.get_at(new_extruder))
        return std::max(0.f, volume_to_wipe); // Soluble filament cannot be wiped in a random infill, neither the filament after it

    // BBS
    if (print.config().filament_is_support.get_at(old_extruder) || print.config().filament_is_support.get_at(new_extruder))
        return std::max(0.f, volume_to_wipe); // Support filament cannot be used to print support, infill, wipe_tower, etc.

    // we will sort objects so that dedicated for wiping are at the beginning:
    ConstPrintObjectPtrs object_list = print.objects().vector();
    // BBS: fix the exception caused by not fixed order between different objects
    std::sort(object_list.begin(), object_list.end(), [object_list](const PrintObject* a, const PrintObject* b) {
        if (a->config().flush_into_objects != b->config().flush_into_objects) {
            return a->config().flush_into_objects.getBool();
        }
        else {
            return a->id() < b->id();
        }
    });

    // We will now iterate through
    //  - first the dedicated objects to mark perimeters or infills (depending on infill_first)
    //  - second through the dedicated ones again to mark infills or perimeters (depending on infill_first)
    //  - then all the others to mark infills (in case that !infill_first, we must also check that the perimeter is finished already
    // this is controlled by the following variable:
    bool perimeters_done = false;

    for (int i=0 ; i<(int)object_list.size() + (perimeters_done ? 0 : 1); ++i) {
        if (!perimeters_done && (i==(int)object_list.size() || !object_list[i]->config().flush_into_objects)) { // we passed the last dedicated object in list
            perimeters_done = true;
            i=-1;   // let's go from the start again
            continue;
        }

        const PrintObject* object = object_list[i];

        // Finds this layer:
        const Layer* this_layer = object->get_layer_at_printz(lt.print_z, EPSILON);
        if (this_layer == nullptr)
        	continue;

        size_t num_of_copies = object->instances().size();

        // iterate through copies (aka PrintObject instances) first, so that we mark neighbouring infills to minimize travel moves
        for (unsigned int copy = 0; copy < num_of_copies; ++copy) {
            for (const LayerRegion *layerm : this_layer->regions()) {
                const auto &region = layerm->region();

                if (!object->config().flush_into_infill && !object->config().flush_into_objects && !object->config().flush_into_support)
                    continue;
                bool wipe_into_infill_only = !object->config().flush_into_objects && object->config().flush_into_infill;
                bool is_infill_first = print.config().is_infill_first;
                if (is_infill_first != perimeters_done || wipe_into_infill_only) {
                    for (const ExtrusionEntity* ee : layerm->fills.entities) {                      // iterate through all infill Collections
                        auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);

                        if (!is_overriddable(*fill, print.config(), *object, region))
                            continue;

                        if (wipe_into_infill_only && ! is_infill_first)
                            // In this case we must check that the original extruder is used on this layer before the one we are overridding
                            // (and the perimeters will be finished before the infill is printed):
                            if (!lt.is_extruder_order(lt.wall_filament(region), new_extruder))
                                continue;

                        if ((!is_entity_overridden(fill, object, copy) && fill->total_volume() > min_infill_volume))
                        {     // this infill will be used to wipe this extruder
                            set_extruder_override(fill, object, copy, new_extruder, num_of_copies);
                            if ((volume_to_wipe -= float(fill->total_volume())) <= 0.f)
                            	// More material was purged already than asked for.
	                            return 0.f;
                        }
                    }
                }

                // Now the same for perimeters - see comments above for explanation:
                if (object->config().flush_into_objects && is_infill_first == perimeters_done)
                {
                    for (const ExtrusionEntity* ee : layerm->perimeters.entities) {
                        auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                        if (is_overriddable(*fill, print.config(), *object, region) && !is_entity_overridden(fill, object, copy) && fill->total_volume() > min_infill_volume) {
                            set_extruder_override(fill, object, copy, new_extruder, num_of_copies);
                            if ((volume_to_wipe -= float(fill->total_volume())) <= 0.f)
                            	// More material was purged already than asked for.
	                            return 0.f;
                        }
                    }
                }
            }

            // BBS
            if (object->config().flush_into_support) {
                auto& object_config = object->config();
                const SupportLayer* this_support_layer = object->get_support_layer_at_printz(lt.print_z, EPSILON);

                do {
                    if (this_support_layer == nullptr)
                        break;

                    // BBS multi-diameter: a support slab thicker than the object layers is pinned to the filament
                    // it was planned for, so it must not be flushed into by an arbitrary other filament.
                    bool support_overriddable = object_config.support_filament == 0 && this_support_layer->planned_filament_id == 0;
                    bool support_intf_overriddable =
                        object_config.support_interface_filament == 0 &&
                        this_support_layer->planned_interface_filament_id == 0;
                    if (!support_overriddable && !support_intf_overriddable)
                        break;

                    auto &entities = this_support_layer->support_fills.entities;
                    if (support_overriddable && !is_support_overridden(object) && !(object_config.support_interface_not_for_body.value && !support_intf_overriddable &&(new_extruder==object_config.support_interface_filament-1||old_extruder==object_config.support_interface_filament-1))
                        && ! object->support_filament_ranks.should_avoid(new_extruder, false)) {
                        set_support_extruder_override(object, copy, new_extruder, num_of_copies);
                        for (const ExtrusionEntity* ee : entities) {
                            if (ee->role() == erSupportMaterial || ee->role() == erSupportTransition)
                                volume_to_wipe -= ee->total_volume();

                            if (volume_to_wipe <= 0.f)
                                return 0.f;
                        }
                    }

                    if (support_intf_overriddable && !is_support_interface_overridden(object) &&
                        ! object->support_filament_ranks.should_avoid(new_extruder, true)) {
                        set_support_interface_extruder_override(object, copy, new_extruder, num_of_copies);
                        for (const ExtrusionEntity* ee : entities) {
                            if (ee->role() == erSupportMaterialInterface)
                                volume_to_wipe -= ee->total_volume();

                            if (volume_to_wipe <= 0.f)
                                return 0.f;
                        }
                    }
                } while (0);
            }
        }
    }
	// Some purge remains to be done on the Wipe Tower.
    assert(volume_to_wipe > 0.);
    return volume_to_wipe;
}



// Called after all toolchanges on a layer were mark_infill_overridden. There might still be overridable entities,
// that were not actually overridden. If they are part of a dedicated object, printing them with the extruder
// they were initially assigned to might mean violating the perimeter-infill order. We will therefore go through
// them again and make sure we override it.
void WipingExtrusions::ensure_perimeters_infills_order(const Print& print)
{
	if (! this->something_overridable)
		return;

    const LayerTools& lt = *m_layer_tools;
    unsigned int first_nonsoluble_extruder = first_nonsoluble_extruder_on_layer(print.config());
    unsigned int last_nonsoluble_extruder = last_nonsoluble_extruder_on_layer(print.config());

    for (const PrintObject* object : print.objects()) {
        // Finds this layer:
        const Layer* this_layer = object->get_layer_at_printz(lt.print_z, EPSILON);
        if (this_layer == nullptr)
        	continue;
        size_t num_of_copies = object->instances().size();

        for (size_t copy = 0; copy < num_of_copies; ++copy) {    // iterate through copies first, so that we mark neighbouring infills to minimize travel moves
            for (const LayerRegion *layerm : this_layer->regions()) {
                const auto &region = layerm->region();
                //BBS
                if (!object->config().flush_into_infill && !object->config().flush_into_objects)
                    continue;

                bool is_infill_first = print.config().is_infill_first;
                for (const ExtrusionEntity* ee : layerm->fills.entities) {                      // iterate through all infill Collections
                    auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);

                    if (!is_overriddable(*fill, print.config(), *object, region)
                     || is_entity_overridden(fill, object, copy) )
                        continue;

                    // This infill could have been overridden but was not - unless we do something, it could be
                    // printed before its perimeter, or not be printed at all (in case its original extruder has
                    // not been added to LayerTools
                    // Either way, we will now force-override it with something suitable:
                    //BBS
                    if (is_infill_first
                    //BBS
                    //|| object->config().flush_into_objects  // in this case the perimeter is overridden, so we can override by the last one safely
                    || lt.is_extruder_order(lt.wall_filament(region), last_nonsoluble_extruder    // !infill_first, but perimeter is already printed when last extruder prints
                    || ! lt.has_extruder(lt.sparse_infill_filament(region)))) // we have to force override - this could violate infill_first (FIXME)
                        set_extruder_override(fill, object, copy, (is_infill_first ? first_nonsoluble_extruder : last_nonsoluble_extruder), num_of_copies);
                    else {
                        // In this case we can (and should) leave it to be printed normally.
                        // Force overriding would mean it gets printed before its perimeter.
                    }
                }

                // Now the same for perimeters - see comments above for explanation:
                for (const ExtrusionEntity* ee : layerm->perimeters.entities) {                      // iterate through all perimeter Collections
                    auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                    if (is_overriddable(*fill, print.config(), *object, region) && ! is_entity_overridden(fill, object, copy))
                        set_extruder_override(fill, object, copy, (is_infill_first ? last_nonsoluble_extruder : first_nonsoluble_extruder), num_of_copies);
                }
            }
        }
    }
}

// Following function is called from GCode::process_layer and returns pointer to vector with information about which extruders should be used for given copy of this entity.
// If this extrusion does not have any override, nullptr is returned.
// Otherwise it modifies the vector in place and changes all -1 to correct_extruder_id (at the time the overrides were created, correct extruders were not known,
// so -1 was used as "print as usual").
// The resulting vector therefore keeps track of which extrusions are the ones that were overridden and which were not. If the extruder used is overridden,
// its number is saved as is (zero-based index). Regular extrusions are saved as -number-1 (unfortunately there is no negative zero).
const WipingExtrusions::ExtruderPerCopy* WipingExtrusions::get_extruder_overrides(const ExtrusionEntity* entity, const PrintObject* object, int correct_extruder_id, size_t num_of_copies)
{
	ExtruderPerCopy *overrides = nullptr;
    auto entity_map_it = entity_map.find(std::make_tuple(entity, object));
    if (entity_map_it != entity_map.end()) {
        overrides = &entity_map_it->second;
    	overrides->resize(num_of_copies, -1);
	    // Each -1 now means "print as usual" - we will replace it with actual extruder id (shifted it so we don't lose that information):
	    std::replace(overrides->begin(), overrides->end(), -1, -correct_extruder_id-1);
	}
    return overrides;
}

// BBS
int WipingExtrusions::get_support_extruder_overrides(const PrintObject* object)
{
    auto iter = support_map.find(object);
    if (iter != support_map.end())
        return iter->second;

    return -1;
}

int WipingExtrusions::get_support_interface_extruder_overrides(const PrintObject* object)
{
    auto iter = support_intf_map.find(object);
    if (iter != support_intf_map.end())
        return iter->second;

    return -1;
}


SupportLayerFilaments support_layer_filaments(const Print &print, const PrintObject &object, LayerTools &layer_tools,
                                              const SupportLayer *support_layer, coordf_t fallback_height)
{
    // Extruder ID of the support base. -1 if "don't care".
    unsigned int    support_extruder   = object.config().support_filament.value - 1;
    // Shall the support be printed with the active extruder, preferably with non-soluble, to avoid tool changes?
    bool            support_dontcare   = object.config().support_filament.value == 0;
    // Extruder ID of the support interface. -1 if "don't care".
    unsigned int    interface_extruder = object.config().support_interface_filament.value - 1;
    // Shall the support interface be printed with the active extruder, preferably with non-soluble, to avoid tool changes?
    bool            interface_dontcare = object.config().support_interface_filament.value == 0;

    // BBS multi-diameter: this support layer was merged into a slab thicker than the object layers,
    // which is below the minimum layer height of every other filament of this Z range. Honour the
    // filament the support merge plan reserved for it instead of picking the active one.
    if (support_layer != nullptr && support_dontcare && support_layer->planned_filament_id > 0) {
        support_extruder = (unsigned int) (support_layer->planned_filament_id - 1);
        support_dontcare = false;
    }
    if (support_layer != nullptr && interface_dontcare && support_layer->planned_interface_filament_id > 0) {
        interface_extruder =
            (unsigned int) (support_layer->planned_interface_filament_id - 1);
        interface_dontcare = false;
    }

    // BBS: apply wiping overridden extruders
    WipingExtrusions& wiping_extrusions = layer_tools.wiping_extrusions();
    if (support_dontcare) {
        int extruder_override = wiping_extrusions.get_support_extruder_overrides(&object);
        if (extruder_override >= 0) {
            support_extruder = extruder_override;
            support_dontcare = false;
        }
    }

    if (interface_dontcare) {
        int extruder_override = wiping_extrusions.get_support_interface_extruder_overrides(&object);
        if (extruder_override >= 0) {
            interface_extruder = extruder_override;
            interface_dontcare = false;
        }
    }
    if (layer_tools.extruders.empty())
        return { support_extruder, interface_extruder };
    const unsigned int first_extruder_id = layer_tools.extruders.front();

    // BBS multi-diameter: the printable layer height window of a filament's nozzle. Only used to
    // correct a "don't care" choice that cannot extrude this support layer height at all, and only
    // when a filament of this layer can, so the pick never gets worse than it was.
    // The classic support generator folds a merged slab back into the layer height, but the tree
    // generators keep base and roof on one SupportLayer and record the merged thickness in
    // base_slab_height / interface_slab_height. Checking the layer height alone would let a slab
    // that was never pinned to a filament end up on a nozzle that cannot extrude it.
    const coordf_t layer_height = support_layer != nullptr ? support_layer->height : fallback_height;
    const coordf_t support_slab_height = support_layer != nullptr && support_layer->base_slab_height > EPSILON ?
        support_layer->base_slab_height : layer_height;
    const coordf_t interface_slab_height = support_layer != nullptr && support_layer->interface_slab_height > EPSILON ?
        support_layer->interface_slab_height : layer_height;
    auto nozzle_can_print_height = [&print](unsigned int extruder_id, coordf_t height) {
        return filament_can_print_height(print.config(), extruder_id, height);
    };
    // Only the roles still resolved here constrain the choice: a filament already pinned by the
    // merge plan or by a wiping override is not picked by the code below.
    auto nozzle_can_print_layer = [&nozzle_can_print_height, support_dontcare, interface_dontcare,
                                   support_slab_height, interface_slab_height](unsigned int extruder_id) {
        return (! support_dontcare   || nozzle_can_print_height(extruder_id, support_slab_height)) &&
               (! interface_dontcare || nozzle_can_print_height(extruder_id, interface_slab_height));
    };
    // The active filament may be TPU or, for the base, unsuitable on this object (e.g. another object's PLA
    // interface on a PETG model). Move the role to the best ranked filament of the layer that can extrude it;
    // the nozzle choice made above only decides within the same rank.
    const SupportFilamentRanks &ranks = object.support_filament_ranks;
    auto rank_support_role = [&](unsigned int extruder_id, bool interface_role, coordf_t height) {
        unsigned int best         = extruder_id;
        int          best_penalty = ranks.penalty(extruder_id, interface_role);
        for (unsigned int candidate : layer_tools.extruders) {
            if (best_penalty == 0)
                break;
            // A fixed interface filament stays off the base, as in the pick above.
            if (print.config().filament_soluble.get_at(candidate) || print.config().filament_is_support.get_at(candidate) ||
                (! interface_role && ! interface_dontcare && candidate == interface_extruder) ||
                ! nozzle_can_print_height(candidate, height))
                continue;
            if (const int penalty = ranks.penalty(candidate, interface_role); penalty < best_penalty) {
                best         = candidate;
                best_penalty = penalty;
            }
        }
        return best;
    };

    // BBS: try to print support base with a filament other than interface filament
    if (support_dontcare && !interface_dontcare) {
        unsigned int dontcare_extruder = first_extruder_id;
        for (unsigned int extruder_id : layer_tools.extruders) {
            if (print.config().filament_soluble.get_at(extruder_id))
                continue;

            //BBS: now we don't consider interface filament used in other object
            if (extruder_id == interface_extruder)
                continue;

            dontcare_extruder = extruder_id;
            break;
        }
        if (! nozzle_can_print_layer(dontcare_extruder)) {
            for (unsigned int extruder_id : layer_tools.extruders) {
                if (print.config().filament_soluble.get_at(extruder_id) || extruder_id == interface_extruder)
                    continue;
                if (nozzle_can_print_layer(extruder_id)) {
                    dontcare_extruder = extruder_id;
                    break;
                }
            }
        }
    #if 0
        //BBS: not found a suitable extruder in current layer ,dontcare_extruider==first_extruder_id==interface_extruder
        if (dontcare_extruder == interface_extruder && (object.config().support_interface_not_for_body && object.config().support_interface_filament.value!=0)) {
            // BBS : get a suitable extruder from other layer
            auto all_extruders = print.extruders();
            dontcare_extruder = get_next_extruder(dontcare_extruder, all_extruders);
        }
    #endif

        if (support_dontcare)
            support_extruder = rank_support_role(dontcare_extruder, false, support_slab_height);
    }
    else if (support_dontcare || interface_dontcare) {
        // Some support will be printed with "don't care" material, preferably non-soluble.
        // Is the current extruder assigned a soluble filament?
        unsigned int dontcare_extruder = first_extruder_id;
        if (print.config().filament_soluble.get_at(dontcare_extruder)) {
            // The last extruder printed on the previous layer extrudes soluble filament.
            // Try to find a non-soluble extruder on the same layer.
            for (unsigned int extruder_id : layer_tools.extruders)
                if (! print.config().filament_soluble.get_at(extruder_id)) {
                    dontcare_extruder = extruder_id;
                    break;
                }
        }
        if (print.config().filament_is_support.get_at(dontcare_extruder)) {
            // The last extruder printed on the previous layer extrudes support filament.
            // Try to find a non-support extruder on the same layer.
            for (unsigned int extruder_id : layer_tools.extruders)
                if (!print.config().filament_is_support.get_at(extruder_id)) {
                    dontcare_extruder = extruder_id;
                    break;
                }
        }
        if (! nozzle_can_print_layer(dontcare_extruder)) {
            // The active filament's nozzle cannot extrude this support layer height.
            for (unsigned int extruder_id : layer_tools.extruders)
                if (nozzle_can_print_layer(extruder_id) && ! print.config().filament_soluble.get_at(extruder_id)) {
                    dontcare_extruder = extruder_id;
                    break;
                }
        }
        if (support_dontcare)
            support_extruder = rank_support_role(dontcare_extruder, false, support_slab_height);
        if (interface_dontcare)
            interface_extruder = rank_support_role(dontcare_extruder, true, interface_slab_height);
    }
    return { support_extruder, interface_extruder };
}

} // namespace Slic3r
