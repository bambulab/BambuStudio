#include "ClipperUtils.hpp"
#include "Model.hpp"
#include "Print.hpp"
#include "FilamentMixer.hpp"
#include "SupportRecommendedParams.hpp"

#include <cfloat>
#include <memory>
#include <set>
#include "libslic3r/Log.hpp"

namespace Slic3r {

// Add or remove support modifier ModelVolumes from model_object_dst to match the ModelVolumes of model_object_new
// in the exact order and with the same IDs.
// It is expected, that the model_object_dst already contains the non-support volumes of model_object_new in the correct order.
// Friend to ModelVolume to allow copying.
// static is not accepted by gcc if declared as a friend of ModelObject.
/* static */ void model_volume_list_update_supports(ModelObject &model_object_dst, const ModelObject &model_object_new)
{
    typedef std::pair<const ModelVolume*, bool> ModelVolumeWithStatus;
    std::vector<ModelVolumeWithStatus> old_volumes;
    old_volumes.reserve(model_object_dst.volumes.size());
    for (const ModelVolume *model_volume : model_object_dst.volumes)
        old_volumes.emplace_back(ModelVolumeWithStatus(model_volume, false));
    auto model_volume_lower = [](const ModelVolumeWithStatus &mv1, const ModelVolumeWithStatus &mv2){ return mv1.first->id() <  mv2.first->id(); };
    auto model_volume_equal = [](const ModelVolumeWithStatus &mv1, const ModelVolumeWithStatus &mv2){ return mv1.first->id() == mv2.first->id(); };
    std::sort(old_volumes.begin(), old_volumes.end(), model_volume_lower);
    model_object_dst.volumes.clear();
    model_object_dst.volumes.reserve(model_object_new.volumes.size());
    for (const ModelVolume *model_volume_src : model_object_new.volumes) {
        ModelVolumeWithStatus key(model_volume_src, false);
        auto it = std::lower_bound(old_volumes.begin(), old_volumes.end(), key, model_volume_lower);
        if (it != old_volumes.end() && model_volume_equal(*it, key)) {
            // The volume was found in the old list. Just copy it.
            assert(! it->second); // not consumed yet
            it->second = true;
            ModelVolume *model_volume_dst = const_cast<ModelVolume*>(it->first);
            // For support modifiers, the type may have been switched from blocker to enforcer and vice versa.
            assert((model_volume_dst->is_support_modifier() && model_volume_src->is_support_modifier()) || model_volume_dst->type() == model_volume_src->type());
            model_object_dst.volumes.emplace_back(model_volume_dst);
            if (model_volume_dst->is_support_modifier()) {
                // For support modifiers, the type may have been switched from blocker to enforcer and vice versa.
                model_volume_dst->set_type(model_volume_src->type());
                model_volume_dst->set_transformation(model_volume_src->get_transformation());
            }
            assert(model_volume_dst->get_matrix().isApprox(model_volume_src->get_matrix()));
        } else {
            // The volume was not found in the old list. Create a new copy.
            assert(model_volume_src->is_support_modifier());
            model_object_dst.volumes.emplace_back(new ModelVolume(*model_volume_src));
            model_object_dst.volumes.back()->set_model_object(&model_object_dst);
        }
    }
    // Release the non-consumed old volumes (those were deleted from the new list).
    for (ModelVolumeWithStatus &mv_with_status : old_volumes)
        if (! mv_with_status.second)
            delete mv_with_status.first;
}

static inline void model_volume_list_copy_configs(ModelObject &model_object_dst, const ModelObject &model_object_src, const ModelVolumeType type)
{
    size_t i_src, i_dst;
    for (i_src = 0, i_dst = 0; i_src < model_object_src.volumes.size() && i_dst < model_object_dst.volumes.size();) {
        const ModelVolume &mv_src = *model_object_src.volumes[i_src];
        ModelVolume       &mv_dst = *model_object_dst.volumes[i_dst];
        if (mv_src.type() != type) {
            ++ i_src;
            continue;
        }
        if (mv_dst.type() != type) {
            ++ i_dst;
            continue;
        }
        assert(mv_src.id() == mv_dst.id());
        // Copy the ModelVolume data.
        mv_dst.name   = mv_src.name;
		mv_dst.config.assign_config(mv_src.config);
        assert(mv_dst.supported_facets.id() == mv_src.supported_facets.id());
        mv_dst.supported_facets.assign(mv_src.supported_facets);
        assert(mv_dst.fuzzy_skin_facets.id() == mv_src.fuzzy_skin_facets.id());
        mv_dst.fuzzy_skin_facets.assign(mv_src.fuzzy_skin_facets);
        assert(mv_dst.seam_facets.id() == mv_src.seam_facets.id());
        mv_dst.seam_facets.assign(mv_src.seam_facets);
        assert(mv_dst.mmu_segmentation_facets.id() == mv_src.mmu_segmentation_facets.id());
        mv_dst.mmu_segmentation_facets.assign(mv_src.mmu_segmentation_facets);
        //FIXME what to do with the materials?
        // mv_dst.m_material_id = mv_src.m_material_id;
        ++ i_src;
        ++ i_dst;
    }
}

static inline void layer_height_ranges_copy_configs(t_layer_config_ranges &lr_dst, const t_layer_config_ranges &lr_src)
{
    assert(lr_dst.size() == lr_src.size());
    auto it_src = lr_src.cbegin();
    for (auto &kvp_dst : lr_dst) {
        const auto &kvp_src = *it_src ++;
        assert(std::abs(kvp_dst.first.first  - kvp_src.first.first ) <= EPSILON);
        assert(std::abs(kvp_dst.first.second - kvp_src.first.second) <= EPSILON);
        // Layer heights are allowed do differ in case the layer height table is being overriden by the smooth profile.
        // assert(std::abs(kvp_dst.second.option("layer_height")->getFloat() - kvp_src.second.option("layer_height")->getFloat()) <= EPSILON);
        kvp_dst.second = kvp_src.second;
    }
}

static inline bool transform3d_lower(const Transform3d &lhs, const Transform3d &rhs)
{
    typedef Transform3d::Scalar T;
    const T *lv = lhs.data();
    const T *rv = rhs.data();
    for (size_t i = 0; i < 16; ++ i, ++ lv, ++ rv) {
        if (*lv < *rv)
            return true;
        else if (*lv > *rv)
            return false;
    }
    return false;
}

static inline bool transform3d_equal(const Transform3d &lhs, const Transform3d &rhs)
{
    typedef Transform3d::Scalar T;
    const T *lv = lhs.data();
    const T *rv = rhs.data();
    for (size_t i = 0; i < 16; ++ i, ++ lv, ++ rv)
        if (*lv != *rv)
            return false;
    return true;
}

struct PrintObjectTrafoAndInstances
{
    Transform3d    	trafo;
    PrintInstances	instances;
    bool operator<(const PrintObjectTrafoAndInstances &rhs) const { return transform3d_lower(this->trafo, rhs.trafo); }
};

// Generate a list of trafos and XY offsets for instances of a ModelObject
static std::vector<PrintObjectTrafoAndInstances> print_objects_from_model_object(const ModelObject &model_object)
{
    std::set<PrintObjectTrafoAndInstances> trafos;
    PrintObjectTrafoAndInstances           trafo;
    //BBS: add useful logs for debug
    int index = 0;
    for (ModelInstance *model_instance : model_object.instances) {
        if (model_instance->is_printable()) {
            trafo.trafo = model_instance->get_matrix();
            auto shift = Point::new_scale(trafo.trafo.data()[12], trafo.trafo.data()[13]);
            // Reset the XY axes of the transformation.
            trafo.trafo.data()[12] = 0;
            trafo.trafo.data()[13] = 0;
            // Search or insert a trafo.
            auto it = trafos.emplace(trafo).first;
            const_cast<PrintObjectTrafoAndInstances&>(*it).instances.emplace_back(PrintInstance{ nullptr, model_instance, shift });
            //BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(", Line %1%: found object %2%'s instance %3% for print")%__LINE__ %model_object.name %index;
        }
        else {
            //BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(", Line %1%: found object %2%'s instance %3% not printable")%__LINE__ %model_object.name %index;
            //BOOST_LOG_TRIVIAL(debug) << boost::format(" object printable %1%, instance printable %2%, print_volume_state %3%")%model_object.printable %model_instance->printable %model_instance->print_volume_state;
        }
        index++;
    }

    //BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", Line %1%: got %2% print objects")%__LINE__ %trafos.size();
    return std::vector<PrintObjectTrafoAndInstances>(trafos.begin(), trafos.end());
}

// Compare just the layer ranges and their layer heights, not the associated configs.
// Ignore the layer heights if check_layer_heights is false.
static bool layer_height_ranges_equal(const t_layer_config_ranges &lr1, const t_layer_config_ranges &lr2, bool check_layer_height)
{
    if (lr1.size() != lr2.size())
        return false;
    auto it2 = lr2.begin();
    for (const auto &kvp1 : lr1) {
        const auto &kvp2 = *it2 ++;
        if (!kvp2.second.has("layer_height") || !kvp1.second.has("layer_height"))
            return false;
        if (std::abs(kvp1.first.first  - kvp2.first.first ) > EPSILON ||
            std::abs(kvp1.first.second - kvp2.first.second) > EPSILON ||
            (check_layer_height && std::abs(kvp1.second.option("layer_height")->getFloat() - kvp2.second.option("layer_height")->getFloat()) > EPSILON))
            return false;
    }
    return true;
}

// Returns true if va == vb when all CustomGCode items that are not ToolChangeCode are ignored.
static bool custom_per_printz_gcodes_tool_changes_differ(const std::vector<CustomGCode::Item> &va, const std::vector<CustomGCode::Item> &vb)
{
	auto it_a = va.begin();
	auto it_b = vb.begin();
	while (it_a != va.end() || it_b != vb.end()) {
		if (it_a != va.end() && it_a->type != CustomGCode::ToolChange) {
			// Skip any CustomGCode items, which are not tool changes.
			++ it_a;
			continue;
		}
		if (it_b != vb.end() && it_b->type != CustomGCode::ToolChange) {
			// Skip any CustomGCode items, which are not tool changes.
			++ it_b;
			continue;
		}
		if (it_a == va.end() || it_b == vb.end())
			// va or vb contains more Tool Changes than the other.
			return true;
		assert(it_a->type == CustomGCode::ToolChange);
		assert(it_b->type == CustomGCode::ToolChange);
		if (*it_a != *it_b)
			// The two Tool Changes differ.
			return true;
		++ it_a;
		++ it_b;
	}
	// There is no change in custom Tool Changes.
	return false;
}

// Collect changes to print config, account for overrides of extruder retract values by filament presets.
//BBS: add plate index
static t_config_option_keys print_config_diffs(
    const PrintConfig        &current_config,
    const DynamicPrintConfig &new_full_config,
    DynamicPrintConfig       &filament_overrides,
    int                      plate_index,
    std::vector<int>&        filament_maps)
{
    const std::vector<std::string> &extruder_retract_keys = print_config_def.extruder_retract_keys();
    const std::string               filament_prefix       = "filament_";
    t_config_option_keys            print_diff;
    for (const t_config_option_key &opt_key : current_config.keys()) {
        const ConfigOption *opt_old = current_config.option(opt_key);
        assert(opt_old != nullptr);
        const ConfigOption *opt_new = new_full_config.option(opt_key);
        // assert(opt_new != nullptr);
        if (opt_new == nullptr)
            //FIXME This may happen when executing some test cases.
            continue;
        const ConfigOption *opt_new_filament = std::binary_search(extruder_retract_keys.begin(), extruder_retract_keys.end(), opt_key) ? new_full_config.option(filament_prefix + opt_key) : nullptr;

        if (opt_new_filament != nullptr) {
            std::vector<int> filament_map_indices(filament_maps.size(), 0);
            for (int i = 0; i < filament_maps.size(); i++)
                filament_map_indices[i] = filament_maps[i] - 1;
            compute_filament_override_value(opt_key, opt_old, opt_new, opt_new_filament, new_full_config, print_diff, filament_overrides, filament_map_indices);
        } else if (*opt_new != *opt_old) {
            //BBS: add plate_index logic for wipe_tower_x/wipe_tower_y
            if (!opt_key.compare("wipe_tower_x") || !opt_key.compare("wipe_tower_y")) {
                const ConfigOptionFloats* option_new = dynamic_cast<const ConfigOptionFloats*>(opt_new);
                const ConfigOptionFloats* option_old = dynamic_cast<const ConfigOptionFloats*>(opt_old);
                if ((plate_index < option_new->values.size())&&(plate_index < option_old->values.size()))
                {
                    float value_new = option_new->values[plate_index];
                    float value_old = option_old->values[plate_index];
                    if (value_old != value_new)
                        print_diff.emplace_back(opt_key);
                }
                else if ((plate_index < option_new->values.size())||(plate_index < option_old->values.size()))
                    print_diff.emplace_back(opt_key);
            }
            else
                print_diff.emplace_back(opt_key);
        }
    }

    return print_diff;
}

// Prepare for storing of the full print config into new_full_config to be exported into the G-code and to be used by the PlaceholderParser.
//BBS: add plate index
static t_config_option_keys full_print_config_diffs(const DynamicPrintConfig &current_full_config, const DynamicPrintConfig &new_full_config, int plate_index)
{
    t_config_option_keys full_config_diff;
    for (const t_config_option_key &opt_key : new_full_config.keys()) {
        const ConfigOption *opt_old = current_full_config.option(opt_key);
        const ConfigOption *opt_new = new_full_config.option(opt_key);
        if (opt_old == nullptr || *opt_new != *opt_old) {
            //BBS: add plate_index logic for wipe_tower_x/wipe_tower_y
            if (opt_old && (!opt_key.compare("wipe_tower_x") || !opt_key.compare("wipe_tower_y"))) {
                const ConfigOptionFloats* option_new = dynamic_cast<const ConfigOptionFloats*>(opt_new);
                const ConfigOptionFloats* option_old = dynamic_cast<const ConfigOptionFloats*>(opt_old);
                if ((plate_index < option_new->values.size())&&(plate_index < option_old->values.size()))
                {
                    float value_new = option_new->values[plate_index];
                    float value_old = option_old->values[plate_index];
                    if (value_old != value_new)
                        full_config_diff.emplace_back(opt_key);
                }
                else if ((plate_index < option_new->values.size())||(plate_index < option_old->values.size()))
                    full_config_diff.emplace_back(opt_key);
            }
            else
                full_config_diff.emplace_back(opt_key);
        }
    }
    return full_config_diff;
}

static bool is_printable_filament_changed(const DynamicPrintConfig& new_full_config, const Polygon& old_poly, const Polygon& new_poly)
{
    if (old_poly != new_poly) {
        auto map_mode_opt = new_full_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode");
        if (map_mode_opt && map_mode_opt->value == FilamentMapMode::fmmManual)
            return false;

        Pointfs              printable_area = new_full_config.option<ConfigOptionPoints>("printable_area")->values;
        std::vector<Pointfs> extruder_areas = new_full_config.option<ConfigOptionPointsGroups>("extruder_printable_area")->values;
        Points               pts;
        for (auto pt : printable_area) { pts.emplace_back(Point(scale_(pt.x()), scale_(pt.y()))); }
        Polygon printable_poly(pts);

        std::vector<Polygon> extruder_polys;
        for (auto extruder_area : extruder_areas) {
            pts.clear();
            for (auto pt : extruder_area) { pts.emplace_back(Point(scale_(pt.x()), scale_(pt.y()))); }
            extruder_polys.emplace_back(Polygon(pts));
        }

        std::vector<Polygon> split_polys;
        for (const Polygon poly : extruder_polys) {
            Polygons res = diff(printable_poly, poly);
            if (!res.empty()) { split_polys.emplace_back(res[0]); }
        }

        Polygons all_extruder_polys = intersection({printable_poly}, extruder_polys);
        if (!all_extruder_polys.empty()) split_polys.emplace_back(all_extruder_polys[0]);

        auto find_intersections = [](const Polygon &poly, const std::vector<Polygon> &contours) -> std::set<int> {
            std::set<int> result;
            for (size_t i = 0; i < contours.size(); ++i) {
                if (!intersection(poly, contours[i]).empty()) { result.insert(static_cast<int>(i)); }
            }
            return result;
        };

        std::set<int> old_poly_ids = find_intersections(old_poly, split_polys);
        std::set<int> new_poly_ids = find_intersections(new_poly, split_polys);

        return old_poly_ids != new_poly_ids;
    }
    return false;
}

// Repository for solving partial overlaps of ModelObject::layer_config_ranges.
// Here the const DynamicPrintConfig* point to the config in ModelObject::layer_config_ranges.
class LayerRanges
{
public:
    struct LayerRange {
        t_layer_height_range        layer_height_range;
        // Config is owned by the associated ModelObject.
        const DynamicPrintConfig*   config { nullptr };

        bool operator<(const LayerRange &rhs) const throw() { return this->layer_height_range < rhs.layer_height_range; }
    };

    LayerRanges() = default;
    LayerRanges(const t_layer_config_ranges &in) { this->assign(in); }

    // Convert input config ranges into continuous non-overlapping sorted vector of intervals and their configs.
    void assign(const t_layer_config_ranges &in) {
        m_ranges.clear();
        m_ranges.reserve(in.size());
        // Input ranges are sorted lexicographically. First range trims the other ranges.
        coordf_t last_z = 0;
        for (const std::pair<const t_layer_height_range, ModelConfig> &range : in)
            if (range.first.second > last_z) {
                coordf_t min_z = std::max(range.first.first, 0.);
                if (min_z > last_z + EPSILON) {
                    m_ranges.push_back({ t_layer_height_range(last_z, min_z) });
                    last_z = min_z;
                }
                if (range.first.second > last_z + EPSILON) {
                    const DynamicPrintConfig *cfg = &range.second.get();
                    m_ranges.push_back({ t_layer_height_range(last_z, range.first.second), cfg });
                    last_z = range.first.second;
                }
            }
        if (m_ranges.empty())
            m_ranges.push_back({ t_layer_height_range(0, DBL_MAX) });
        else if (m_ranges.back().config == nullptr)
            m_ranges.back().layer_height_range.second = DBL_MAX;
        else
            m_ranges.push_back({ t_layer_height_range(m_ranges.back().layer_height_range.second, DBL_MAX) });
    }

    const DynamicPrintConfig* config(const t_layer_height_range &range) const {
        auto it = std::lower_bound(m_ranges.begin(), m_ranges.end(), LayerRange{ { range.first - EPSILON, range.second - EPSILON } });
        // #ys_FIXME_COLOR
        // assert(it != m_ranges.end());
        // assert(it == m_ranges.end() || std::abs(it->first.first  - range.first ) < EPSILON);
        // assert(it == m_ranges.end() || std::abs(it->first.second - range.second) < EPSILON);
        if (it == m_ranges.end() ||
            std::abs(it->layer_height_range.first - range.first) > EPSILON ||
            std::abs(it->layer_height_range.second - range.second) > EPSILON )
            return nullptr; // desired range doesn't found
        return it == m_ranges.end() ? nullptr : it->config;
    }

    std::vector<LayerRange>::const_iterator begin() const { return m_ranges.cbegin(); }
    std::vector<LayerRange>::const_iterator end  () const { return m_ranges.cend(); }
    size_t                                  size () const { return m_ranges.size(); }

private:
    // Layer ranges with their config overrides and list of volumes with their snug bounding boxes in a given layer range.
    std::vector<LayerRange>  m_ranges;
};

// To track Model / ModelObject updates between the front end and back end, including layer height ranges, their configs,
// and snug bounding boxes of ModelVolumes.
struct ModelObjectStatus {
    enum Status {
        Unknown,
        Old,
        New,
        Moved,
        Deleted,
    };

    enum class PrintObjectRegionsStatus {
        Invalid,
        Valid,
        PartiallyValid,
    };

    ModelObjectStatus(ObjectID id, Status status = Unknown) : id(id), status(status) {}
    ~ModelObjectStatus() { if (print_object_regions) print_object_regions->ref_cnt_dec(); }

    // Key of the set.
    ObjectID                                    id;
    // Status of this ModelObject with id on apply().
    Status                                      status;
    // PrintObjects to be generated for this ModelObject including their base transformation.
    std::vector<PrintObjectTrafoAndInstances>   print_instances;
    // Regions shared by the associated PrintObjects.
    PrintObjectRegions                         *print_object_regions { nullptr };
    // Status of the above.
    PrintObjectRegionsStatus                    print_object_regions_status { PrintObjectRegionsStatus::Invalid };

    // Search by id.
    bool operator<(const ModelObjectStatus &rhs) const { return id < rhs.id; }
};

struct ModelObjectStatusDB
{
    void add(const ModelObject &model_object, const ModelObjectStatus::Status status) {
        assert(db.find(ModelObjectStatus(model_object.id())) == db.end());
        db.emplace(model_object.id(), status);
    }

    bool add_if_new(const ModelObject &model_object, const ModelObjectStatus::Status status) {
        auto it = db.find(ModelObjectStatus(model_object.id()));
        if (it == db.end()) {
            db.emplace_hint(it, model_object.id(), status);
            return true;
        }
        return false;
    }

    const ModelObjectStatus& get(const ModelObject &model_object) {
        auto it = db.find(ModelObjectStatus(model_object.id()));
        assert(it != db.end());
        return *it;
    }

    const ModelObjectStatus& reuse(const ModelObject &model_object) {
        const ModelObjectStatus &result = this->get(model_object);
        assert(result.status != ModelObjectStatus::Deleted);
        return result;
    }

    std::set<ModelObjectStatus> db;
};

struct PrintObjectStatus {
    enum Status {
        Unknown,
        Deleted,
        Reused,
        New
    };

    PrintObjectStatus(PrintObject *print_object, Status status = Unknown) :
        id(print_object->model_object()->id()),
        print_object(print_object),
        trafo(print_object->trafo()),
        status(status) {}
    PrintObjectStatus(ObjectID id) : id(id), print_object(nullptr), trafo(Transform3d::Identity()), status(Unknown) {}

    // ID of the ModelObject & PrintObject
    ObjectID         id;
    // Pointer to the old PrintObject
    PrintObject     *print_object;
    // Trafo generated with model_object->world_matrix(true)
    Transform3d      trafo;
    Status           status;

    // Search by id.
    bool operator<(const PrintObjectStatus &rhs) const { return id < rhs.id; }
};

class PrintObjectStatusDB {
public:
    using iterator          = std::multiset<PrintObjectStatus>::iterator;
    using const_iterator    = std::multiset<PrintObjectStatus>::const_iterator;

    PrintObjectStatusDB(const PrintObjectPtrs &print_objects) {
        for (PrintObject *print_object : print_objects)
            m_db.emplace(PrintObjectStatus(print_object));
    }

    struct iterator_range : std::pair<const_iterator, const_iterator>
    {
        using std::pair<const_iterator, const_iterator>::pair;
        iterator_range(const std::pair<const_iterator, const_iterator> in) : std::pair<const_iterator, const_iterator>(in) {}

        const_iterator begin() throw() { return this->first; }
        const_iterator end() throw() { return this->second; }
    };

    iterator_range get_range(const ModelObject &model_object) const {
        return m_db.equal_range(PrintObjectStatus(model_object.id()));
    }

    iterator_range get_range(const ModelObjectStatus &model_object_status) const {
        return m_db.equal_range(PrintObjectStatus(model_object_status.id));
    }

    size_t count(const ModelObject &model_object) {
        return m_db.count(PrintObjectStatus(model_object.id()));
    }

    std::multiset<PrintObjectStatus>::iterator begin() { return m_db.begin(); }
    std::multiset<PrintObjectStatus>::iterator end()   { return m_db.end(); }

    void clear() {
        m_db.clear();
    }

private:
    std::multiset<PrintObjectStatus> m_db;
};

static inline bool model_volume_solid_or_modifier(const ModelVolume &mv)
{
    ModelVolumeType type = mv.type();
    return type == ModelVolumeType::MODEL_PART || type == ModelVolumeType::NEGATIVE_VOLUME || type == ModelVolumeType::PARAMETER_MODIFIER;
}

static inline Transform3f trafo_for_bbox(const Transform3d &object_trafo, const Transform3d &volume_trafo)
{
    Transform3d m = object_trafo * volume_trafo;
    m.translation().x() = 0.;
    m.translation().y() = 0.;
    return m.cast<float>();
}

static inline bool trafos_differ_in_rotation_by_z_and_mirroring_by_xy_only(const Transform3d &t1, const Transform3d &t2)
{
    if (std::abs(t1.translation().z() - t2.translation().z()) > EPSILON)
        // One of the object is higher than the other above the build plate (or below the build plate).
        return false;
    Matrix3d m1 = t1.matrix().block<3, 3>(0, 0);
    Matrix3d m2 = t2.matrix().block<3, 3>(0, 0);
    Matrix3d m = m2.inverse() * m1;
    Vec3d    z = m.block<3, 1>(0, 2);
    if (std::abs(z.x()) > EPSILON || std::abs(z.y()) > EPSILON || std::abs(z.z() - 1.) > EPSILON)
        // Z direction or length changed.
        return false;
    // Z still points in the same direction and it has the same length.
    Vec3d    x = m.block<3, 1>(0, 0);
    Vec3d    y = m.block<3, 1>(0, 1);
    if (std::abs(x.z()) > EPSILON || std::abs(y.z()) > EPSILON)
        return false;
    double   lx2 = x.squaredNorm();
    double   ly2 = y.squaredNorm();
    if (lx2 - 1. > EPSILON * EPSILON || ly2 - 1. > EPSILON * EPSILON)
        return false;
    // Verify whether the vectors x, y are still perpendicular.
    double   d   = x.dot(y);
    return std::abs(d * d) < EPSILON * lx2 * ly2;
}

static PrintObjectRegions::BoundingBox transformed_its_bbox2d(const indexed_triangle_set &its, const Transform3f &m, float offset)
{
    // Text / modifier volumes can briefly have no triangles (e.g. unrecognized
    // glyphs reduced to "??" then deleted). indices.front() on an empty vector
    // is a null deref in MSVC release builds.
    if (its.indices.empty() || its.vertices.empty())
        return PrintObjectRegions::BoundingBox();

    PrintObjectRegions::BoundingBox bbox(m * its.vertices[its.indices.front()(0)]);
    for (const stl_triangle_vertex_indices &tri : its.indices)
        for (int i = 0; i < 3; ++ i)
            bbox.extend(m * its.vertices[tri(i)]);
    bbox.min() -= Vec3f(offset, offset, float(EPSILON));
    bbox.max() += Vec3f(offset, offset, float(EPSILON));
    return bbox;
}

static void transformed_its_bboxes_in_z_ranges(
    const indexed_triangle_set                                    &its,
    const Transform3f                                             &m,
    const std::vector<t_layer_height_range>                       &z_ranges,
    std::vector<std::pair<PrintObjectRegions::BoundingBox, bool>> &bboxes,
    const float                                                    offset)
{
    bboxes.assign(z_ranges.size(), std::make_pair(PrintObjectRegions::BoundingBox(), false));
    for (const stl_triangle_vertex_indices &tri : its.indices) {
        const Vec3f pts[3] = { m * its.vertices[tri(0)], m * its.vertices[tri(1)], m * its.vertices[tri(2)] };
        for (size_t irange = 0; irange < z_ranges.size(); ++ irange) {
            const t_layer_height_range                       &z_range = z_ranges[irange];
            std::pair<PrintObjectRegions::BoundingBox, bool> &bbox    = bboxes[irange];
            auto bbox_extend = [&bbox](const Vec3f& p) {
                if (bbox.second) {
                    bbox.first.extend(p);
                } else {
                    bbox.first.min() = bbox.first.max() = p;
                    bbox.second = true;
                }
            };
            int iprev = 2;
            for (int iedge = 0; iedge < 3; ++ iedge) {
                const Vec3f *p1 = &pts[iprev];
                const Vec3f *p2 = &pts[iedge];
                // Sort the edge points by Z.
                if (p1->z() > p2->z())
                    std::swap(p1, p2);
                if (p2->z() <= z_range.first || p1->z() >= z_range.second) {
                    // Out of this slab.
                } else if (p1->z() < z_range.first) {
                    if (p2->z() > z_range.second) {
                        // Two intersections.
                        float zspan = p2->z() - p1->z();
                        float t1 = (z_range.first - p1->z())  / zspan;
                        float t2 = (z_range.second - p1->z()) / zspan;
                        Vec2f p = to_2d(*p1);
                        Vec2f v(p2->x() - p1->x(), p2->y() - p1->y());
                        bbox_extend(to_3d((p + v * t1).eval(), float(z_range.first)));
                        bbox_extend(to_3d((p + v * t2).eval(), float(z_range.second)));
                    } else {
                        // Single intersection with the lower limit.
                        float t = (z_range.first - p1->z()) / (p2->z() - p1->z());
                        Vec2f v(p2->x() - p1->x(), p2->y() - p1->y());
                        bbox_extend(to_3d((to_2d(*p1) + v * t).eval(), float(z_range.first)));
                        bbox_extend(*p2);
                    }
                } else if (p2->z() > z_range.second) {
                    // Single intersection with the upper limit.
                    float t = (z_range.second - p1->z()) / (p2->z() - p1->z());
                    Vec2f v(p2->x() - p1->x(), p2->y() - p1->y());
                    bbox_extend(to_3d((to_2d(*p1) + v * t).eval(), float(z_range.second)));
                    bbox_extend(*p1);
                } else {
                    // Both points are inside.
                    bbox_extend(*p1);
                    bbox_extend(*p2);
                }
                iprev = iedge;
            }
        }
    }

    for (std::pair<PrintObjectRegions::BoundingBox, bool> &bbox : bboxes) {
        bbox.first.min() -= Vec3f(offset, offset, float(EPSILON));
        bbox.first.max() += Vec3f(offset, offset, float(EPSILON));
    }
}

// Last PrintObject for this print_object_regions has been fully invalidated (deleted).
// Keep print_object_regions, but delete those volumes, which were either removed from new_volumes, or which rotated or scaled, so they need
// their bounding boxes to be recalculated.
void print_objects_regions_invalidate_keep_some_volumes(PrintObjectRegions &print_object_regions, ModelVolumePtrs old_volumes, ModelVolumePtrs new_volumes)
{
    print_object_regions.all_regions.clear();

    model_volumes_sort_by_id(old_volumes);
    model_volumes_sort_by_id(new_volumes);

    size_t i_cached_volume      = 0;
    size_t last_cached_volume   = 0;
    size_t i_old                = 0;
    for (size_t i_new = 0; i_new < new_volumes.size(); ++ i_new)
        if (model_volume_solid_or_modifier(*new_volumes[i_new])) {
            for (; i_old < old_volumes.size(); ++ i_old)
                if (old_volumes[i_old]->id() >= new_volumes[i_new]->id())
                    break;
            if (i_old != old_volumes.size() && old_volumes[i_old]->id() == new_volumes[i_new]->id()) {
                if (old_volumes[i_old]->get_matrix().isApprox(new_volumes[i_new]->get_matrix())) {
                    // Reuse the volume.
                    for (; print_object_regions.cached_volume_ids[i_cached_volume] < old_volumes[i_old]->id(); ++ i_cached_volume)
                        assert(i_cached_volume < print_object_regions.cached_volume_ids.size());
                    assert(i_cached_volume < print_object_regions.cached_volume_ids.size() && print_object_regions.cached_volume_ids[i_cached_volume] == old_volumes[i_old]->id());
                    print_object_regions.cached_volume_ids[last_cached_volume ++] = print_object_regions.cached_volume_ids[i_cached_volume ++];
                } else {
                    // Don't reuse the volume.
                }
            }
        }
    print_object_regions.cached_volume_ids.erase(print_object_regions.cached_volume_ids.begin() + last_cached_volume, print_object_regions.cached_volume_ids.end());
}

// Find a bounding box of a volume's part intersecting layer_range. Such a bounding box will likely be smaller in XY than the full bounding box,
// thus it will intersect with lower number of other volumes.
const PrintObjectRegions::BoundingBox* find_volume_extents(const PrintObjectRegions::LayerRangeRegions &layer_range, const ModelVolume &volume)
{
    auto it = lower_bound_by_predicate(layer_range.volumes.begin(), layer_range.volumes.end(), [&volume](const PrintObjectRegions::VolumeExtents &l){ return l.volume_id < volume.id(); });
    return it != layer_range.volumes.end() && it->volume_id == volume.id() ? &it->bbox : nullptr;
}

// Find a bounding box of a topmost printable volume referenced by this modifier given this_region_id.
PrintObjectRegions::BoundingBox find_modifier_volume_extents(const PrintObjectRegions::LayerRangeRegions &layer_range, const int this_region_id)
{
    // Find the top-most printable volume of this modifier, or the printable volume itself.
    const PrintObjectRegions::VolumeRegion &this_region = layer_range.volume_regions[this_region_id];
    const PrintObjectRegions::BoundingBox *this_extents = find_volume_extents(layer_range, *this_region.model_volume);
    assert(this_extents);
    PrintObjectRegions::BoundingBox out { *this_extents };
    if (! this_region.model_volume->is_model_part())
        for (int parent_region_id = this_region.parent;;) {
            assert(parent_region_id >= 0);
            const PrintObjectRegions::VolumeRegion &parent_region  = layer_range.volume_regions[parent_region_id];
            const PrintObjectRegions::BoundingBox  *parent_extents = find_volume_extents(layer_range, *parent_region.model_volume);
            assert(parent_extents);
            out.extend(*parent_extents);
            if (parent_region.model_volume->is_model_part())
                break;
            parent_region_id = parent_region.parent;
        }
    return out;
}

PrintRegionConfig region_config_from_model_volume(const PrintRegionConfig &default_or_parent_region_config, const DynamicPrintConfig *layer_range_config, const ModelVolume &volume, size_t num_extruders, std::vector<int>& variant_index);

// The resolved region config cannot distinguish an explicit infill choice from
// the object's default filament. Follow the same override precedence as
// region_config_from_model_volume before deciding whether painting may replace it.
static bool has_explicit_sparse_infill_filament(const PrintObjectRegions::LayerRangeRegions &layer_range, int region_id,
                                               const PrintRegionConfig &default_region_config)
{
    while (region_id >= 0) {
        const auto &region = layer_range.volume_regions[region_id];
        const ModelVolume &volume = *region.model_volume;
        const auto *ignore = volume.config.get().opt<ConfigOptionBool>("modifier_ignore_infill");
        if (!(volume.is_modifier() && ignore && ignore->value)) {
            const auto *choice = volume.config.get().opt<ConfigOptionInt>("sparse_infill_filament");
            if (!choice)
                choice = volume.get_object()->config.get().opt<ConfigOptionInt>("sparse_infill_filament");
            if (volume.is_model_part() && layer_range.config)
                if (const auto *range_choice = layer_range.config->opt<ConfigOptionInt>("sparse_infill_filament"))
                    choice = range_choice;
            if (choice && choice->value > 0)
                return true;
            if (volume.is_model_part()) {
                // A local Default explicitly opts out of the global feature
                // selection. A filament-by-height assignment also takes precedence.
                const auto *height_filament = layer_range.config ?
                    layer_range.config->opt<ConfigOptionInt>("extruder") : nullptr;
                return !choice && !(height_filament && height_filament->value > 0) &&
                    default_region_config.sparse_infill_filament.value > 0;
            }
        }
        region_id = region.parent;
    }
    return false;
}

static PrintRegionConfig painted_region_config(const PrintObjectRegions::LayerRangeRegions &layer_range, int parent_id, unsigned int filament,
                                               const PrintRegionConfig &default_region_config)
{
    PrintRegionConfig cfg = layer_range.volume_regions[parent_id].region->config();
    cfg.wall_filament.value = filament;
    cfg.solid_infill_filament.value = filament;
    if (!has_explicit_sparse_infill_filament(layer_range, parent_id, default_region_config))
        cfg.sparse_infill_filament.value = filament;
    return cfg;
}

void print_region_ref_inc(PrintRegion &r) { ++ r.m_ref_cnt; }
void print_region_ref_reset(PrintRegion &r) { r.m_ref_cnt = 0; }
int  print_region_ref_cnt(const PrintRegion &r) { return r.m_ref_cnt; }

// Verify whether the PrintRegions of a PrintObject are still valid, possibly after updating the region configs.
// Before region configs are updated, callback_invalidate() is called to possibly stop background processing.
// Returns false if this object needs to be resliced because regions were merged or split.
bool verify_update_print_object_regions(
    ModelVolumePtrs                     model_volumes,
    const PrintRegionConfig            &default_region_config,
    size_t                              num_extruders,
    const std::vector<unsigned int>    &painting_extruders,
    PrintObjectRegions                 &print_object_regions,
    const std::function<void(const PrintRegionConfig&, const PrintRegionConfig&, const t_config_option_keys&)> &callback_invalidate,
    std::vector<int>& variant_index)
{
    // Sort by ModelVolume ID.
    model_volumes_sort_by_id(model_volumes);

    for (std::unique_ptr<PrintRegion> &region : print_object_regions.all_regions)
        print_region_ref_reset(*region);

    // Verify and / or update PrintRegions produced by ModelVolumes, layer range modifiers, modifier volumes.
    for (PrintObjectRegions::LayerRangeRegions &layer_range : print_object_regions.layer_ranges) {
        // Each modifier ModelVolume intersecting this layer_range shall be referenced here at least once if it intersects some
        // printable ModelVolume at this layer_range even if it does not modify its overlapping printable ModelVolume configuration yet.
        // VolumeRegions reference ModelVolumes in layer_range.volume_regions the order they are stored in ModelObject volumes.
        // Remember whether a given modifier ModelVolume was visited already.
        auto it_model_volume_modifier_last = model_volumes.end();
        for (PrintObjectRegions::VolumeRegion &region : layer_range.volume_regions)
            if (region.model_volume->is_model_part() || region.model_volume->is_modifier()) {
                auto it_model_volume = lower_bound_by_predicate(model_volumes.begin(), model_volumes.end(), [&region](const ModelVolume *l){ return l->id() < region.model_volume->id(); });
                assert(it_model_volume != model_volumes.end() && (*it_model_volume)->id() == region.model_volume->id());
                if (region.model_volume->is_modifier() && it_model_volume != it_model_volume_modifier_last) {
                    // A modifier ModelVolume is visited for the first time.
                    // A visited modifier may not have had parent volume_regions created overlapping with some model parts or modifiers,
                    // if the visited modifier did not modify their properties. Now the visited modifier's configuration may have changed,
                    // which may require new regions to be created.
                    it_model_volume_modifier_last = it_model_volume;
                    int next_region_id = int(&region - layer_range.volume_regions.data());
                    const PrintObjectRegions::BoundingBox *bbox = find_volume_extents(layer_range, *region.model_volume);
                    assert(bbox);
                    for (int parent_region_id = next_region_id - 1; parent_region_id >= 0; -- parent_region_id) {
                        const PrintObjectRegions::VolumeRegion &parent_region = layer_range.volume_regions[parent_region_id];
                        assert(parent_region.model_volume != region.model_volume);
                        if (parent_region.model_volume->is_model_part() || parent_region.model_volume->is_modifier()) {
                            // volume_regions are produced in decreasing order of parent volume_regions ids.
                            // Some regions may not have been generated the last time by generate_print_object_regions().
                            assert(next_region_id == int(layer_range.volume_regions.size()) ||
                                   layer_range.volume_regions[next_region_id].model_volume != region.model_volume ||
                                   layer_range.volume_regions[next_region_id].parent <= parent_region_id);
                            if (next_region_id < int(layer_range.volume_regions.size()) &&
                                layer_range.volume_regions[next_region_id].model_volume == region.model_volume &&
                                layer_range.volume_regions[next_region_id].parent == parent_region_id) {
                                // A parent region is already overridden.
                                ++ next_region_id;
                            } else if (PrintObjectRegions::BoundingBox parent_bbox = find_modifier_volume_extents(layer_range, parent_region_id); parent_bbox.intersects(*bbox))
                                // Such parent region does not exist. If it is needed, then we need to reslice.
                                // Only create new region for a modifier, which actually modifies config of it's parent.
                                if (PrintRegionConfig config = region_config_from_model_volume(parent_region.region->config(), nullptr, **it_model_volume, num_extruders, variant_index);
                                    config != parent_region.region->config())
                                    // This modifier newly overrides a region, which it did not before. We need to reslice.
                                    return false;
                        }
                    }
                }
                PrintRegionConfig cfg = region.parent == -1 ?
                    region_config_from_model_volume(default_region_config, layer_range.config, **it_model_volume, num_extruders, variant_index) :
                    region_config_from_model_volume(layer_range.volume_regions[region.parent].region->config(), nullptr, **it_model_volume, num_extruders, variant_index);
                if (cfg != region.region->config()) {
                    // Region configuration changed.
                    if (print_region_ref_cnt(*region.region) == 0) {
                        // Region is referenced for the first time. Just change its parameters.
                        // Stop the background process before assigning new configuration to the regions.
                        t_config_option_keys diff = region.region->config().diff(cfg);
                        callback_invalidate(region.region->config(), cfg, diff);
                        region.region->config_apply_only(cfg, diff, false);
                    } else {
                        // Region is referenced multiple times, thus the region is being split. We need to reslice.
                        return false;
                    }
                }
                print_region_ref_inc(*region.region);
            }
    }

    // Verify and / or update PrintRegions produced by color painting.
    for (const PrintObjectRegions::LayerRangeRegions &layer_range : print_object_regions.layer_ranges)
        for (const PrintObjectRegions::PaintedRegion &region : layer_range.painted_regions) {
            PrintRegionConfig cfg = painted_region_config(layer_range, region.parent, region.extruder_id, default_region_config);
            if (cfg != region.region->config()) {
                // Region configuration changed.
                if (print_region_ref_cnt(*region.region) == 0) {
                    // Region is referenced for the first time. Just change its parameters.
                    // Stop the background process before assigning new configuration to the regions.
                    t_config_option_keys diff = region.region->config().diff(cfg);
                    callback_invalidate(region.region->config(), cfg, diff);
                    region.region->config_apply_only(cfg, diff, false);
                } else {
                    // Region is referenced multiple times, thus the region is being split. We need to reslice.
                    return false;
                }
            }
            print_region_ref_inc(*region.region);
        }

    // Verify and / or update PrintRegions produced by fuzzy skin painting.
    for (const PrintObjectRegions::LayerRangeRegions &layer_range : print_object_regions.layer_ranges) {
        for (const PrintObjectRegions::FuzzySkinPaintedRegion &region : layer_range.fuzzy_skin_painted_regions) {
            const PrintRegion &parent_print_region = *region.parent_print_object_region(layer_range);
            PrintRegionConfig  cfg                 = parent_print_region.config();
            if (cfg.fuzzy_skin.value != FuzzySkinType::Disabled_fuzzy) cfg.fuzzy_skin.value = FuzzySkinType::All;
            if (cfg != region.region->config()) {
                // Region configuration changed.
                if (print_region_ref_cnt(*region.region) == 0) {
                    // Region is referenced for the first time. Just change its parameters.
                    // Stop the background process before assigning new configuration to the regions.
                    t_config_option_keys diff = region.region->config().diff(cfg);
                    callback_invalidate(region.region->config(), cfg, diff);
                    region.region->config_apply_only(cfg, diff, false);
                } else {
                    // Region is referenced multiple times, thus the region is being split. We need to reslice.
                    return false;
                }
            }
            print_region_ref_inc(*region.region);
        }
    }

    // Lastly verify, whether some regions were not merged.
    {
        std::vector<const PrintRegion*> regions;
        regions.reserve(print_object_regions.all_regions.size());
        for (std::unique_ptr<PrintRegion> &region : print_object_regions.all_regions) {
            assert(print_region_ref_cnt(*region) > 0);
            regions.emplace_back(&(*region.get()));
        }
        std::sort(regions.begin(), regions.end(), [](const PrintRegion *l, const PrintRegion *r){ return l->config_hash() < r->config_hash(); });
        for (size_t i = 0; i < regions.size(); ++ i) {
            size_t hash = regions[i]->config_hash();
            size_t j = i;
            for (++ j; j < regions.size() && regions[j]->config_hash() == hash; ++ j)
                // Same config but different gradient_volume_id is intentional (per-part gradient
                // splitting) and must NOT be flagged as a merge. When per-part is off all regions
                // carry an invalid (default) gradient_volume_id, so the AND condition is always
                // true and behavior matches the legacy check.
                if (regions[i]->config() == regions[j]->config()
                    && regions[i]->gradient_volume_id() == regions[j]->gradient_volume_id()) {
                    // Regions were merged. We need to reslice.
                    return false;
                }
        }
    }

    return true;
}

// Update caches of volume bounding boxes.
void update_volume_bboxes(
    std::vector<PrintObjectRegions::LayerRangeRegions>  &layer_ranges,
    std::vector<ObjectID>                               &cached_volume_ids,
    ModelVolumePtrs                                      model_volumes,
    const Transform3d                                   &object_trafo,
    const float                                          offset)
{
    // output will be sorted by the order of model_volumes sorted by their ObjectIDs.
    model_volumes_sort_by_id(model_volumes);

    if (layer_ranges.size() == 1) {
        PrintObjectRegions::LayerRangeRegions &layer_range = layer_ranges.front();
        std::vector<PrintObjectRegions::VolumeExtents> volumes_old(std::move(layer_range.volumes));
        layer_range.volumes.reserve(model_volumes.size());
        for (const ModelVolume *model_volume : model_volumes)
            if (model_volume_solid_or_modifier(*model_volume)) {
                if (std::binary_search(cached_volume_ids.begin(), cached_volume_ids.end(), model_volume->id())) {
                    auto it = lower_bound_by_predicate(volumes_old.begin(), volumes_old.end(), [model_volume](PrintObjectRegions::VolumeExtents &l) { return l.volume_id < model_volume->id(); });
                    if (it != volumes_old.end() && it->volume_id == model_volume->id())
                        layer_range.volumes.emplace_back(*it);
                } else {
                    const indexed_triangle_set &its = model_volume->mesh().its;
                    if (its.indices.empty() || its.vertices.empty())
                        continue;
                    layer_range.volumes.push_back({ model_volume->id(),
                        transformed_its_bbox2d(its, trafo_for_bbox(object_trafo, model_volume->get_matrix(false)), offset) });
                }
            }
    } else {
        std::vector<std::vector<PrintObjectRegions::VolumeExtents>> volumes_old;
        if (cached_volume_ids.empty())
            for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges)
                layer_range.volumes.clear();
        else {
            volumes_old.reserve(layer_ranges.size());
            for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges)
                volumes_old.emplace_back(std::move(layer_range.volumes));
        }

        std::vector<std::pair<PrintObjectRegions::BoundingBox, bool>> bboxes;
        std::vector<t_layer_height_range>                             ranges;
        ranges.reserve(layer_ranges.size());
        for (const PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges) {
            t_layer_height_range r = layer_range.layer_height_range;
            r.first  -= EPSILON;
            r.second += EPSILON;
            ranges.emplace_back(r);
        }
        for (const ModelVolume *model_volume : model_volumes)
            if (model_volume_solid_or_modifier(*model_volume)) {
                if (std::binary_search(cached_volume_ids.begin(), cached_volume_ids.end(), model_volume->id())) {
                    for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges) {
                        const auto &vold = volumes_old[&layer_range - layer_ranges.data()];
                        auto it = lower_bound_by_predicate(vold.begin(), vold.end(), [model_volume](const PrintObjectRegions::VolumeExtents &l) { return l.volume_id < model_volume->id(); });
                        if (it != vold.end() && it->volume_id == model_volume->id())
                            layer_range.volumes.emplace_back(*it);
                    }
                } else {
                    transformed_its_bboxes_in_z_ranges(model_volume->mesh().its, trafo_for_bbox(object_trafo, model_volume->get_matrix(false)), ranges, bboxes, offset);
                    for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges)
                        if (auto &bbox = bboxes[&layer_range - layer_ranges.data()]; bbox.second)
                            layer_range.volumes.push_back({ model_volume->id(), bbox.first });
                }
            }
    }

    cached_volume_ids.clear();
    cached_volume_ids.reserve(model_volumes.size());
    for (const ModelVolume *v : model_volumes)
        if (model_volume_solid_or_modifier(*v))
            cached_volume_ids.emplace_back(v->id());
}

// Either a fresh PrintObject, or PrintObject regions were invalidated (merged, split).
// Generate PrintRegions from scratch.
static PrintObjectRegions* generate_print_object_regions(
    PrintObjectRegions                          *print_object_regions_old,
    const ModelVolumePtrs                       &model_volumes,
    const LayerRanges                           &model_layer_ranges,
    const PrintRegionConfig                     &default_region_config,
    const Transform3d                           &trafo,
    size_t                                       num_extruders,
    const float                                  xy_contour_compensation,
    const std::vector<unsigned int>             & painting_extruders,
    std::vector<int>                            & variant_index,
    const bool                                   has_painted_fuzzy_skin,
    // Per-part gradient: 1-based-indexed bit vector; slot s is per-part-gradient when
    // slot_per_part_enabled[s-1] is true. Empty / all-false vector preserves legacy behavior.
    const std::vector<bool>                     &slot_per_part_enabled = {})
{
    // Reuse the old object or generate a new one.
    auto out = print_object_regions_old ? std::unique_ptr<PrintObjectRegions>(print_object_regions_old) : std::make_unique<PrintObjectRegions>();
    auto &all_regions          = out->all_regions;
    auto &layer_ranges_regions = out->layer_ranges;

    all_regions.clear();

    bool reuse_old = print_object_regions_old && !print_object_regions_old->layer_ranges.empty();

    if (reuse_old) {
        // Reuse old bounding boxes of some ModelVolumes and their ranges.
        // Verify that the old ranges match the new ranges.
        assert(model_layer_ranges.size() == layer_ranges_regions.size());
        for (const auto &range : model_layer_ranges) {
            PrintObjectRegions::LayerRangeRegions &r = layer_ranges_regions[&range - &*model_layer_ranges.begin()];
            assert(range.layer_height_range == r.layer_height_range);
            // If model::assign_copy() is called, layer_ranges_regions is copied thus the pointers to configs are lost.
            r.config = range.config;
            r.volume_regions.clear();
            r.painted_regions.clear();
            r.fuzzy_skin_painted_regions.clear();
        }
    } else {
        out->trafo_bboxes = trafo;
        layer_ranges_regions.reserve(model_layer_ranges.size());
        for (const auto &range : model_layer_ranges)
            layer_ranges_regions.push_back({ range.layer_height_range, range.config });
    }

    const bool is_mm_painted = num_extruders > 1 && std::any_of(model_volumes.cbegin(), model_volumes.cend(), [](const ModelVolume *mv) { return mv->is_mm_painted(); });
    update_volume_bboxes(layer_ranges_regions, out->cached_volume_ids, model_volumes, out->trafo_bboxes, is_mm_painted ? 0.f : std::max(0.f, xy_contour_compensation));

    std::vector<PrintRegion*> region_set;
    // Look up or create a PrintRegion. The optional volume_tag, when valid (non-zero ObjectID),
    // augments the lookup key with a per-volume dimension so that two ModelVolumes sharing the
    // same PrintRegionConfig get separate PrintRegions (and therefore separate LayerRegions).
    // Default-constructed (invalid) tag preserves the original config-only de-duplication.
    auto get_create_region = [&region_set, &all_regions](PrintRegionConfig &&config, ObjectID volume_tag = ObjectID()) -> PrintRegion* {
        size_t hash = config.hash();
        auto it = Slic3r::lower_bound_by_predicate(region_set.begin(), region_set.end(), [&config, hash, volume_tag](const PrintRegion* l) {
            if (l->config_hash() != hash) return l->config_hash() < hash;
            if (!(l->config() == config)) return l->config() < config;
            return l->gradient_volume_id() < volume_tag;
        });
        if (it != region_set.end()
            && (*it)->config_hash() == hash
            && (*it)->config() == config
            && (*it)->gradient_volume_id() == volume_tag)
            return *it;
        // Insert into a sorted array, it has O(n) complexity, but the calling algorithm has an O(n^2*log(n)) complexity anyways.
        all_regions.emplace_back(std::make_unique<PrintRegion>(std::move(config), hash, int(all_regions.size()), volume_tag));
        PrintRegion *region = all_regions.back().get();
        region_set.emplace(it, region);
        return region;
    };

    // Per-part gradient: count how many printable model-part volumes in this object would
    // be tagged for each per-part-enabled gradient slot. We only tag a region when the slot
    // has at least 2 users in this object — single-user slots gain nothing from per-volume
    // splitting and would only add region count overhead.
    std::vector<int> per_part_volume_users;
    if (!slot_per_part_enabled.empty()) {
        per_part_volume_users.assign(slot_per_part_enabled.size(), 0);
        for (const ModelVolume *mv : model_volumes) {
            if (! mv->is_model_part())
                continue;
            const DynamicPrintConfig *range_cfg = layer_ranges_regions.empty() ? nullptr : layer_ranges_regions.front().config;
            PrintRegionConfig vol_cfg = region_config_from_model_volume(default_region_config, range_cfg, *mv, num_extruders, variant_index);
            for (unsigned int s_1based : { (unsigned int)vol_cfg.wall_filament.value,
                                            (unsigned int)vol_cfg.sparse_infill_filament.value,
                                            (unsigned int)vol_cfg.solid_infill_filament.value }) {
                if (s_1based >= 1
                    && size_t(s_1based - 1) < slot_per_part_enabled.size()
                    && slot_per_part_enabled[s_1based - 1])
                    ++per_part_volume_users[s_1based - 1];
            }
        }
    }
    auto compute_volume_tag = [&](const PrintRegionConfig &cfg, const ModelVolume &mv) -> ObjectID {
        if (per_part_volume_users.empty())
            return ObjectID();
        auto qualifies = [&](unsigned int s_1based) {
            return s_1based >= 1
                && size_t(s_1based - 1) < slot_per_part_enabled.size()
                && slot_per_part_enabled[s_1based - 1]
                && per_part_volume_users[s_1based - 1] >= 2;
        };
        if (qualifies((unsigned int)cfg.wall_filament.value)
            || qualifies((unsigned int)cfg.sparse_infill_filament.value)
            || qualifies((unsigned int)cfg.solid_infill_filament.value)) {
            return mv.id();
        }
        return ObjectID();
    };

    // Chain the regions in the order they are stored in the volumes list.
    for (int volume_id = 0; volume_id < int(model_volumes.size()); ++ volume_id) {
        const ModelVolume &volume = *model_volumes[volume_id];
        if (model_volume_solid_or_modifier(volume)) {
            for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges_regions)
                if (const PrintObjectRegions::BoundingBox *bbox = find_volume_extents(layer_range, volume); bbox) {
                    if (volume.is_model_part()) {
                        // Add a model volume, assign an existing region or generate a new one.
                        PrintRegionConfig vol_cfg = region_config_from_model_volume(default_region_config, layer_range.config, volume, num_extruders, variant_index);
                        ObjectID volume_tag = compute_volume_tag(vol_cfg, volume);
                        layer_range.volume_regions.push_back({
                            &volume, -1,
                            get_create_region(std::move(vol_cfg), volume_tag),
                            bbox
                        });
                    } else if (volume.is_negative_volume()) {
                        // Add a negative (subtractor) volume. Such volume has neither region nor parent volume assigned.
                        layer_range.volume_regions.push_back({ &volume, -1, nullptr, bbox });
                    } else {
                        assert(volume.is_modifier());
                        // Modifiers may be chained one over the other. Check for overlap, merge DynamicPrintConfigs.
                        bool added = false;
                        int  parent_model_part_id = -1;
                        for (int parent_region_id = int(layer_range.volume_regions.size()) - 1; parent_region_id >= 0; -- parent_region_id) {
                            const PrintObjectRegions::VolumeRegion &parent_region = layer_range.volume_regions[parent_region_id];
                            const ModelVolume                      &parent_volume = *parent_region.model_volume;
                            if (parent_volume.is_model_part() || parent_volume.is_modifier())
                                if (PrintObjectRegions::BoundingBox parent_bbox = find_modifier_volume_extents(layer_range, parent_region_id); parent_bbox.intersects(*bbox)) {
                                    // Only create new region for a modifier, which actually modifies config of it's parent.
                                    if (PrintRegionConfig config = region_config_from_model_volume(parent_region.region->config(), nullptr, volume, num_extruders, variant_index);
                                        config != parent_region.region->config()) {
                                        added = true;
                                        layer_range.volume_regions.push_back({ &volume, parent_region_id, get_create_region(std::move(config)), bbox });
                                    } else if (parent_model_part_id == -1 && parent_volume.is_model_part())
                                        parent_model_part_id = parent_region_id;
                                }
                        }
                        if (! added && parent_model_part_id >= 0)
                            // This modifier does not override any printable volume's configuration, however it may in the future.
                            // Store it so that verify_update_print_object_regions() will handle this modifier correctly if its configuration changes.
                            layer_range.volume_regions.push_back({ &volume, parent_model_part_id, layer_range.volume_regions[parent_model_part_id].region, bbox });
                    }
                }
            }
    }

    // Finally add painting regions.
    for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges_regions) {
        for (unsigned int painted_extruder_id : painting_extruders)
            for (int parent_region_id = 0; parent_region_id < int(layer_range.volume_regions.size()); ++ parent_region_id)
                if (const PrintObjectRegions::VolumeRegion &parent_region = layer_range.volume_regions[parent_region_id];
                    parent_region.model_volume->is_model_part() || parent_region.model_volume->is_modifier()) {
                    PrintRegionConfig cfg = painted_region_config(layer_range, parent_region_id, painted_extruder_id, default_region_config);
                    layer_range.painted_regions.push_back({ painted_extruder_id, parent_region_id, get_create_region(std::move(cfg))});
                }
        // Sort the regions by parent region::print_object_region_id() and extruder_id to help the slicing algorithm when applying MMU segmentation.
        std::sort(layer_range.painted_regions.begin(), layer_range.painted_regions.end(), [&layer_range](auto &l, auto &r) {
            int lid = layer_range.volume_regions[l.parent].region->print_object_region_id();
            int rid = layer_range.volume_regions[r.parent].region->print_object_region_id();
            return lid < rid || (lid == rid && l.extruder_id < r.extruder_id); });
    }

    if (has_painted_fuzzy_skin) {
        using FuzzySkinParentType = PrintObjectRegions::FuzzySkinPaintedRegion::ParentType;

        for (PrintObjectRegions::LayerRangeRegions &layer_range : layer_ranges_regions) {
            // FuzzySkinPaintedRegion can override different parts of the Layer than PaintedRegions,
            // so FuzzySkinPaintedRegion has to point to both VolumeRegion and PaintedRegion.
            for (int parent_volume_region_id = 0; parent_volume_region_id < int(layer_range.volume_regions.size()); ++parent_volume_region_id) {
                if (const PrintObjectRegions::VolumeRegion &parent_volume_region = layer_range.volume_regions[parent_volume_region_id]; parent_volume_region.model_volume->is_model_part() || parent_volume_region.model_volume->is_modifier()) {
                    PrintRegionConfig cfg = parent_volume_region.region->config();
                    if (cfg.fuzzy_skin.value != FuzzySkinType::Disabled_fuzzy) cfg.fuzzy_skin.value = FuzzySkinType::All;
                    layer_range.fuzzy_skin_painted_regions.push_back({FuzzySkinParentType::VolumeRegion, parent_volume_region_id, get_create_region(std::move(cfg))});
                }
            }

            for (int parent_painted_regions_id = 0; parent_painted_regions_id < int(layer_range.painted_regions.size()); ++parent_painted_regions_id) {
                const PrintObjectRegions::PaintedRegion &parent_painted_region = layer_range.painted_regions[parent_painted_regions_id];

                PrintRegionConfig cfg = parent_painted_region.region->config();
                if (cfg.fuzzy_skin.value != FuzzySkinType::Disabled_fuzzy) cfg.fuzzy_skin.value = FuzzySkinType::All;
                layer_range.fuzzy_skin_painted_regions.push_back({FuzzySkinParentType::PaintedRegion, parent_painted_regions_id, get_create_region(std::move(cfg))});
            }

            // Sort the regions by parent region::print_object_region_id() to help the slicing algorithm when applying fuzzy skin segmentation.
            std::sort(layer_range.fuzzy_skin_painted_regions.begin(), layer_range.fuzzy_skin_painted_regions.end(), [&layer_range](auto &l, auto &r) {
                return l.parent_print_object_region_id(layer_range) < r.parent_print_object_region_id(layer_range);
            });
        }
    }

    // Save the slot_per_part_enabled bit vector that produced these regions, so the
    // guard in Print::apply can detect changes on the next call (even when
    // PrintRegionConfig itself did not change). Always write — including an empty
    // vector when no mixed filament exists — so the snapshot always reflects the
    // exact input used to generate the current regions.
    out->last_slot_per_part_enabled = slot_per_part_enabled;
    return out.release();
}

// 两份 nozzle map 里各耗材是否仍属于同一组；同组内换到哪个具体喷嘴不算变化。
static bool same_ams_grouping(const std::vector<int> &old_map, const std::vector<int> &new_map, int ams_idx)
{
    return old_map.size() == new_map.size() &&
        std::equal(old_map.begin(), old_map.end(), new_map.begin(),
                   [ams_idx](int old_nozzle, int new_nozzle) { return (old_nozzle == ams_idx) == (new_nozzle == ams_idx); });
}

// Materials printed by this object. The effective support gap is stored in PrintObjectConfig, so each object
// must be classified independently rather than inheriting a plate-wide material combination.
static std::vector<SupportMaterialProperties> collect_model_filament_materials(const ModelObject &model_object,
                                                                               const DynamicPrintConfig &full_config)
{
    std::vector<SupportMaterialProperties> out;
    std::set<int> filament_ids;
    const auto *types = full_config.option<ConfigOptionStrings>("filament_type");
    const auto *names = full_config.option<ConfigOptionStrings>("filament_settings_id");
    const GlobalFeatureFilaments global_features = GlobalFeatureFilaments::from_full_config(full_config);
    auto collect_explicit_filaments = [&filament_ids](const auto &config) {
        for (const char *key : {"extruder", "wall_filament", "sparse_infill_filament", "solid_infill_filament"}) {
            if (config.has(key)) {
                const int filament_id = config.option(key)->getInt();
                if (filament_id > 0)
                    filament_ids.insert(filament_id);
            }
        }
    };
    for (const ModelVolume *mv : model_object.volumes) {
        if (mv == nullptr)
            continue;
        if (mv->is_model_part()) {
            for (int filament_id : mv->get_extruders(global_features))
                if (filament_id > 0)
                    filament_ids.insert(filament_id);
        } else if (mv->is_modifier())
            collect_explicit_filaments(mv->config);
    }
    for (const auto &layer_range : model_object.layer_config_ranges)
        collect_explicit_filaments(layer_range.second);
    out.reserve(filament_ids.size());
    for (int filament_id : filament_ids) {
        const size_t idx = size_t(filament_id - 1);
        SupportMaterialProperties material;
        if (types != nullptr && idx < types->values.size())
            material.type = types->values[idx];
        if (names != nullptr && idx < names->values.size())
            material.name = support_recommended_material_name(names->values[idx]);
        // Keep unknown materials: they must fail name/type rules instead of being omitted from "all materials".
        out.emplace_back(std::move(material));
    }
    return out;
}

struct MultiNozzleSupportCombo
{
    bool zero_top    { false };
    bool zero_bottom { false };
};

// BBS multi-diameter: the support z distances are resolved per nozzle here, which would override the zero gap a
// support material combination needs. The object takes the zero gaps of the recommendation for all its materials,
// the same one the support interface suggestion offers.
static MultiNozzleSupportCombo multi_nozzle_support_combo(const DynamicPrintConfig &full_config, const PrintObjectConfig &object_config,
                                                          const ModelObject &model_object)
{
    MultiNozzleSupportCombo combo;
    const int interface = object_config.support_interface_filament.value;
    // Without top interface layers there is no support contact surface to classify. Keep the regular
    // multi-diameter automatic gap; a default interface is likewise resolved dynamically.
    if (object_config.support_interface_top_layers.value <= 0 || interface <= 0)
        return combo;

    const std::vector<SupportMaterialProperties> model_materials =
        collect_model_filament_materials(model_object, full_config);
    if (model_materials.empty())
        return combo;

    const auto *types   = full_config.option<ConfigOptionStrings>("filament_type");
    const auto *names   = full_config.option<ConfigOptionStrings>("filament_settings_id");
    const auto *soluble = full_config.option<ConfigOptionBools>("filament_soluble");
    const auto *support = full_config.option<ConfigOptionBools>("filament_is_support");
    auto string_at = [](const ConfigOptionStrings *opt, int id) {
        return opt != nullptr && id > 0 && size_t(id) <= opt->values.size() ? opt->values[id - 1] : std::string();
    };
    auto bool_at = [](const ConfigOptionBools *opt, int id) {
        return opt != nullptr && id > 0 && size_t(id) <= opt->values.size() && opt->values[id - 1];
    };
    const SupportMaterialProperties interface_material {
        support_recommended_material_name(string_at(names, interface)),
        string_at(types, interface),
        bool_at(soluble, interface),
        bool_at(support, interface)
    };

    const auto       *printer_model_opt = full_config.option<ConfigOptionString>("printer_model");
    const std::string printer_model     = printer_model_opt != nullptr ? printer_model_opt->value : std::string();

    const SupportMaterialCombination result =
        evaluate_support_material_combination(interface_material, model_materials, printer_model);
    combo.zero_top    = result.zero_top;
    combo.zero_bottom = result.zero_bottom;
    return combo;
}

Print::ApplyStatus Print::apply(const Model &model, DynamicPrintConfig new_full_config, bool extruder_applied)
{
#ifdef _DEBUG
    check_model_ids_validity(model);
#endif /* _DEBUG */

    //BBS: add more logs
    BOOST_LOG_TRIVIAL(info) << boost::format("enter");
    // Normalize the config.
	new_full_config.option("print_settings_id",            true);
	new_full_config.option("filament_settings_id",         true);
	new_full_config.option("printer_settings_id",          true);

    // BBS
    std::vector <unsigned int> used_filaments = this->extruders(true);

    std::unordered_set <unsigned int> used_filament_set(used_filaments.begin(), used_filaments.end());

    auto* is_mixed_opt = new_full_config.option<ConfigOptionBools>("filament_is_mixed");
    auto* comp_strs_opt = new_full_config.option<ConfigOptionStrings>("filament_mixed_components");
    if (is_mixed_opt && comp_strs_opt && has_any_mixed_filament(is_mixed_opt->values)) {
        auto expanded = expand_mixed_filaments(used_filaments, is_mixed_opt->values, comp_strs_opt->values);
        used_filament_set.insert(expanded.begin(), expanded.end());
    }

    //new_full_config.normalize_fdm(used_filaments);
    new_full_config.normalize_fdm_1();
    DynamicConfig changed_keys_ori_values;
    t_config_option_keys changed_keys = new_full_config.normalize_fdm_2(objects().size(), used_filaments.size(), &changed_keys_ori_values);
    if (changed_keys.size() > 0) {
        BOOST_LOG_TRIVIAL(info) << boost::format("got changed_keys, size=%1%")%changed_keys.size();
        for (int i = 0; i < changed_keys.size(); i++)
        {
            BOOST_LOG_TRIVIAL(info) << boost::format("i=%1%, key=%2%")%i %changed_keys[i];
        }
    }
    const ConfigOption* enable_support_option = new_full_config.option("enable_support");
    if (enable_support_option && enable_support_option->getBool())
        m_support_used = true;
    else
        m_support_used = false;

    // check if filament ebnable scarf seam
    bool has_scarf_joint_seam = false;
    {
        std::vector<int> scarf_seam_type = new_full_config.option<ConfigOptionEnumsGeneric>("filament_scarf_seam_type")->values;
        const GlobalFeatureFilaments global_features = GlobalFeatureFilaments::from_full_config(new_full_config);
        auto check_object_scarf_seam_type = [&global_features](const std::vector<int> scarf_seam_type, const ModelObject *mo) {
            //get filament scarf seam type
            if (!mo->printable)
                return false;
            //check volumes
            for (ModelVolume *mv : mo->volumes) {
               std::vector<int> volume_extruders = mv->get_extruders(global_features);
               for (int filament_id : volume_extruders) {
                   // A volume can name a filament past the configured count (as the custom G-code
                   // check below allows for); treat it as having no scarf seam.
                   if (filament_id > 0 && size_t(filament_id) <= scarf_seam_type.size() && scarf_seam_type[filament_id - 1] != 0) {
                       return true;
                   }

               }
            }

            // check layer range
            for (auto layer_range : mo->layer_config_ranges) {
                if(layer_range.second.has("extruder"))
                    if (int id = layer_range.second.option("extruder")->getInt(); id > 0 && size_t(id) <= scarf_seam_type.size() && scarf_seam_type[id - 1] != 0)
                        return true;
            }

            return false;

        };

        //check custom gcode
        auto check_gcode_scarf_seam_type = [](const std::vector<int> scarf_seam_type, const Model &model) {
            auto it = model.plates_custom_gcodes.begin();

            while (it != model.plates_custom_gcodes.end()) {
                const CustomGCode::Info &gcode_info = it->second;
                auto item = gcode_info.gcodes.begin();
                while (item != gcode_info.gcodes.end()) {
                    if (item->type == CustomGCode::Type::ToolChange && item->extruder > 0 && size_t(item->extruder) <= scarf_seam_type.size() && scarf_seam_type[item->extruder - 1] != 0)
                        return true;
                    item++;
                }
                it++;
            }

            return false;
        };

        // check custon_gcode
        has_scarf_joint_seam = (CustomGCode::tool_changes_active(new_full_config) && check_gcode_scarf_seam_type(scarf_seam_type, model)) ||
            std::any_of(model.objects.begin(), model.objects.end(), [scarf_seam_type, &check_object_scarf_seam_type](const ModelObject *obj) {
            return check_object_scarf_seam_type(scarf_seam_type, obj);
        });



        if (has_scarf_joint_seam) {
            new_full_config.set("has_scarf_joint_seam", true);
        }
    }

    if (!has_scarf_joint_seam) { // check scarf seam setting
        const auto &o = model.objects;

        has_scarf_joint_seam = std::any_of(o.begin(), o.end(), [&new_full_config](ModelObject *obj) {
            return obj->get_config_value<ConfigOptionBool>(new_full_config, "enable_circle_compensation")
                ->value && obj->get_config_value<ConfigOptionBool>(new_full_config, "apply_scarf_seam_on_circles")
                ->value;
        });

        if (has_scarf_joint_seam) {
            new_full_config.set("has_scarf_joint_seam", true);
        }

        BOOST_LOG_TRIVIAL(info) << "has_scarf_joint_seam:" << has_scarf_joint_seam;
    }

    if (!has_scarf_joint_seam) { // check scarf seam setting
        const auto &o = model.objects;
        const auto  opt_has_scarf_joint_seam = [](const DynamicConfig &c) {
            return c.has("override_filament_scarf_seam_setting") && c.opt_bool("override_filament_scarf_seam_setting") && c.has("seam_slope_type") &&
                   c.opt_enum<SeamScarfType>("seam_slope_type") != SeamScarfType::None;
        };

        has_scarf_joint_seam = std::any_of(o.begin(), o.end(), [&new_full_config, &opt_has_scarf_joint_seam](ModelObject *obj) {
            return obj->get_config_value<ConfigOptionEnum<SeamScarfType>>(new_full_config, "seam_slope_type")->value != SeamScarfType::None ||
                   std::any_of(obj->volumes.begin(), obj->volumes.end(),
                               [&opt_has_scarf_joint_seam](const ModelVolume *v) { return opt_has_scarf_joint_seam(v->config.get()); }) ||
                   std::any_of(obj->layer_config_ranges.begin(), obj->layer_config_ranges.end(),
                               [&opt_has_scarf_joint_seam](const auto &r) { return opt_has_scarf_joint_seam(r.second.get()); });
        });

        if (has_scarf_joint_seam) {
            new_full_config.set("has_scarf_joint_seam", true);
        }

        BOOST_LOG_TRIVIAL(info) << "has_scarf_joint_seam:" << has_scarf_joint_seam;
    }

    //apply extruder related values
    std::vector<int> print_variant_index;
    std::vector<std::vector<NozzleVolumeType>> nozzle_volume_types;
    int extruder_count = 1, extruder_volume_type_count = 1;
    bool different_extruder = false;

    different_extruder = new_full_config.support_different_extruders(extruder_count);
    extruder_volume_type_count = new_full_config.get_extruder_nozzle_volume_count(extruder_count, nozzle_volume_types);
    if (!extruder_applied) {
        if ((extruder_count > 1) || different_extruder) {
            new_full_config.update_values_to_printer_extruders(new_full_config, extruder_count, extruder_volume_type_count, nozzle_volume_types, printer_options_with_variant_2, "printer_extruder_id", "printer_extruder_variant", 2);
            new_full_config.update_values_to_printer_extruders(new_full_config, extruder_count, extruder_volume_type_count, nozzle_volume_types, printer_options_with_variant_1, "printer_extruder_id", "printer_extruder_variant");
            //update print config related with variants
            print_variant_index = new_full_config.update_values_to_printer_extruders(new_full_config, extruder_count, extruder_volume_type_count, nozzle_volume_types, print_options_with_variant, "print_extruder_id", "print_extruder_variant");
        }
        else
            print_variant_index.resize(1, 0);

        m_ori_full_print_config = new_full_config;

        auto group_result = this->get_nozzle_group_result();
        std::set<std::string> filament_keys = filament_options_with_variant;
        filament_keys.insert("filament_self_index");
        if (group_result && group_result->is_support_dynamic_nozzle_map()) {
            std::unordered_map<int, std::vector<ExtruderNozleInfo>> filament_extruder_map;
            auto filament_count = m_config.option<ConfigOptionStrings>("filament_type")->size();
            auto extruder_type  = m_config.option<ConfigOptionEnumsGeneric>("extruder_type")->values;

            for (int fidx = 0; fidx < filament_count; ++fidx) {
                auto                        used_nozzles = group_result->get_nozzles_for_filament(fidx);
                std::set<ExtruderNozleInfo> extruder_nozzle_set;
                for (auto nozzle : used_nozzles) {
                    ExtruderNozleInfo tmp;
                    tmp.extruder_type      = ExtruderType(extruder_type[nozzle.extruder_id]);
                    tmp.nozzle_volume_type = nozzle.volume_type;
                    extruder_nozzle_set.insert(tmp);
                }
                filament_extruder_map[fidx] = std::vector<ExtruderNozleInfo>(extruder_nozzle_set.begin(), extruder_nozzle_set.end());
            }
            new_full_config.update_filament_config_values_for_multiple_extruders(m_ori_full_print_config, filament_extruder_map, extruder_count, extruder_volume_type_count,
                                                                                 filament_keys, "filament_self_index", "filament_extruder_variant");
        } else if ((extruder_count > 1) || different_extruder) {
            new_full_config.update_values_to_printer_extruders_for_multiple_filaments(m_ori_full_print_config, extruder_count, extruder_volume_type_count, filament_keys,
                                                                                      "filament_self_index", "filament_extruder_variant");
        }
    }
    else {
        //should not come here, we can not get the result of print_variant, for the values have been updated
        //we just use the default values here
        auto variant_opt = dynamic_cast<const ConfigOptionStrings *>(new_full_config.option("printer_extruder_variant"));
        print_variant_index.resize(variant_opt->values.size());
        for (int e_index = 0; e_index < variant_opt->values.size(); e_index++)
        {
            print_variant_index[e_index] = e_index;
        }
    }
    auto opt_filament_map = new_full_config.option<ConfigOptionInts>("filament_map");
    std::vector<int> filament_maps = opt_filament_map ? opt_filament_map->values : std::vector<int>{1};

    // Find modified keys of the various configs. Resolve overrides extruder retract values by filament profiles.
    DynamicPrintConfig   filament_overrides;
    //BBS: add plate index
    t_config_option_keys print_diff       = print_config_diffs(m_config, new_full_config, filament_overrides, this->m_plate_index, filament_maps);
    t_config_option_keys full_config_diff = full_print_config_diffs(m_full_print_config, new_full_config, this->m_plate_index);
    // multi_nozzle_diameter_mode is project-only and deliberately not part of the static PrintConfig
    // object layout. Once an old full config exists, only an actual mode transition invalidates slicing.
    if (m_full_print_config.option("multi_nozzle_diameter_mode") != nullptr &&
        multi_nozzle_diameter_mode_enabled(m_full_print_config) != multi_nozzle_diameter_mode_enabled(new_full_config))
        print_diff.emplace_back("multi_nozzle_diameter_mode");
    // Collect changes to object and region configs.
    t_config_option_keys object_diff      = m_default_object_config.diff(new_full_config);
    t_config_option_keys region_diff      = m_default_region_config.diff(new_full_config);

    //BBS: process the filament_map related logic
    std::unordered_set<std::string> print_diff_set(print_diff.begin(), print_diff.end());
    if (!print_diff_set.empty() && print_diff_set.find("filament_map_mode") == print_diff_set.end())
    {
        FilamentMapMode map_mode = new_full_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value;
        if (is_auto_filament_map_mode(map_mode)) {
            if (print_diff_set.find("filament_map") != print_diff_set.end()) {
                print_diff_set.erase("filament_map");
                //full_config_diff.erase("filament_map");
                ConfigOptionInts* old_opt = m_full_print_config.option<ConfigOptionInts>("filament_map", true);
                ConfigOptionInts* new_opt = new_full_config.option<ConfigOptionInts>("filament_map", true);
                old_opt->set(new_opt);
                m_config.filament_map = *new_opt;
            }
            // With multi-diameter mode on the flow is the user's per-filament selection rather than a
            // grouping result, so a change must regroup.
            if (print_diff_set.find("filament_volume_map") != print_diff_set.end() &&
                !multi_nozzle_diameter_mode_enabled(new_full_config)) {
                print_diff_set.erase("filament_volume_map");
                //full_config_diff.erase("filament_volume_map");
                ConfigOptionInts* old_opt = m_full_print_config.option<ConfigOptionInts>("filament_volume_map", true);
                ConfigOptionInts* new_opt = new_full_config.option<ConfigOptionInts>("filament_volume_map", true);
                old_opt->set(new_opt);
                m_config.filament_volume_map = *new_opt;
            }
            if (print_diff_set.find("filament_nozzle_map") != print_diff_set.end()) {
                print_diff_set.erase("filament_nozzle_map");
                //full_config_diff.erase("filament_nozzle_map");
                ConfigOptionInts* old_opt = m_full_print_config.option<ConfigOptionInts>("filament_nozzle_map", true);
                ConfigOptionInts* new_opt = new_full_config.option<ConfigOptionInts>("filament_nozzle_map", true);
                old_opt->set(new_opt);
                m_config.filament_nozzle_map = *new_opt;
            }
        }
        else {
            const bool single_ext_multi_nozzle = is_single_ext_multi_nozzle(new_full_config);
            // 该机型靠 extruder_ams_count 判断外接 AMS，手动模式也要同步到 m_config；其余机型只用于自动分组。
            if (!single_ext_multi_nozzle)
                print_diff_set.erase("extruder_ams_count");
            if (map_mode == fmmManual) {
                if (single_ext_multi_nozzle && print_diff_set.find("filament_nozzle_map") != print_diff_set.end()) {
                    ConfigOptionInts* old_opt = m_full_print_config.option<ConfigOptionInts>("filament_nozzle_map", true);
                    ConfigOptionInts* new_opt = new_full_config.option<ConfigOptionInts>("filament_nozzle_map", true);
                    // 该机型 filament_map 恒为全 1，AMS 组与固定组的划分只存在于这个 key：
                    // 手动分组时用户在弹窗里跨组拖动耗材只体现在这里，擦了 psWipeTower 不失效、分组不会重算。
                    // 组归属没变则只是后端把固定组耗材回写成具体喷嘴号，仍要擦掉，否则每切一次又触发一次。
                    if (same_ams_grouping(m_config.filament_nozzle_map.values, new_opt->values, get_effective_ams_nozzle_idx(new_full_config))) {
                        print_diff_set.erase("filament_nozzle_map");
                        old_opt->set(new_opt);
                        m_config.filament_nozzle_map = *new_opt;
                    }
                } else if (!single_ext_multi_nozzle) {
                    print_diff_set.erase("filament_nozzle_map");
                }
            }
            std::vector<int> old_filament_map = m_config.filament_map.values;
            std::vector<int> new_filament_map = new_full_config.option<ConfigOptionInts>("filament_map", true)->values;

            std::vector<int> old_filament_volume_map = m_config.filament_volume_map.values;
            std::vector<int> new_filament_volume_map = new_full_config.option<ConfigOptionInts>("filament_volume_map", true)->values;

            if (old_filament_map.size() == new_filament_map.size())
            {
                bool same_map = true;
                for (size_t index = 0; index < old_filament_map.size(); index++)
                {
                    if ((old_filament_map[index] == new_filament_map[index])
                        || (used_filament_set.find(index) == used_filament_set.end()))
                        continue;
                    else {
                        same_map = false;
                        break;
                    }
                }
                if (same_map) {
                    print_diff_set.erase("filament_map");

                    const auto& retract_keys = print_config_def.extruder_retract_keys();
                    const std::string filament_prefix = "filament_";
                    std::vector<int> old_f_map_indices(old_filament_map.size(), 0);
                    for (size_t i = 0; i < old_filament_map.size(); i++)
                        old_f_map_indices[i] = old_filament_map[i] - 1;

                    for (const auto& rk : retract_keys) {
                        if (print_diff_set.find(rk) == print_diff_set.end())
                            continue;
                        const ConfigOption* opt_old   = m_config.option(rk);
                        const ConfigOption* opt_new_m = new_full_config.option(rk);
                        const ConfigOption* opt_new_f = new_full_config.option(filament_prefix + rk);
                        if (opt_old && opt_new_m && opt_new_f) {
                            const auto *filament_values = static_cast<const ConfigOptionVectorBase *>(opt_new_f);
                            auto old_row_indices = filament_override_default_indices(rk, filament_values->size(), new_full_config, old_f_map_indices);
                            std::unique_ptr<ConfigOption> opt_recomputed(opt_new_m->clone());
                            opt_recomputed->apply_override(opt_new_f, old_row_indices);
                            if (*opt_old == *opt_recomputed)
                                print_diff_set.erase(rk);
                        }
                    }
                }
            }
        }
        if (print_diff_set.size() != print_diff.size())
            print_diff.assign(print_diff_set.begin(), print_diff_set.end());
    }

    //filament_map_2
    m_config.filament_map_2.values = filament_maps;
    auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(new_full_config.option("extruder_type"));
    auto opt_filament_volume_maps = dynamic_cast<const ConfigOptionInts*>(new_full_config.option("filament_volume_map"));
    auto opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(new_full_config.option("nozzle_volume_type"));
    for (int index = 0; opt_extruder_type && opt_nozzle_volume_type && index < filament_maps.size(); index++)
    {
        ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(filament_maps[index] - 1));
        NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(filament_maps[index] - 1));
        if ((extruder_volume_type_count > extruder_count) && opt_filament_volume_maps && (opt_filament_volume_maps->values.size() > index))
                nozzle_volume_type = (NozzleVolumeType)(opt_filament_volume_maps->values[index]);
        m_config.filament_map_2.values[index] = new_full_config.get_index_for_extruder(filament_maps[index], "print_extruder_id", extruder_type, nozzle_volume_type, "print_extruder_variant");
    }

    // Do not use the ApplyStatus as we will use the max function when updating apply_status.
    unsigned int apply_status = APPLY_STATUS_UNCHANGED;
    auto update_apply_status = [&apply_status](bool invalidated)
        { apply_status = std::max<unsigned int>(apply_status, invalidated ? APPLY_STATUS_INVALIDATED : APPLY_STATUS_CHANGED); };
    if (! (print_diff.empty() && object_diff.empty() && region_diff.empty())) {
        update_apply_status(false);
        //BBS: add more logs
        BOOST_LOG_TRIVIAL(info) << boost::format("got print_diff %1%, object_diff %2%, region_diff %3%, set status to APPLY_STATUS_CHANGED")%print_diff.size() %object_diff.size() %region_diff.size();
    }

    // Grab the lock for the Print / PrintObject milestones.
	std::scoped_lock<std::mutex> lock(this->state_mutex());

    // The following call may stop the background processing.
    if (! print_diff.empty())
        update_apply_status(this->invalidate_state_by_config_options(new_full_config, print_diff));

    // Apply variables to placeholder parser. The placeholder parser is used by G-code export,
    // which should be stopped if print_diff is not empty.
    size_t num_extruders  = m_config.filament_diameter.size();
    bool   num_extruders_changed  = false;
    if (! full_config_diff.empty()) {
        //BBS: add more logs
        BOOST_LOG_TRIVIAL(info) << boost::format("found full_config_diff changed.");
        update_apply_status(this->invalidate_step(psGCodeExport));
        m_placeholder_parser.clear_config();
        // Set the profile aliases for the PrintBase::output_filename()
		m_placeholder_parser.set("print_preset",              new_full_config.option("print_settings_id")->clone());
		m_placeholder_parser.set("filament_preset",           new_full_config.option("filament_settings_id")->clone());
		m_placeholder_parser.set("printer_preset",            new_full_config.option("printer_settings_id")->clone());
		// We want the filament overrides to be applied over their respective extruder parameters by the PlaceholderParser.
		// see "Placeholders do not respect filament overrides." GH issue #3649
		m_placeholder_parser.apply_config(filament_overrides);
	    // It is also safe to change m_config now after this->invalidate_state_by_config_options() call.
	    m_config.apply_only(new_full_config, print_diff, true);
	    //FIXME use move semantics once ConfigBase supports it.
        // Some filament_overrides may contain values different from new_full_config, but equal to m_config.
        // As long as these config options don't reallocate memory when copying, we are safe overriding a value, which is in use by a worker thread.
	    m_config.apply(filament_overrides);
	    // Handle changes to object config defaults
	    m_default_object_config.apply_only(new_full_config, object_diff, true);
	    // Handle changes to regions config defaults
	    m_default_region_config.apply_only(new_full_config, region_diff, true);
        //m_full_print_config = std::move(new_full_config);
        m_full_print_config = new_full_config;
        update_filament_self_index_cache();
        if (num_extruders  != m_config.filament_diameter.size()) {
            num_extruders  = m_config.filament_diameter.size();
            num_extruders_changed  = true;
        }
    }

    const bool multi_diameter_mode = multi_nozzle_diameter_mode_enabled(new_full_config);
    // Reads m_full_print_config, which holds new_full_config from here on: the config normalization below moves
    // new_full_config into it, and the retune pass after that still calls this.
    auto apply_multi_diameter_object_tuning =
        [this, multi_diameter_mode](PrintObjectConfig &config, const ModelObject &model_object,
                                    double default_support_nozzle) {
        if (! multi_diameter_mode)
            return;
        const unsigned int support_filament = config.support_interface_filament.value > 0 ?
            (unsigned int) config.support_interface_filament.value :
            (unsigned int) config.support_filament.value;
        const double nozzle_diameter = support_filament == 0 && default_support_nozzle > EPSILON ?
            default_support_nozzle :
            nozzle_diameter_for_filament(m_config, support_filament);
        const MultiNozzleSupportCombo combo = multi_nozzle_support_combo(m_full_print_config, config, model_object);
        // Like the other multi-diameter options, an object override does not apply: the project value is the
        // user's gap, and only auto follows the combination and nozzle.
        auto tune_gap = [&](ConfigOptionFloat &gap, const char *opt_key, bool zero,
                            double (*auto_gap)(const ConfigBase &, double, double)) {
            if (const double user_gap = project_support_z_distance(m_full_print_config, opt_key); user_gap >= 0.)
                gap.value = user_gap;
            else
                gap.value = zero ? 0. : auto_gap(m_full_print_config, nozzle_diameter, gap.value);
        };
        tune_gap(config.support_top_z_distance, "support_top_z_distance", combo.zero_top, multi_nozzle_support_top_z_distance);
        tune_gap(config.support_bottom_z_distance, "support_bottom_z_distance", combo.zero_bottom, multi_nozzle_support_bottom_z_distance);
    };
    // The support combination also depends on the filament properties, the volume filaments and the printer model,
    // so the tuning is redone on every apply in multi-diameter mode. An unchanged result diffs empty and
    // invalidates nothing.
    const bool multi_diameter_tuning_changed = multi_diameter_mode ||
        std::find(print_diff.begin(), print_diff.end(), "multi_nozzle_diameter_mode") != print_diff.end() ||
        std::find(print_diff.begin(), print_diff.end(), "filament_diameter_map") != print_diff.end();

    ModelObjectStatusDB model_object_status_db;

    // 1) Synchronize model objects.
    bool print_regions_reshuffled = false;
    if (model.id() != m_model.id()) {
        // Kill everything, initialize from scratch.
        // Stop background processing.
        this->call_cancel_callback();
        update_apply_status(this->invalidate_all_steps());
        for (PrintObject *object : m_objects) {
            model_object_status_db.add(*object->model_object(), ModelObjectStatus::Deleted);
			update_apply_status(object->invalidate_all_steps());
			delete object;
        }
        m_objects.clear();
        print_regions_reshuffled = true;
        m_model.assign_copy(model);
        // The Print's model keeps the custom G-codes as they take effect, so that everything reading
        // print.model() skips the ToolChange items that do not.
        for (auto &plate_custom_gcodes : m_model.plates_custom_gcodes)
            plate_custom_gcodes.second = CustomGCode::effective_custom_gcodes(plate_custom_gcodes.second, new_full_config);
		for (const ModelObject *model_object : m_model.objects)
			model_object_status_db.add(*model_object, ModelObjectStatus::New);
    } else {
        //BBS: replace model custom gcode with current plate custom gcode
        m_model.curr_plate_index = model.curr_plate_index;
        const CustomGCode::Info new_custom_gcodes = CustomGCode::effective_custom_gcodes(model.get_curr_plate_custom_gcodes(), new_full_config);
        if (m_model.get_curr_plate_custom_gcodes() != new_custom_gcodes) {
            const CustomGCode::Info &old_custom_gcodes = m_model.get_curr_plate_custom_gcodes();
            const bool tool_changes_differ = num_extruders > 1 &&
                custom_per_printz_gcodes_tool_changes_differ(old_custom_gcodes.gcodes, new_custom_gcodes.gcodes);
            update_apply_status(num_extruders_changed ||
                // Tool change G-codes are applied as color changes for a single extruder printer, no need to invalidate tool ordering.
                //FIXME The tool ordering may be invalidated unnecessarily if the custom_gcode_per_print_z.mode is not applicable
                // to the active print / model state, and then it is reset, so it is being applicable, but empty, thus the effect is the same.
                tool_changes_differ ?
                // The Tool Ordering and the Wipe Tower are no more valid.
                this->invalidate_steps({ psWipeTower, psGCodeExport }) :
                // There is no change in Tool Changes stored in custom_gcode_per_print_z, therefore there is no need to update Tool Ordering.
                this->invalidate_step(psGCodeExport));
            m_model.plates_custom_gcodes[m_model.curr_plate_index] = new_custom_gcodes;
        }
        if (model_object_list_equal(m_model, model)) {
            // The object list did not change.
			for (const ModelObject *model_object : m_model.objects)
				model_object_status_db.add(*model_object, ModelObjectStatus::Old);
        } else if (model_object_list_extended(m_model, model)) {
            // Add new objects. Their volumes and configs will be synchronized later.
            //BBS: we don't need to set invalid here, we judge it by comparing the print_object list
            //update_apply_status(this->invalidate_step(psGCodeExport));
            for (const ModelObject *model_object : m_model.objects)
                model_object_status_db.add(*model_object, ModelObjectStatus::Old);
            for (size_t i = m_model.objects.size(); i < model.objects.size(); ++ i) {
                model_object_status_db.add(*model.objects[i], ModelObjectStatus::New);
                m_model.objects.emplace_back(ModelObject::new_copy(*model.objects[i]));
				m_model.objects.back()->set_model(&m_model);
            }
            //BBS: add more logs
            BOOST_LOG_TRIVIAL(info) << boost::format("new model objects added.");
        } else {
            //BBS: add more logs
            BOOST_LOG_TRIVIAL(info) << boost::format("model object changed.");
            // Reorder the objects, add new objects.
            // First stop background processing before shuffling or deleting the PrintObjects in the object list.
            this->call_cancel_callback();
            //BBS: we don't need to set invalid here, we judge it by comparing the print_object list
            //update_apply_status(this->invalidate_step(psGCodeExport));
            // Second create a new list of objects.
            std::vector<ModelObject*> model_objects_old(std::move(m_model.objects));
            m_model.objects.clear();
            m_model.objects.reserve(model.objects.size());
            auto by_id_lower = [](const ModelObject *lhs, const ModelObject *rhs){ return lhs->id() < rhs->id(); };
            std::sort(model_objects_old.begin(), model_objects_old.end(), by_id_lower);
            for (const ModelObject *mobj : model.objects) {
                auto it = std::lower_bound(model_objects_old.begin(), model_objects_old.end(), mobj, by_id_lower);
                if (it == model_objects_old.end() || (*it)->id() != mobj->id()) {
                    // New ModelObject added.
					m_model.objects.emplace_back(ModelObject::new_copy(*mobj));
					m_model.objects.back()->set_model(&m_model);
                    model_object_status_db.add(*mobj, ModelObjectStatus::New);
                } else {
                    // Existing ModelObject re-added (possibly moved in the list).
                    m_model.objects.emplace_back(*it);
                    model_object_status_db.add(*mobj, ModelObjectStatus::Moved);
                }
            }
            bool deleted_any = false;
			for (ModelObject *&model_object : model_objects_old)
                if (model_object_status_db.add_if_new(*model_object, ModelObjectStatus::Deleted))
                    deleted_any = true;
                else
                    // Do not delete this ModelObject instance.
                    model_object = nullptr;
            if (deleted_any) {
                // Delete PrintObjects of the deleted ModelObjects.
                PrintObjectPtrs print_objects_old = std::move(m_objects);
                m_objects.clear();
                m_objects.reserve(print_objects_old.size());
                for (PrintObject *print_object : print_objects_old) {
                    const ModelObjectStatus &status = model_object_status_db.get(*print_object->model_object());
                    if (status.status == ModelObjectStatus::Deleted) {
                        update_apply_status(print_object->invalidate_all_steps());
                        delete print_object;
                    } else
                        m_objects.emplace_back(print_object);
                }
                for (ModelObject *model_object : model_objects_old)
                    delete model_object;
                print_regions_reshuffled = true;
            }
        }
    }

    // 2) Map print objects including their transformation matrices.
    PrintObjectStatusDB print_object_status_db(m_objects);

    // 3) Synchronize ModelObjects & PrintObjects.
    const std::initializer_list<ModelVolumeType> solid_or_modifier_types { ModelVolumeType::MODEL_PART, ModelVolumeType::NEGATIVE_VOLUME, ModelVolumeType::PARAMETER_MODIFIER };
    for (size_t idx_model_object = 0; idx_model_object < model.objects.size(); ++ idx_model_object) {
        ModelObject       &model_object        = *m_model.objects[idx_model_object];
        ModelObjectStatus &model_object_status = const_cast<ModelObjectStatus&>(model_object_status_db.reuse(model_object));
		const ModelObject &model_object_new    = *model.objects[idx_model_object];
        if (model_object_status.status == ModelObjectStatus::New)
            // PrintObject instances will be added in the next loop.
            continue;
        // Update the ModelObject instance, possibly invalidate the linked PrintObjects.
        assert(model_object_status.status == ModelObjectStatus::Old || model_object_status.status == ModelObjectStatus::Moved);
        // Check whether a model part volume was added or removed, their transformations or order changed.
        // Only volume IDs, volume types, transformation matrices and their order are checked, configuration and other parameters are NOT checked.
        bool solid_or_modifier_differ   = model_volume_list_changed(model_object, model_object_new, solid_or_modifier_types) ||
                                          model_mmu_segmentation_data_changed(model_object, model_object_new) || (model_object_new.is_mm_painted() && num_extruders_changed) ||
                                          model_custom_fuzzy_skin_data_changed(model_object, model_object_new);
        bool supports_differ            = model_volume_list_changed(model_object, model_object_new, ModelVolumeType::SUPPORT_BLOCKER) ||
                                          model_volume_list_changed(model_object, model_object_new, ModelVolumeType::SUPPORT_ENFORCER);
        bool layer_height_ranges_differ = ! layer_height_ranges_equal(model_object.layer_config_ranges, model_object_new.layer_config_ranges, model_object_new.layer_height_profile.empty());
        bool model_origin_translation_differ = model_object.origin_translation != model_object_new.origin_translation;
        bool brim_points_differ = model_brim_points_data_changed(model_object, model_object_new);
        auto print_objects_range        = print_object_status_db.get_range(model_object);
        // The list actually can be empty if all instances are out of the print bed.
        //assert(print_objects_range.begin() != print_objects_range.end());
        // All PrintObjects in print_objects_range shall point to the same prints_objects_regions
        if (print_objects_range.begin() != print_objects_range.end()) {
            model_object_status.print_object_regions = print_objects_range.begin()->print_object->m_shared_regions;
            model_object_status.print_object_regions->ref_cnt_inc();
        }
        if (solid_or_modifier_differ || model_origin_translation_differ || layer_height_ranges_differ ||
            ! model_object.layer_height_profile.timestamp_matches(model_object_new.layer_height_profile)) {
            // The very first step (the slicing step) is invalidated. One may freely remove all associated PrintObjects.
            model_object_status.print_object_regions_status =
                model_object_status.print_object_regions == nullptr || model_origin_translation_differ || layer_height_ranges_differ ?
                // Drop print_objects_regions.
                ModelObjectStatus::PrintObjectRegionsStatus::Invalid :
                // Reuse bounding boxes of print_objects_regions for ModelVolumes with unmodified transformation.
                ModelObjectStatus::PrintObjectRegionsStatus::PartiallyValid;
            for (const PrintObjectStatus &print_object_status : print_objects_range) {
                update_apply_status(print_object_status.print_object->invalidate_all_steps());
                const_cast<PrintObjectStatus&>(print_object_status).status = PrintObjectStatus::Deleted;
            }
            if (model_object_status.print_object_regions_status == ModelObjectStatus::PrintObjectRegionsStatus::PartiallyValid)
                // Drop everything from PrintObjectRegions but those VolumeExtents (of their particular ModelVolumes) that are still valid.
                print_objects_regions_invalidate_keep_some_volumes(*model_object_status.print_object_regions, model_object.volumes, model_object_new.volumes);
            else if (model_object_status.print_object_regions != nullptr)
                model_object_status.print_object_regions->clear();
            // Copy content of the ModelObject including its ID, do not change the parent.
            model_object.assign_copy(model_object_new);
        } else {
            model_object_status.print_object_regions_status = ModelObjectStatus::PrintObjectRegionsStatus::Valid;
            if (supports_differ || model_custom_supports_data_changed(model_object, model_object_new)) {
                // First stop background processing before shuffling or deleting the ModelVolumes in the ModelObject's list.
                if (supports_differ) {
                    this->call_cancel_callback();
                    update_apply_status(false);
                }
                // Invalidate supports; also prepare_infill when zero-gap contact refinement is active.
                for (const PrintObjectStatus &print_object_status : print_objects_range) {
                    update_apply_status(print_object_status.print_object->invalidate_step(posSupportMaterial));
                    if (print_object_status.print_object->config().support_top_z_distance == 0.)
                        update_apply_status(print_object_status.print_object->invalidate_step(posPrepareInfill));
                }
                if (supports_differ) {
                    // Copy just the support volumes.
                    model_volume_list_update_supports(model_object, model_object_new);
                }
            } else if (model_custom_seam_data_changed(model_object, model_object_new)) {
                update_apply_status(this->invalidate_step(psGCodeExport));
            }
            if (brim_points_differ) {
                model_object.brim_points = model_object_new.brim_points;
                update_apply_status(this->invalidate_all_steps());
            }
        }
        if (! solid_or_modifier_differ) {
            // Synchronize Object's config.
            bool object_config_changed = ! model_object.config.timestamp_matches(model_object_new.config);
			if (object_config_changed)
				model_object.config.assign_config(model_object_new.config);
            if (! object_diff.empty() || object_config_changed || num_extruders_changed || multi_diameter_tuning_changed) {
                PrintObjectConfig new_config = PrintObject::object_config_from_model_object(m_default_object_config, model_object, num_extruders, print_variant_index);
                // model_object's volume configs are synchronized below, so classify the incoming object.
                // Tune with the single-diameter result in force, the same one the retune pass below uses, or
                // the two passes flip the support gaps back and forth and every apply reslices the plate.
                apply_multi_diameter_object_tuning(new_config, model_object_new, m_single_diameter_layering_nozzle);
                for (const PrintObjectStatus &print_object_status : print_object_status_db.get_range(model_object)) {
                    t_config_option_keys diff = print_object_status.print_object->config().diff(new_config);
                    if (! diff.empty()) {
                        update_apply_status(print_object_status.print_object->invalidate_state_by_config_options(print_object_status.print_object->config(), new_config, diff));
                        print_object_status.print_object->config_apply_only(new_config, diff, true);
                    }
                }
            }
            // Synchronize (just copy) the remaining data of ModelVolumes (name, config, custom supports data).
            //FIXME What to do with m_material_id?
			model_volume_list_copy_configs(model_object /* dst */, model_object_new /* src */, ModelVolumeType::MODEL_PART);
			model_volume_list_copy_configs(model_object /* dst */, model_object_new /* src */, ModelVolumeType::PARAMETER_MODIFIER);
            layer_height_ranges_copy_configs(model_object.layer_config_ranges /* dst */, model_object_new.layer_config_ranges /* src */);
            // Copy the ModelObject name, input_file and instances. The instances will be compared against PrintObject instances in the next step.
            model_object.name       = model_object_new.name;
            model_object.input_file = model_object_new.input_file;
            // Only refresh ModelInstances if there is any change.
            if (model_object.instances.size() != model_object_new.instances.size() ||
            	! std::equal(model_object.instances.begin(), model_object.instances.end(), model_object_new.instances.begin(), [](auto l, auto r){ return l->id() == r->id(); })) {
            	// G-code generator accesses model_object.instances to generate sequential print ordering matching the Plater object list.
            	update_apply_status(this->invalidate_step(psGCodeExport));
	            model_object.clear_instances();
	            model_object.instances.reserve(model_object_new.instances.size());
	            for (const ModelInstance *model_instance : model_object_new.instances) {
	                model_object.instances.emplace_back(new ModelInstance(*model_instance));
	                model_object.instances.back()->set_model_object(&model_object);
	            }
	        } else if (! std::equal(model_object.instances.begin(), model_object.instances.end(), model_object_new.instances.begin(),
	        		[](auto l, auto r){ return l->print_volume_state == r->print_volume_state && l->printable == r->printable &&
	        						           l->get_transformation().get_matrix().isApprox(r->get_transformation().get_matrix()); })) {
	        	// If some of the instances changed, the bounding box of the updated ModelObject is likely no more valid.
	        	// This is safe as the ModelObject's bounding box is only accessed from this function, which is called from the main thread only.
	 			model_object.invalidate_bounding_box();
	        	// Synchronize the content of instances.
	        	auto new_instance = model_object_new.instances.begin();
				for (auto old_instance = model_object.instances.begin(); old_instance != model_object.instances.end(); ++ old_instance, ++ new_instance) {
                    if (is_printable_filament_changed(new_full_config, (*old_instance)->convex_hull_2d(), (*new_instance)->convex_hull_2d())) {
                        update_apply_status(this->invalidate_steps({psWipeTower, psGCodeExport}));
                    }
                    (*old_instance)->set_transformation((*new_instance)->get_transformation());
                    (*old_instance)->print_volume_state = (*new_instance)->print_volume_state;
                    (*old_instance)->printable 		    = (*new_instance)->printable;
  				}
	        }
        }
    }

    // 4) Generate PrintObjects from ModelObjects and their instances.
    {
        PrintObjectPtrs print_objects_new;
        print_objects_new.reserve(std::max(m_objects.size(), m_model.objects.size()));
        bool new_objects = false;
        // Walk over all new model objects and check, whether there are matching PrintObjects.
        for (ModelObject *model_object : m_model.objects) {
            ModelObjectStatus &model_object_status = const_cast<ModelObjectStatus&>(model_object_status_db.reuse(*model_object));
            model_object_status.print_instances    = print_objects_from_model_object(*model_object);
            std::vector<const PrintObjectStatus*> old;
            old.reserve(print_object_status_db.count(*model_object));
            for (const PrintObjectStatus &print_object_status : print_object_status_db.get_range(*model_object))
                if (print_object_status.status != PrintObjectStatus::Deleted)
                    old.emplace_back(&print_object_status);
            // Generate a list of trafos and XY offsets for instances of a ModelObject
            // Producing the config for PrintObject on demand, caching it at print_object_last.
            const PrintObject *print_object_last = nullptr;
            auto print_object_apply_config = [this, &print_object_last, model_object, num_extruders, &print_variant_index,
                                              &apply_multi_diameter_object_tuning](PrintObject *print_object) {
                if (print_object_last) {
                    print_object->config_apply(print_object_last->config());
                } else {
                    PrintObjectConfig config = PrintObject::object_config_from_model_object(
                        m_default_object_config, *model_object, num_extruders, print_variant_index);
                    apply_multi_diameter_object_tuning(config, *model_object, m_single_diameter_layering_nozzle);
                    print_object->config_apply(config);
                }
                print_object_last = print_object;
            };
            if (old.empty()) {
                // Simple case, just generate new instances.
                for (PrintObjectTrafoAndInstances &print_instances : model_object_status.print_instances) {
                    PrintObject *print_object = new PrintObject(this, model_object, print_instances.trafo, std::move(print_instances.instances));
                    print_object_apply_config(print_object);
                    print_objects_new.emplace_back(print_object);
                    // print_object_status.emplace(PrintObjectStatus(print_object, PrintObjectStatus::New));
                    new_objects = true;
                }
                continue;
            }
            // Complex case, try to merge the two lists.
            // Sort the old lexicographically by their trafos.
            std::sort(old.begin(), old.end(), [](const PrintObjectStatus *lhs, const PrintObjectStatus *rhs){ return transform3d_lower(lhs->trafo, rhs->trafo); });
            // Merge the old / new lists.
            auto it_old = old.begin();
            for (PrintObjectTrafoAndInstances &new_instances : model_object_status.print_instances) {
				for (; it_old != old.end() && transform3d_lower((*it_old)->trafo, new_instances.trafo); ++ it_old);
				if (it_old == old.end() || ! transform3d_equal((*it_old)->trafo, new_instances.trafo)) {
                    // This is a new instance (or a set of instances with the same trafo). Just add it.
                    PrintObject *print_object = new PrintObject(this, model_object, new_instances.trafo, std::move(new_instances.instances));
                    print_object_apply_config(print_object);
                    print_objects_new.emplace_back(print_object);
                    // print_object_status.emplace(PrintObjectStatus(print_object, PrintObjectStatus::New));
                    new_objects = true;
                    if (it_old != old.end())
                        const_cast<PrintObjectStatus*>(*it_old)->status = PrintObjectStatus::Deleted;
                } else {
                    // The PrintObject already exists and the copies differ.
					PrintBase::ApplyStatus status = (*it_old)->print_object->set_instances(std::move(new_instances.instances));
                    if (status != PrintBase::APPLY_STATUS_UNCHANGED) {
                        size_t extruder_num = new_full_config.option<ConfigOptionFloatsNullable>("nozzle_diameter")->size();
                        update_apply_status(status == PrintBase::APPLY_STATUS_INVALIDATED);
                    }
					print_objects_new.emplace_back((*it_old)->print_object);
					const_cast<PrintObjectStatus*>(*it_old)->status = PrintObjectStatus::Reused;
				}
            }
        }
        if (m_objects != print_objects_new) {
            //BBS: add more logs
            BOOST_LOG_TRIVIAL(info) << boost::format("found print object changed.");
            this->call_cancel_callback();
			update_apply_status(this->invalidate_all_steps());
            m_objects = print_objects_new;
            // Delete the PrintObjects marked as Unknown or Deleted.
            bool deleted_objects = false;
            for (const PrintObjectStatus &pos : print_object_status_db)
                if (pos.status == PrintObjectStatus::Unknown || pos.status == PrintObjectStatus::Deleted) {
                    update_apply_status(pos.print_object->invalidate_all_steps());
                    delete pos.print_object;
					deleted_objects = true;
                }
			if (new_objects || deleted_objects)
                update_apply_status(this->invalidate_steps({ psSkirtBrim, psWipeTower, psGCodeExport }));
			if (new_objects)
	            update_apply_status(false);
            print_regions_reshuffled = true;
        }
        print_object_status_db.clear();

        // BBS
        for (PrintObject* object : m_objects) {
            auto ept_iter = std::find(print_diff.begin(), print_diff.end(), "enable_prime_tower");
            if (/*object->config().adaptive_layer_height &&*/ ept_iter != print_diff.end()) {
                update_apply_status(object->invalidate_step(posSlice));
            }
        }
    }

    //BBS: check the config again
    int new_used_filaments = this->extruders(true).size();
    t_config_option_keys new_changed_keys   = new_full_config.normalize_fdm_2(objects().size(), new_used_filaments, &changed_keys_ori_values);
    if (new_changed_keys.size() > 0) {
        BOOST_LOG_TRIVIAL(info) << boost::format("got new_changed_keys, size=%1%")%new_changed_keys.size();
        for (int i = 0; i < new_changed_keys.size(); i++)
        {
            BOOST_LOG_TRIVIAL(info) << boost::format("i=%1%, key=%2%")%i %new_changed_keys[i];
        }

        update_apply_status(false);

        // The following call may stop the background processing.
        update_apply_status(this->invalidate_state_by_config_options(new_full_config, new_changed_keys));

        update_apply_status(this->invalidate_step(psGCodeExport));

        if (full_config_diff.empty()) {
            //BBS: previous empty
            BOOST_LOG_TRIVIAL(info) << boost::format("full_config_diff previous empty, need to apply now.");

            m_placeholder_parser.clear_config();
            // Set the profile aliases for the PrintBase::output_filename()
            m_placeholder_parser.set("print_preset",              new_full_config.option("print_settings_id")->clone());
            m_placeholder_parser.set("filament_preset",           new_full_config.option("filament_settings_id")->clone());
            m_placeholder_parser.set("printer_preset",            new_full_config.option("printer_settings_id")->clone());

            //m_placeholder_parser.apply_config(filament_overrides);
        }
        // It is also safe to change m_config now after this->invalidate_state_by_config_options() call.
        m_config.apply_only(new_full_config, new_changed_keys, true);
        // Handle changes to object config defaults
        m_default_object_config.apply_only(new_full_config, new_changed_keys, true);
        // Handle changes to regions config defaults
        m_default_region_config.apply_only(new_full_config, new_changed_keys, true);
        m_full_print_config = std::move(new_full_config);
        update_filament_self_index_cache();
    }

    // Per-part gradient: compute the per-slot enable bit vector once for this Print::apply pass.
    // Used by generate_print_object_regions to decide which volumes deserve their own PrintRegion.
    std::vector<bool> slot_per_part_enabled;
    {
        const auto &is_mixed_vec  = m_config.filament_is_mixed.values;
        const auto &grad_vec      = m_config.filament_mixed_gradient.values;
        const auto &per_part_vec  = m_config.filament_mixed_gradient_per_part.values;
        const auto &components_vec = m_config.filament_mixed_components.values;
        slot_per_part_enabled.assign(is_mixed_vec.size(), false);
        for (size_t i = 0; i < is_mixed_vec.size(); ++i) {
            if (! is_mixed_vec[i])
                continue;
            std::vector<unsigned int> comps = parse_mixed_components(i < components_vec.size() ? components_vec[i] : "");
            if (comps.size() != 2)
                continue;
            if (i >= grad_vec.size() || ! grad_vec[i])
                continue;
            if (i >= per_part_vec.size() || ! per_part_vec[i])
                continue;
            slot_per_part_enabled[i] = true;
        }
    }

    // All regions now have distinct settings.
    // Check whether applying the new region config defaults we would get different regions,
    // update regions or create regions from scratch.
    for (auto it_print_object = m_objects.begin(); it_print_object != m_objects.end();) {
        // Find the range of PrintObjects sharing the same associated ModelObject.
        auto                it_print_object_end  = it_print_object;
        PrintObject        &print_object         = *(*it_print_object);
        const ModelObject  &model_object         = *print_object.model_object();
        ModelObjectStatus  &model_object_status  = const_cast<ModelObjectStatus&>(model_object_status_db.reuse(model_object));
        PrintObjectRegions *print_object_regions = model_object_status.print_object_regions;
        for (++ it_print_object_end; it_print_object_end != m_objects.end() && (*it_print_object)->model_object() == (*it_print_object_end)->model_object(); ++ it_print_object_end)
            assert((*it_print_object_end)->m_shared_regions == nullptr || (*it_print_object_end)->m_shared_regions == print_object_regions);
        if (print_object_regions == nullptr) {
            print_object_regions = new PrintObjectRegions{};
            model_object_status.print_object_regions = print_object_regions;
            print_object_regions->ref_cnt_inc();
        }
        std::vector<unsigned int> painting_extruders;
        if (const auto &volumes = print_object.model_object()->volumes;
            num_extruders  > 1 &&
            std::find_if(volumes.begin(), volumes.end(), [](const ModelVolume *v) { return ! v->mmu_segmentation_facets.empty(); }) != volumes.end()) {
            //FIXME be more specific! Don't enumerate extruders that are not used for painting!
            painting_extruders.assign(num_extruders , 0);
            std::iota(painting_extruders.begin(), painting_extruders.end(), 1);
        }
        if (model_object_status.print_object_regions_status == ModelObjectStatus::PrintObjectRegionsStatus::Valid) {
            // Verify that the trafo for regions & volume bounding boxes thus for regions is still applicable.
            auto invalidate = [it_print_object, it_print_object_end, update_apply_status]() {
                for (auto it = it_print_object; it != it_print_object_end; ++ it)
                    if ((*it)->m_shared_regions != nullptr)
                        update_apply_status((*it)->invalidate_all_steps());
            };
            if (print_object_regions && ! trafos_differ_in_rotation_by_z_and_mirroring_by_xy_only(print_object_regions->trafo_bboxes, model_object_status.print_instances.front().trafo)) {
                invalidate();
                print_object_regions->clear();
                model_object_status.print_object_regions_status = ModelObjectStatus::PrintObjectRegionsStatus::Invalid;
                print_regions_reshuffled = true;
            } else if (print_object_regions &&
                verify_update_print_object_regions(
                    print_object.model_object()->volumes,
                    m_default_region_config,
                    num_extruders ,
                    painting_extruders,
                    *print_object_regions,
                    [it_print_object, it_print_object_end, &update_apply_status](const PrintRegionConfig &old_config, const PrintRegionConfig &new_config, const t_config_option_keys &diff_keys) {
                        for (auto it = it_print_object; it != it_print_object_end; ++it)
                            if ((*it)->m_shared_regions != nullptr)
                                update_apply_status((*it)->invalidate_state_by_config_options(old_config, new_config, diff_keys));
                    },
                    print_variant_index)) {
                // Per-part gradient: compare the current slot_per_part_enabled bit vector against
                // the snapshot stored when regions were last generated. Any difference (slot toggle,
                // per-part moved between slots, eligibility changes via filament_mixed_components /
                // filament_mixed_gradient / filament_is_mixed) requires region regeneration to
                // recompute volume tagging. This is more precise than a bool-vs-bool guard, which
                // missed the case where per-part is moved from one slot to another (both states
                // had at least one tagged region, so the coarse check did not fire).
                if (print_object_regions->last_slot_per_part_enabled != slot_per_part_enabled) {
                    invalidate();
                    model_object_status.print_object_regions_status = ModelObjectStatus::PrintObjectRegionsStatus::PartiallyValid;
                    print_regions_reshuffled = true;
                } else {
                    // slot_per_part_enabled unchanged, but volume filament assignments may have
                    // changed (e.g. user switched a volume from physical filament to a mixed slot).
                    // verify_update_print_object_regions updates the region config in-place but does
                    // not recompute gradient_volume_id, so we explicitly check tag eligibility against
                    // the cached regions and force regeneration on mismatch.
                    // Logic mirrors generate_print_object_regions's per_part_volume_users
                    // computation and compute_volume_tag lambda — keep both in sync.
                    bool tag_mismatch = false;
                    if (!slot_per_part_enabled.empty()) {
                        const DynamicPrintConfig *range_cfg =
                            print_object_regions->layer_ranges.empty()
                                ? nullptr
                                : print_object_regions->layer_ranges.front().config;
                        std::vector<int> cur_users(slot_per_part_enabled.size(), 0);
                        for (const ModelVolume *mv : model_object.volumes) {
                            if (! mv->is_model_part()) continue;
                            PrintRegionConfig vol_cfg = region_config_from_model_volume(
                                m_default_region_config, range_cfg, *mv, num_extruders, print_variant_index);
                            for (unsigned int s1 : { (unsigned int)vol_cfg.wall_filament.value,
                                                     (unsigned int)vol_cfg.sparse_infill_filament.value,
                                                     (unsigned int)vol_cfg.solid_infill_filament.value }) {
                                if (s1 >= 1 && size_t(s1 - 1) < slot_per_part_enabled.size()
                                    && slot_per_part_enabled[s1 - 1])
                                    ++cur_users[s1 - 1];
                            }
                        }
                        for (auto &lr : print_object_regions->layer_ranges) {
                            for (auto &vr : lr.volume_regions)
                                if (vr.model_volume->is_model_part() && vr.region) {
                                    PrintRegionConfig vol_cfg = region_config_from_model_volume(
                                        m_default_region_config, lr.config, *vr.model_volume,
                                        num_extruders, print_variant_index);
                                    bool should_tag = false;
                                    for (unsigned int s1 : { (unsigned int)vol_cfg.wall_filament.value,
                                                             (unsigned int)vol_cfg.sparse_infill_filament.value,
                                                             (unsigned int)vol_cfg.solid_infill_filament.value }) {
                                        if (s1 >= 1 && size_t(s1 - 1) < slot_per_part_enabled.size()
                                            && slot_per_part_enabled[s1 - 1] && cur_users[s1 - 1] >= 2) {
                                            should_tag = true;
                                            break;
                                        }
                                    }
                                    // Compare exact ObjectID, not just validity. compute_volume_tag's
                                    // contract is "return mv.id() or invalid ObjectID()", so the cache
                                    // is consistent only when the tag matches the volume's own id.
                                    // Guards against future refactors that might shift a tag to refer
                                    // to a different volume while still keeping it valid.
                                    ObjectID expected_tag = should_tag ? vr.model_volume->id() : ObjectID();
                                    if (vr.region->gradient_volume_id() != expected_tag) {
                                        tag_mismatch = true;
                                        break;
                                    }
                                }
                            if (tag_mismatch) break;
                        }
                    }
                    if (tag_mismatch) {
                        invalidate();
                        model_object_status.print_object_regions_status = ModelObjectStatus::PrintObjectRegionsStatus::PartiallyValid;
                        print_regions_reshuffled = true;
                    }
                }
                // Otherwise regions are valid, just keep them.
            } else {
                // Regions were reshuffled.
                invalidate();
                // At least reuse layer ranges and bounding boxes of ModelVolumes.
                model_object_status.print_object_regions_status = ModelObjectStatus::PrintObjectRegionsStatus::PartiallyValid;
                print_regions_reshuffled = true;
            }
        }
        if (print_object_regions == nullptr || model_object_status.print_object_regions_status != ModelObjectStatus::PrintObjectRegionsStatus::Valid) {
            // Layer ranges with their associated configurations. Remove overlaps between the ranges
            // and create the regions from scratch.
            print_object_regions = generate_print_object_regions(
                print_object_regions,
                print_object.model_object()->volumes,
                LayerRanges(print_object.model_object()->layer_config_ranges),
                m_default_region_config,
                model_object_status.print_instances.front().trafo,
                num_extruders ,
                print_object.is_mm_painted() ? 0.f : float(print_object.config().xy_contour_compensation.value),
                painting_extruders,
                print_variant_index,
                print_object.is_fuzzy_skin_painted(),
                slot_per_part_enabled);
        }
        for (auto it = it_print_object; it != it_print_object_end; ++it)
            if ((*it)->m_shared_regions) {
                assert((*it)->m_shared_regions == print_object_regions);
            } else {
                (*it)->m_shared_regions = print_object_regions;
                print_object_regions->ref_cnt_inc();
            }
        it_print_object = it_print_object_end;
    }

    if (print_regions_reshuffled) {
        // Update Print::m_print_regions from objects.
        struct cmp { bool operator() (const PrintRegion *l, const PrintRegion *r) const { return l->config_hash() == r->config_hash() && l->config() == r->config(); } };
        std::set<const PrintRegion*, cmp> region_set;
        m_print_regions.clear();
        PrintObjectRegions *print_object_regions = nullptr;
        for (PrintObject *print_object : m_objects)
            if (print_object_regions != print_object->m_shared_regions) {
                print_object_regions = print_object->m_shared_regions;
                for (std::unique_ptr<Slic3r::PrintRegion> &print_region : print_object_regions->all_regions)
                    if (auto it = region_set.find(print_region.get()); it == region_set.end()) {
                        int print_region_id = int(m_print_regions.size());
                        m_print_regions.emplace_back(print_region.get());
                        print_region->m_print_region_id = print_region_id;
                    } else {
                        print_region->m_print_region_id = (*it)->print_region_id();
                    }
            }
    }

    // BBS multi-diameter: a plate printing with one nozzle diameter only is sliced at that nozzle's band height
    // instead of on the fine grid. Whether it does follows the filaments in use (paint, parts, support), so it
    // is resolved on every apply; a change puts every object on a different layer stack.
    if (const double single_nozzle = this->resolve_single_diameter_layering_nozzle();
        std::abs(single_nozzle - m_single_diameter_layering_nozzle) > EPSILON) {
        // 0 means the plate is sliced on the fine grid and merged per nozzle.
        BOOST_LOG_TRIVIAL(info) << KV(log_key::nozzle_diameter, single_nozzle)
                                << "multi-diameter single nozzle layering changed, previous " << m_single_diameter_layering_nozzle;
        // Invalidating first stops the background slicing, which reads the value.
        for (PrintObject *object : m_objects)
            update_apply_status(object->invalidate_all_steps());
        m_single_diameter_layering_nozzle = single_nozzle;
    }

    // The object configs above are tuned with the single-diameter result of the previous apply. Retune an
    // automatic support filament with the result just resolved, which is the actual nozzle instead of the
    // printer's first nozzle slot. Also runs when the result drops back to 0, so the gaps follow the slot again.
    // With an unchanged result both passes agree and nothing is invalidated.
    if (multi_diameter_mode) {
        for (PrintObject *object : m_objects) {
            PrintObjectConfig tuned_config = object->config();
            apply_multi_diameter_object_tuning(
                tuned_config, *object->model_object(), m_single_diameter_layering_nozzle);
            const t_config_option_keys diff = object->config().diff(tuned_config);
            if (! diff.empty()) {
                update_apply_status(object->invalidate_state_by_config_options(object->config(), tuned_config, diff));
                object->config_apply_only(tuned_config, diff, true);
            }
        }
    }
    // Whether the support generators keep the top gap instead of following the overhang nozzle. Switching between
    // a user gap and auto can keep the same value (0.2 both ways) yet change how the tree support splits the gap
    // per overhang nozzle, so a flip regenerates the support on its own.
    const bool support_top_z_fixed = multi_diameter_mode &&
        project_support_z_distance(m_full_print_config, "support_top_z_distance") >= 0.;
    for (PrintObject *object : m_objects) {
        if (support_top_z_fixed != object->m_support_top_z_fixed) {
            update_apply_status(object->invalidate_step(posSupportMaterial));
            object->m_support_top_z_fixed = support_top_z_fixed;
        }
    }

    // Update SlicingParameters for each object where the SlicingParameters is not valid.
    // If it is not valid, then it is ensured that PrintObject.m_slicing_params is not in use
    // (posSlicing and posSupportMaterial was invalidated).
    for (PrintObject *object : m_objects)
    {
        object->update_slicing_parameters();
        m_support_used |= object->config().enable_support;
    }

#ifdef _DEBUG
    check_model_ids_equal(m_model, model);
#endif /* _DEBUG */

	//BBS: add timestamp logic
	if (apply_status != APPLY_STATUS_UNCHANGED)
		m_modified_count++;
	BOOST_LOG_TRIVIAL(info) << boost::format("finished,  this %1%, m_modified_count %2%, apply_status %3%, m_support_used %4%")%this %m_modified_count %apply_status %m_support_used;
	return static_cast<ApplyStatus>(apply_status);
}

} // namespace Slic3r
