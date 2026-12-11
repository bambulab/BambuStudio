// Ordering of the tools to minimize tool switches.

#ifndef slic3r_ToolOrdering_hpp_
#define slic3r_ToolOrdering_hpp_

#include "../libslic3r.h"

#include <functional>
#include <map>
#include <set>
#include <utility>

#include <boost/container/small_vector.hpp>
#include "../FilamentGroup.hpp"
#include "../FilamentMixer.hpp"
#include "../ExtrusionEntity.hpp"
#include "../PrintConfig.hpp"
#include "../ObjectID.hpp"

namespace Slic3r {

class Print;
class PrintObject;
class LayerTools;
namespace CustomGCode { struct Item; }
class PrintRegion;

// Automatic support base penalty per 0-based filament of one object, lower is better: 1 TPU while the object
// prints a rigid filament, 2 a foreign filament unsuitable_as_support_base(). The object's best always ranks 0.
struct SupportFilamentRanks
{
    std::vector<unsigned int> own_filaments;
    std::vector<int>          base_penalty;

    // The interface only avoids TPU; a penalty 2 filament is never TPU.
    int penalty(unsigned int filament_id, bool interface_role) const
    {
        const int base = filament_id < base_penalty.size() ? base_penalty[filament_id] : 0;
        return interface_role ? int(base == 1) : base;
    }
    bool should_avoid(unsigned int filament_id, bool interface_role) const { return penalty(filament_id, interface_role) > 0; }
};
SupportFilamentRanks make_support_filament_ranks(const Print &print, const PrintObject &object);

// Object of this class holds information about whether an extrusion is printed immediately
// after a toolchange (as part of infill/perimeter wiping) or not. One extrusion can be a part
// of several copies - this has to be taken into account.
class WipingExtrusions
{
public:
    bool is_anything_overridden() const {   // if there are no overrides, all the agenda can be skipped - this function can tell us if that's the case
        return something_overridden;
    }

    // When allocating extruder overrides of an object's ExtrusionEntity, overrides for maximum 3 copies are allocated in place.
    typedef boost::container::small_vector<int32_t, 3> ExtruderPerCopy;

    // This is called from GCode::process_layer - see implementation for further comments:
    const ExtruderPerCopy* get_extruder_overrides(const ExtrusionEntity* entity, const PrintObject* object, int correct_extruder_id, size_t num_of_copies);
    int get_support_extruder_overrides(const PrintObject* object);
    int get_support_interface_extruder_overrides(const PrintObject* object);

    // This function goes through all infill entities, decides which ones will be used for wiping and
    // marks them by the extruder id. Returns volume that remains to be wiped on the wipe tower:
    float mark_wiping_extrusions(const Print& print, unsigned int old_extruder, unsigned int new_extruder, float volume_to_wipe);

    void ensure_perimeters_infills_order(const Print& print);

    bool is_overriddable(const ExtrusionEntityCollection& ee, const PrintConfig& print_config, const PrintObject& object, const PrintRegion& region) const;
    bool is_overriddable_and_mark(const ExtrusionEntityCollection& ee, const PrintConfig& print_config, const PrintObject& object, const PrintRegion& region) {
    	bool out = this->is_overriddable(ee, print_config, object, region);
    	this->something_overridable |= out;
    	return out;
    }
    //for byobject mode, there are no config, but object still have overridable setting
    bool is_obj_overriddable(const ExtrusionEntityCollection &ee, const PrintObject &object) const;
    bool is_obj_overriddable_and_mark(const ExtrusionEntityCollection &ee, const PrintObject &object)
    {
        bool out = this->is_obj_overriddable(ee, object);
        this->something_overridable |= out;
        return out;
    }

    // BBS
    bool is_support_overriddable(const ExtrusionRole role, const PrintObject& object) const;
    bool is_support_overriddable_and_mark(const ExtrusionRole role, const PrintObject& object) {
        bool out = this->is_support_overriddable(role, object);
        this->something_overridable |= out;
        return out;
    }

    bool is_support_overridden(const PrintObject* object) const {
        return support_map.find(object) != support_map.end();
    }

    bool is_support_interface_overridden(const PrintObject* object) const {
        return support_intf_map.find(object) != support_intf_map.end();
    }

    void set_layer_tools_ptr(const LayerTools* lt) { m_layer_tools = lt; }

private:
    int first_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const;
    int last_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const;

    // This function is called from mark_wiping_extrusions and sets extruder that it should be printed with (-1 .. as usual)
    void set_extruder_override(const ExtrusionEntity* entity, const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies);
    // BBS
    void set_support_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies);
    void set_support_interface_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies);

    // Returns true in case that entity is not printed with its usual extruder for a given copy:
    bool is_entity_overridden(const ExtrusionEntity* entity, const PrintObject *object, size_t copy_id) const {
        auto it = entity_map.find(std::make_tuple(entity, object));
        return it == entity_map.end() ? false : it->second[copy_id] != -1;
    }

    std::map<std::tuple<const ExtrusionEntity*, const PrintObject *>, ExtruderPerCopy> entity_map;  // to keep track of who prints what
    // BBS
    std::map<const PrintObject*, int> support_map;
    std::map<const PrintObject*, int> support_intf_map;
    bool something_overridable = false;
    bool something_overridden = false;
    const LayerTools* m_layer_tools = nullptr;    // so we know which LayerTools object this belongs to
};


struct FilamentChangeStats
{
    int filament_flush_weight{0};
    int flush_filament_change_count {0};
    int filament_change_count{0};

    void clear(){
        filament_flush_weight = 0;
        filament_change_count = 0;
        flush_filament_change_count = 0;
    }

    FilamentChangeStats& operator+=(const FilamentChangeStats& other) {
        this->filament_flush_weight += other.filament_flush_weight;
        this->filament_change_count += other.filament_change_count;
        this->flush_filament_change_count += other.flush_filament_change_count;
        return *this;
    }

    FilamentChangeStats operator+(const FilamentChangeStats& other){
        FilamentChangeStats ret;
        ret.filament_flush_weight = this->filament_flush_weight + other.filament_flush_weight;
        ret.filament_change_count = this->filament_change_count + other.filament_change_count;
        ret.flush_filament_change_count = this->flush_filament_change_count + other.flush_filament_change_count;
        return ret;
    }

};


namespace GroupReorder
{
using FlushMatrix = std::vector<std::vector<float>>;

std::vector<MultiNozzleUtils::NozzleInfo>      build_default_nozzle_list(const PrintConfig &config, size_t extruder_nums);
std::vector<MultiNozzleUtils::NozzleGroupInfo> build_nozzle_groups(const PrintConfig &config, size_t extruder_nums);

// 分组相关的函数
std::vector<FlushMatrix> prepare_flush_matrices(const PrintConfig &print_config);

FilamentGroupContext build_filament_group_context(Print                                           *print,
                                                  const std::vector<std::vector<unsigned int>>    &layer_filaments,
                                                  const std::vector<std::set<int>>                &physical_unprintables,
                                                  const std::vector<std::set<int>>                &geometric_unprintables,
                                                  const std::map<int, std::set<NozzleVolumeType>> &unprintable_volumes,
                                                  FilamentMapMode                                  mode,
                                                  const std::unordered_map<int, int>              &nozzle_status = {});

std::function<bool(int, std::vector<int> &)> create_custom_seq_function(const PrintConfig               &print_config,
                                                                        bool                             include_first_layer,
                                                                        const std::vector<unsigned int> &first_layer_filaments = {});
} // namespace GroupReorder

class LayerTools
{
public:
    LayerTools(const coordf_t z) : print_z(z) {}

    // Changing these operators to epsilon version can make a problem in cases where support and object layers get close to each other.
    // In case someone tries to do it, make sure you know what you're doing and test it properly (slice multiple objects at once with supports).
    bool operator< (const LayerTools &rhs) const { return print_z < rhs.print_z; }
    bool operator==(const LayerTools &rhs) const { return print_z == rhs.print_z; }

    bool is_extruder_order(unsigned int a, unsigned int b) const;
    bool has_extruder(unsigned int extruder) const { return std::find(this->extruders.begin(), this->extruders.end(), extruder) != this->extruders.end(); }

    // Return a zero based extruder from the region, or extruder_override if overriden.
    unsigned int wall_filament(const PrintRegion &region) const;
    unsigned int sparse_infill_filament(const PrintRegion &region) const;
    unsigned int solid_infill_filament(const PrintRegion &region) const;
	// Returns a zero based extruder this eec should be printed with, according to PrintRegion config or extruder_override if overriden.
	unsigned int extruder(const ExtrusionEntityCollection &extrusions, const PrintRegion &region) const;
	// The same decision as extruder(), but as the 1-based filament slot the region config names, where
	// 0 still means "don't care". extruder() folds that 0 onto filament 1 on its way to a zero based
	// index, so anything registering slots into LayerTools::extruders has to read them from here.
	unsigned int filament_slot(const ExtrusionEntityCollection &extrusions, const PrintRegion &region) const;
	// filament_slot() without extruder_override: the slot the region config assigns to these extrusions by role.
	static unsigned int filament_slot_by_role(const ExtrusionEntityCollection &extrusions, const PrintRegionConfig &config);

    coordf_t 					print_z	= 0.;
    bool 						has_object = false;
    bool						has_support = false;
    // Zero based extruder IDs, ordered to minimize tool switches.
    std::vector<unsigned int> 	extruders;
    // If per layer extruder switches are inserted by the G-code preview slider, this value contains the new (1 based) extruder, with which the whole object layer is being printed with.
    // If not overriden, it is set to 0.
    unsigned int 				extruder_override = 0;
    // Should a skirt be printed at this layer?
    // Layers are marked for infinite skirt aka draft shield. Not all the layers have to be printed.
    bool                        has_skirt = false;
    // Will there be anything extruded on this layer for the wipe tower?
    // Due to the support layers possibly interleaving the object layers,
    // wipe tower will be disabled for some support only layers.
    bool 						has_wipe_tower = false;
    // Number of wipe tower partitions to support the required number of tool switches
    // and to support the wipe tower partitions above this one.
    size_t                      wipe_tower_partitions = 0;
    coordf_t 					wipe_tower_layer_height = 0.;
    // Custom G-code (color change, extruder switch, pause) to be performed before this layer starts to print.
    const CustomGCode::Item    *custom_gcode = nullptr;

    // 0-based mixed filament slot → 0-based resolved physical filament for this layer.
    // Populated by ToolOrdering::resolve_mixed_filaments(). Empty when no mixed filaments.
    std::map<unsigned int, unsigned int> mixed_filament_resolution;

    unsigned int resolve_mixed(unsigned int filament_0based) const {
        auto it = mixed_filament_resolution.find(filament_0based);
        return (it != mixed_filament_resolution.end()) ? it->second : filament_0based;
    }

    struct MixedSubLayerGroup {
        unsigned int              mixed_slot_0based;
        std::vector<unsigned int> components_0based;
        std::vector<double>       sub_heights;       // per-component, sum ≈ layer_height
        double                    layer_height = 0.;  // the actual lh used to compute sub_heights
        bool                      is_gradient = false;
        int                       gradient_first_sorted_idx = 0; // index of "first" config component after sorting

        struct ObjectGradient {
            size_t        total_layers;
            size_t        current_idx;
            double        gradient_start;
            double        gradient_end;
            GradientCurve curve;    // empty -> linear fallback (start, end); non-empty wins
        };
        std::map<const PrintObject*, ObjectGradient> per_object_gradient;

        // Per-volume gradient: same metadata layout as ObjectGradient but keyed by
        // (PrintObject*, ModelVolume id). Populated only when filament_mixed_gradient_per_part is
        // enabled for this slot AND the corresponding ModelObject contains >=2 model-part volumes
        // using this slot. When non-empty for a given (PrintObject*), GCode emission takes the
        // per-volume path for tagged regions; untagged regions (modifier/painted/fuzzy_skin) still
        // use per_object_gradient. Both maps are populated in parallel to keep run states correct.
        struct VolumeKey {
            const PrintObject* obj;
            ObjectID           volume_id;
            bool operator<(const VolumeKey &o) const {
                if (obj != o.obj) return std::less<const PrintObject*>{}(obj, o.obj);
                return volume_id < o.volume_id;
            }
            bool operator==(const VolumeKey &o) const {
                return obj == o.obj && volume_id == o.volume_id;
            }
        };
        using VolumeGradient = ObjectGradient;
        std::map<VolumeKey, VolumeGradient> per_volume_gradient;
    };
    std::vector<MixedSubLayerGroup> mixed_sub_layer_groups;

    const MixedSubLayerGroup* mixed_group_by_slot(unsigned int slot_id) const {
        for (const auto &g : mixed_sub_layer_groups)
            if (g.mixed_slot_0based == slot_id)
                return &g;
        return nullptr;
    }

    bool is_mixed_slot(unsigned int slot_id) const {
        return mixed_group_by_slot(slot_id) != nullptr;
    }

    WipingExtrusions& wiping_extrusions() {
        m_wiping_extrusions.set_layer_tools_ptr(this);
        return m_wiping_extrusions;
    }

private:
    // This object holds list of extrusion that will be used for extruder wiping
    WipingExtrusions m_wiping_extrusions;
};

// Orders a layer's filaments so that each mixed filament's components print in their group order, keeping
// the given order otherwise (Kahn's sort by original position). An order that already satisfies the
// groups comes back unchanged, so running it twice gives the same result as once.
std::vector<unsigned int> mixed_component_order(const std::vector<unsigned int>                   &extruders,
                                                const std::vector<LayerTools::MixedSubLayerGroup> &groups);
// The option is set and the printer is one the look-ahead acts on: a single extruder whose several
// hotends are each a tool (is_single_ext_multi_nozzle, tool changers such as the H3C). The settings
// page shows the option only for these printers.
bool tool_order_lookahead_requested(const PrintConfig &config);
// Look-ahead request for a print. Layers with mixed-filament sub-layers (mixed_layers) get their final
// order (enforce_mixed_component_order) before the look-ahead and are then kept as they are.
// Change costs are each filament's tower prime (into) and ramming (out of), or empty (all changes
// equal) without a tower.
ToolOrderLookahead make_tool_order_lookahead(const PrintConfig &config, bool has_wipe_tower, const std::vector<size_t> &mixed_layers);

class ToolOrdering
{
public:
    enum FilamentChangeMode {
        SingleExt,
        MultiExtBest,
        MultiExtCurr
    };
    ToolOrdering() = default;

    // For the use case when each object is printed separately
    // (print->config().print_sequence == PrintSequence::ByObject is true).
    ToolOrdering(const PrintObject &object, unsigned int first_extruder, bool prime_multi_material = false);

    // For the use case when all objects are printed at once.
    // (print->config().print_sequence == PrintSequence::ByObject is false).
    ToolOrdering(const Print& print, unsigned int first_extruder, bool prime_multi_material = false);

    void handle_dontcare_extruder(const std::vector<unsigned int>& first_layer_tool_order);
    void handle_dontcare_extruder(unsigned int first_extruder);

    void sort_and_build_data(const PrintObject &object, unsigned int first_extruder, bool prime_multi_material = false);
    void sort_and_build_data(const Print& print, unsigned int first_extruder, bool prime_multi_material = false);

    void    clear() {
        m_layer_tools.clear();
        m_stats_by_single_extruder.clear();
        m_stats_by_multi_extruder_best.clear();
        m_stats_by_multi_extruder_curr.clear();
        m_bed_contact_filaments.clear();
        m_support_fallback_requests.clear();
    }

    // Only valid for non-sequential print:
	// Assign a pointer to a custom G-code to the respective ToolOrdering::LayerTools.
	// Ignore color changes, which are performed on a layer and for such an extruder, that the extruder will not be printing above that layer.
	// If multiple events are planned over a span of a single layer, use the last one.
	void 				assign_custom_gcodes(const Print &print);

    // Get the first extruder printing, including the extruder priming areas, returns -1 if there is no layer printed.
    unsigned int   		first_extruder() const { return m_first_printing_extruder; }

    // Get the first extruder printing the layer_tools, returns -1 if there is no layer printed.
    unsigned int   		last_extruder() const { return m_last_printing_extruder; }

    // For a multi-material print, the printing extruders are ordered in the order they shall be primed.
    const std::vector<unsigned int>& all_extruders() const { return m_all_printing_extruders; }

    // 0-based mixed (virtual) filament slots that actually appeared in layer tools before
    // resolve_mixed_filaments() expanded them to physical components. Empty when unused.
    const std::vector<unsigned int>& used_mixed_filaments() const { return m_used_mixed_filaments; }

    // 0-based physical filament slots used directly (not via mixed virtual slots) before
    // resolve_mixed_filaments() expanded mixed slots to their components.
    const std::vector<unsigned int> &directly_used_filaments() const { return m_directly_used_filaments; }

    // 0-based filaments that extrude onto the bed: the first print layer plus every multi-diameter first band,
    // which is extruded on its group top above the first print layer yet rests on the bed. Mixed slots are
    // resolved to their components, so this is only valid after sort_and_build_data().
    std::vector<unsigned int> first_layer_extruders() const;

    // Find LayerTools with the closest print_z.
    const LayerTools&	tools_for_layer(coordf_t print_z) const;
    LayerTools&			tools_for_layer(coordf_t print_z) { return const_cast<LayerTools&>(std::as_const(*this).tools_for_layer(print_z)); }

    const LayerTools&   front()       const { return m_layer_tools.front(); }
    const LayerTools&   back()        const { return m_layer_tools.back(); }
    std::vector<LayerTools>::const_iterator begin() const { return m_layer_tools.begin(); }
    std::vector<LayerTools>::const_iterator end()   const { return m_layer_tools.end(); }
    bool 				empty()       const { return m_layer_tools.empty(); }
    std::vector<LayerTools>& layer_tools() { return m_layer_tools; }
    const std::vector<LayerTools>          &layer_tools() const { return m_layer_tools; }
    bool 				has_wipe_tower() const { return ! m_layer_tools.empty() && m_first_printing_extruder != (unsigned int)-1 && m_layer_tools.front().has_wipe_tower; }
    // Give the first tower layer a filament when nothing else prints on it, so that GCode::process_layer
    // emits the foundation planned there. Only call it once that foundation is known to be emitted, and pass
    // the filament the tower planned it with: G-code export replays that result with the layer's filament.
    void                seed_first_tower_layer(unsigned int filament);

    int                 get_most_used_extruder() const { return m_most_used_extruder; }
    const MultiNozzleUtils::LayeredNozzleGroupResult &get_layered_nozzle_group_result() const { return m_nozzle_group_result; }
    /*
    * called in single extruder mode, the value in map are all 0
    * called in dual extruder mode, the value in map will be 0 or 1
    * 0 based group id
    */

    static MultiNozzleUtils::LayeredNozzleGroupResult get_recommended_filament_maps(Print                                           *print,
                                                                                  const std::vector<std::vector<unsigned int>>    &layer_filaments,
                                                                                  const FilamentMapMode                            mode,
                                                                                  const std::vector<std::set<int>>                &physical_unprintables,
                                                                                  const std::vector<std::set<int>>                &geometric_unprintables,
                                                                                  const std::map<int, std::set<NozzleVolumeType>> &unprintable_volumes,
                                                                                  const std::unordered_map<int, int>& nozzle_status = {});

    struct LayerData{
        std::vector<std::vector<unsigned int>> layer_filaments;
        std::vector<unsigned int> used_filaments;
        std::vector<std::set<int>> physical_unprintables;
        std::vector<std::set<int>> geometric_unprintables;
        std::map<int, std::set<NozzleVolumeType>> filament_unprintable_volumes;
    };

    struct OrderingContext{
        std::vector<unsigned int> filament_lists;
        std::function<bool(int,std::vector<int>&)> get_custom_seq;
        bool support_multi_nozzle;
        bool support_dynamic_map;
        ToolOrderLookahead lookahead; // look-ahead tool ordering request for this print
    };

    LayerData collect_layer_and_unprintable_data();
    OrderingContext prepare_ordering_context(const PrintConfig& print_config, bool reorder_first_layer);

    std::vector<std::vector<unsigned int>> execute_filament_ordering(
        const PrintConfig* print_config,
        const MultiNozzleUtils::LayeredNozzleGroupResult& grouping_result,
        const LayerData& layer_data,
        const OrderingContext& ordering_contex,
        const std::vector<FlushMatrix>& nozzle_flush_mtx
    );

    void calculate_and_store_statistics(
        const PrintConfig& print_config,
        const MultiNozzleUtils::LayeredNozzleGroupResult& grouping_result,
        const LayerData& layer_data,
        const OrderingContext& ordering_context,
        const std::vector<FlushMatrix>& nozzle_flush_mtx,
        const std::vector<std::vector<unsigned int>>& filament_sequences);


    // should be called after doing reorder
    FilamentChangeStats get_filament_change_stats(FilamentChangeMode mode) const;
    float               cal_max_additional_fan(const PrintConfig &config);
    bool                cal_non_support_filaments(const PrintConfig &config,
                                                  unsigned int &     first_non_support_filament,
                                                  std::vector<int> & initial_non_support_filaments,
                                                  std::vector<int> & initial_filaments);

    bool                has_non_support_filament(const PrintConfig &config);

    const MultiNozzleUtils::NozzleStatusRecorder& get_nozzle_status() const { return m_nozzle_status; }
    void set_nozzle_status(const MultiNozzleUtils::NozzleStatusRecorder& status) { m_initial_nozzle_status = status; m_nozzle_status = status; }

private:
    // Look-ahead request for this print.
    ToolOrderLookahead tool_order_lookahead(const PrintConfig &print_config) const;
    void                calc_most_used_extruder(const PrintConfig &config);
    void				initialize_layers(std::vector<coordf_t> &zs);
    void 				collect_extruders(const PrintObject &object, const std::vector<std::pair<double, unsigned int>> &per_layer_extruder_switches);
    void                add_support_fallback_filaments();
    void 				fill_wipe_tower_partitions(const PrintConfig &config, coordf_t object_bottom_z, coordf_t max_layer_height);
    void                mark_skirt_layers(const PrintConfig &config, coordf_t max_layer_height);
    void 				collect_extruder_statistics(bool prime_multi_material);
    void                reorder_extruders_for_minimum_flush_volume(bool reorder_first_layer);
    void                resolve_mixed_filaments(const PrintConfig &config);
    void                enforce_mixed_component_order();

    // BBS
    std::vector<unsigned int> generate_first_layer_tool_order(const Print& print);
    std::vector<unsigned int> generate_first_layer_tool_order(const PrintObject& object);

    std::vector<LayerTools>    m_layer_tools;
    // First printing extruder, including the multi-material priming sequence.
    unsigned int               m_first_printing_extruder = (unsigned int)-1;
    // Final printing extruder.
    unsigned int               m_last_printing_extruder  = (unsigned int)-1;
    // All extruders, which extrude some material over m_layer_tools.
    std::vector<unsigned int>  m_all_printing_extruders;
    const PrintConfig*         m_print_config_ptr = nullptr;

    // Per-object gradient tracking: slot(0-based) -> PrintObject* -> list of layer indices
    // where that object uses the slot. Populated by collect_extruders, consumed by resolve_mixed_filaments.
    std::map<unsigned int, std::map<const PrintObject*, std::vector<size_t>>> m_mixed_object_layers;

    // Logical layer or adaptive-band height for each mixed slot and LayerTools index.
    // This is intentionally independent of role-specific extrusion flow heights.
    std::map<unsigned int, std::map<size_t, double>> m_mixed_layer_heights;

    // 0-based mixed slots actually present in any LayerTools::extruders before resolution.
    std::vector<unsigned int> m_used_mixed_filaments;
    // 0-based physical slots used directly before mixed slots are expanded to components.
    std::vector<unsigned int> m_directly_used_filaments;
    // (print_z, 1-based slot) of extrusions whose height reaches down to the bed. Keyed by print_z
    // because wipe tower partitioning inserts layers and shifts indices. Mixed slots stay unresolved here.
    std::vector<std::pair<coordf_t, unsigned int>> m_bed_contact_filaments;
    // Automatic support layers that may need a filament of their object, resolved once all objects are collected.
    struct SupportFallbackRequest
    {
        size_t             layer_idx;
        const PrintObject *object;
        coordf_t           height;
        bool               is_interface;
        // 1-based fixed interface filament the base stays off, 0 if the interface is automatic.
        unsigned int       fixed_interface;
    };
    std::vector<SupportFallbackRequest> m_support_fallback_requests;

    // All layer indices (in m_layer_tools) where each object has actual extrusion.
    // Used by gradient run detection to distinguish real gaps from layers belonging
    // only to another object or empty grid layers swallowed by adaptive merging.
    std::map<const PrintObject*, std::vector<size_t>> m_object_all_layer_indices;

    // Layer indices where a mixed slot's region is swallowed by its own adaptive band: the slot is
    // still printed there, by the group top above. Another nozzle may emit its own group top on such a
    // layer, so these must not count as gradient gaps. slot(0-based) -> PrintObject* / volume -> layers.
    std::map<unsigned int, std::map<const PrintObject*, std::set<size_t>>> m_mixed_swallowed_layers;
    std::map<unsigned int, std::map<LayerTools::MixedSubLayerGroup::VolumeKey, std::set<size_t>>> m_gradient_volume_swallowed_layers;

    // Per-volume gradient tracking: slot(0-based) -> (PrintObject*, ModelVolume id) -> list of
    // layer indices where the given volume contributes to the slot. Populated by collect_extruders
    // alongside m_mixed_object_layers when per_part gradient is enabled for the slot AND the
    // ModelObject has >=2 model-part volumes using the slot. Empty for all other configurations,
    // which keeps every legacy per-object code path bit-identical (loops over an empty map are
    // no-ops; downstream emission falls through to the per-object branch).
    std::map<unsigned int, std::map<LayerTools::MixedSubLayerGroup::VolumeKey, std::vector<size_t>>> m_gradient_volume_layers;
    const PrintObject*         m_print_object_ptr = nullptr;
    Print*                     m_print;
    bool                       m_sorted = false;

    FilamentChangeStats        m_stats_by_single_extruder;
    FilamentChangeStats        m_stats_by_multi_extruder_curr;
    FilamentChangeStats        m_stats_by_multi_extruder_best;
    MultiNozzleUtils::LayeredNozzleGroupResult m_nozzle_group_result;
    MultiNozzleUtils::NozzleStatusRecorder m_initial_nozzle_status;  // 本 object 开始时的喷嘴状态
    MultiNozzleUtils::NozzleStatusRecorder m_nozzle_status;          // 本 object 结束后的喷嘴状态

    int               m_most_used_extruder;
};

class SupportLayer;

struct SupportLayerFilaments
{
    unsigned int support;
    unsigned int support_interface;
};
// Filaments GCode::process_layer prints the base and the interface of one support layer with. support_layer is
// null for a Z the object has no support layer at; fallback_height then stands in for its height.
SupportLayerFilaments support_layer_filaments(const Print &print, const PrintObject &object, LayerTools &layer_tools,
                                              const SupportLayer *support_layer, coordf_t fallback_height);

} // namespace SLic3r

#endif /* slic3r_ToolOrdering_hpp_ */
