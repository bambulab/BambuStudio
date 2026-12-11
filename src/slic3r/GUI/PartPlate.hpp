#ifndef __part_plate_hpp_
#define __part_plate_hpp_

#include <vector>
#include <set>
#include <array>
#include <thread>
#include <mutex>
#include <memory>

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
// VendorProfile::PrinterModel is a nested type, so it cannot be forward declared.
#include "libslic3r/Preset.hpp"
#include "GLTexture.hpp"
#include "3DScene.hpp"
#include "GLModel.hpp"
#include "3DBed.hpp"
#include "libslic3r/ParameterUtils.hpp"

class GLUquadric;
typedef class GLUquadric GLUquadricObject;


// use PLATE_CURRENT_IDX stands for using current plate
// and use PLATE_ALL_IDX
#define PLATE_CURRENT_IDX   -1
#define PLATE_ALL_IDX       -2

#define MAX_PLATE_COUNT     36

inline int compute_colum_count(int count)
{
    float value = sqrt((float)count);
    float round_value = round(value);
    int cols;

    if (value > round_value)
        cols = round_value +1;
    else
        cols = round_value;

    return cols;
}


namespace Slic3r {

std::pair<float, float> get_wipe_tower_default_pos(const DynamicPrintConfig &config, int plate_width, int plate_depth);

namespace GUI { class PartPlate; }

arrangement::ArrangePolygon init_clamped_wipe_tower_pos(
    DynamicPrintConfig &config,
    const GUI::PartPlate *plate,
    int plate_index,
    int plate_width,
    int plate_depth,
    int extruder_count,
    int plate_extruder_count,
    bool legacy_behavior = false);

class Model;
class ModelObject;
class ModelInstance;
class Print;
class SLAPrint;
class BackgroundSlicingProcess;
struct HelioPlateResult;

namespace GUI {
class Plater;
class GLCanvas3D;
struct Camera;
class PartPlateList;
class Bed3D;
using GCodeResult = GCodeProcessorResult;

// Inputs of the last reload's wipe tower check; not serialized. A zero est_size means no baseline yet.
struct WipeTowerReloadBaseline
{
    Vec3d         est_size {Vec3d::Zero()};
    bool          wrapping {false};
    BoundingBoxf3 build_volume; // plate-local
};

class PartPlate : public ObjectBase
{
public:
    enum HeightLimitMode{
        HEIGHT_LIMIT_NONE,
        HEIGHT_LIMIT_BOTTOM,
        HEIGHT_LIMIT_TOP,
        HEIGHT_LIMIT_BOTH
    };

private:
    PartPlateList* m_partplate_list {nullptr };
    int m_group_id{0};
    Plater* m_plater; //Plater reference, not own it
    Model* m_model; //Model reference, not own it
    PrinterTechnology  printer_technology;

    std::set<std::pair<int, int>> obj_to_instance_set;
    std::set<std::pair<int, int>> instance_outside_set;
    int m_plate_index;
    Vec3d m_origin;
    int m_width;
    int m_depth;
    int m_height;
    float m_height_to_lid;
    float m_height_to_rod;
    bool m_printable;
    bool m_locked;
    bool m_ready_for_slice;
    bool m_slice_result_valid;
    // 切片结果被置为无效的次数。故意不参与下面 load()/save()：它只能往前走，
    // undo/redo 恢复了 m_slice_result_valid 也不该让它倒回去
    size_t m_slice_invalid_epoch {0};
    bool m_apply_invalid {false};
    bool m_helio_apply_invalid {false};
    // BBS: whether this plate's wipe tower has already been placed once. Survives
    // undo/redo (included in load()/save() below) but deliberately not written to 3mf.
    bool m_wipe_tower_placed {false};
    WipeTowerReloadBaseline m_wipe_tower_baseline;
    std::unique_ptr<HelioPlateResult> m_helio_result;
    float m_slice_percent;

    Print *m_print; //Print reference, not own it, no need to serialize
    GCodeProcessorResult *m_gcode_result;
    std::vector<FilamentInfo> slice_filaments_info;
    int m_print_index;

    std::string m_tmp_gcode_path;       //use a temp path to store the gcode
    std::string m_temp_config_3mf_path; //use a temp path to store the config 3mf
    std::string m_gcode_path_from_3mf;  //use a path to store the gcode loaded from 3mf

    friend class PartPlateList;

    Pointfs m_raw_shape;
    Pointfs m_shape;
    Pointfs m_exclude_area;
    Pointfs m_heat_soak_area;
    int     m_heat_soak_toolpath_level{0};
    std::vector<Pointfs> m_extruder_areas;
    std::vector<double> m_extruder_heights;
    BoundingBoxf3 m_bounding_box;
    BoundingBoxf3 m_extended_bounding_box;
    BoundingBoxf3 m_cur_bed_boundingbox;
    mutable std::vector<BoundingBoxf3> m_exclude_bounding_box;
    mutable BoundingBoxf3 m_grabber_box;
    Transform3d m_grabber_trans_matrix;

    GLModel        m_logo_triangles;
    GLModel        m_height_limit_common;
    GLModel        m_height_limit_bottom;
    GLModel        m_height_limit_top;
    GLModel        m_plate_name_edit_icon;
    float m_scale_factor{ 1.0f };
    GLUquadricObject* m_quadric;
    int m_hover_id;
    bool m_selected;
    int m_timelapse_warning_code = 0;

    // BBS
    DynamicPrintConfig m_config;

    // part plate name
    std::string          m_name;        // utf8 string
    bool                 m_name_change = false;
    GLModel              m_plate_name_icon;
    mutable unsigned int m_plate_name_vbo_id{0};
    GLTexture            m_name_texture;

    void init();
    bool valid_instance(int obj_id, int instance_id) const;
    void generate_exclude_polygon(ExPolygon &exclude_polygon);
    void generate_logo_polygon(ExPolygon &logo_polygon);
    void generate_logo_polygon(ExPolygon &logo_polygon,const BoundingBoxf3& box);
    void calc_bounding_boxes() const;
    void calc_height_limit();

    int get_right_icon_offset_bed(int i = 0);//such as delete and lock icons
    void calc_vertex_for_plate_name(GLTexture &texture, GLModel &buffer);
    void calc_vertex_for_plate_name_edit_icon(GLTexture *texture, int index, GLModel &buffer);
    bool calc_bed_3d_boundingbox(BoundingBoxf3 & box_in_plate_origin);
    void render_logo(bool bottom, bool render_cali = true);
    void render_logo_texture(GLTexture &logo_texture, GLModel &logo_buffer, bool bottom);

    void render_height_limit(PartPlate::HeightLimitMode mode = HEIGHT_LIMIT_BOTH);
    void render_label(GLCanvas3D& canvas) const;
    void render_grabber(const float* render_color, bool use_lighting) const;
    void render_face(float x_size, float y_size) const;
    void render_arrows(const float* render_color, bool use_lighting) const;
    void render_left_arrow(const float* render_color, bool use_lighting) const;
    void render_right_arrow(const float* render_color, bool use_lighting) const;

    void render_icon_texture(GLModel &buffer, GLTexture &texture);
    void show_tooltip(const std::string tooltip);
    void render_plate_name_texture();
    void render_icons(bool bottom, bool only_body = false, int hover_id = -1,bool render_name_edit_icon = true);
    void render_plate_name_icon_and_texture(bool only_body = false, int hover_id = -1);

    void render_numbers(bool bottom);
    void on_render_for_picking();
    std::array<float, 4> picking_color_component(int idx) const;
    void release_opengl_resource();

    void on_filament_map_mode_change();

public:
    static const unsigned int PLATE_BASE_ID = 255 * 255 * 253;
    static const unsigned int GRABBER_COUNT         = 8;
    static const unsigned int PLATE_FILAMENT_MAP_ID = GRABBER_COUNT - 2;
    static const unsigned int PLATE_NAME_ID = GRABBER_COUNT-1;

    static std::array<float, 4> SELECT_COLOR;
    static std::array<float, 4> UNSELECT_COLOR;
    static std::array<float, 4> UNSELECT_DARK_COLOR;
    static std::array<float, 4> DEFAULT_COLOR;
    static std::array<float, 4> LINE_BOTTOM_COLOR;
    static std::array<float, 4> LINE_TOP_COLOR;
    static std::array<float, 4> LINE_TOP_DARK_COLOR;
    static std::array<float, 4> LINE_TOP_SEL_COLOR;
    static std::array<float, 4> LINE_TOP_SEL_DARK_COLOR;
    static std::array<float, 4> HEIGHT_LIMIT_BOTTOM_COLOR;
    static std::array<float, 4> HEIGHT_LIMIT_TOP_COLOR;

    static void update_render_colors();
    static void load_render_colors();

    PartPlate();
    PartPlate(PartPlateList *partplate_list, Vec3d origin, int width, int depth, int height, Plater* platerObj, Model* modelObj, bool printable=true, PrinterTechnology tech = ptFFF);
    ~PartPlate();

    bool operator<(PartPlate&) const;

    //clear alll the instances in plate
    void clear(bool clear_sliced_result = true);

    BedType get_bed_type(bool load_from_project = false) const;
    void set_bed_type(BedType bed_type);
    void reset_bed_type();
    DynamicPrintConfig* config() { return &m_config; }

    void set_logo_box_by_bed(const BoundingBoxf3& box);
    // set print sequence per plate
    //bool print_seq_same_global = true;
    void set_print_seq(PrintSequence print_seq = PrintSequence::ByDefault);
    PrintSequence get_print_seq() const;
    // Get the real effective print sequence of current plate.
    // If curr_plate's print_seq is ByDefault, use the global sequence
    // @return PrintSequence::{ByLayer,ByObject}
    PrintSequence get_real_print_seq(bool* plate_same_as_global=nullptr) const;

    std::vector<int> get_real_filament_maps(const DynamicConfig& g_config, bool* use_global_param = nullptr)const;
    FilamentMapMode  get_real_filament_map_mode(const DynamicConfig& g_config,bool * use_global_param = nullptr) const;
    std::vector<int> get_real_filament_volume_maps(const DynamicConfig &g_config, bool *use_global_param = nullptr) const;

    FilamentMapMode get_filament_map_mode() const;
    void set_filament_map_mode(const FilamentMapMode& mode);

    // Check if the printer has different extruder types
    static bool has_different_extruder_types();

    // get filament map, 0 based filament ids, 1 based extruder ids
    std::vector<int> get_filament_maps() const;
    void set_filament_maps(const std::vector<int>& f_maps);

    std::vector<int> get_filament_nozzle_maps() const;
    void set_filament_nozzle_maps(const std::vector<int>& f_maps);

    std::vector<int> get_filament_volume_maps() const;
    void set_filament_volume_maps(const std::vector<int>& f_maps);

    void clear_filament_map();
    void clear_filament_map_mode();
    void reset_default_filament_map_mode(const ConfigBase* printer_config);
    void clear_filament_nozzle_map();
    void clear_filament_volume_map();

    bool has_spiral_mode_config() const;
    bool get_spiral_vase_mode() const;
    void set_spiral_vase_mode(bool spiral_mode, bool as_global);

    //static const int plate_x_offset = 20; //mm
    //static const double plate_x_gap = 0.2;
    ThumbnailData thumbnail_data;
    ThumbnailData no_light_thumbnail_data;
    ThumbnailData obj_preview_origin_thumbnail_data;
    ThumbnailData obj_preview_thumbnail_data;
    static const int plate_thumbnail_width = 512;
    static const int plate_thumbnail_height = 512;

    ThumbnailData top_thumbnail_data;
    ThumbnailData pick_thumbnail_data;

    //ThumbnailData cali_thumbnail_data;
    PlateBBoxData cali_bboxes_data;
    //static const int cali_thumbnail_width = 2560;
    //static const int cali_thumbnail_height = 2560;

    //set the plate's index
    void set_index(int index);
    // get the plate's index
    int get_index() { return m_plate_index; }

    // Printer group this plate belongs to, see PlateGroup.
    int  get_group_id() const { return m_group_id; }
    void set_group_id(int group_id) { m_group_id = group_id; }

    // get the plate's name
    std::string get_plate_name() const { return m_name; }
    bool        generate_plate_name_texture();
    // set the plate's name
    void set_plate_name(const std::string &name);

    void set_timelapse_warning_code(int code) { m_timelapse_warning_code = code; }
    int  timelapse_warning_code() { return m_timelapse_warning_code; }

    //get the print's object, result and index
    void get_print(PrintBase **print, GCodeResult **result, int *index);

    //set the print object, result and it's index
    void set_print(PrintBase *print, GCodeResult* result = nullptr, int index = -1);

    // get gcode result
    GCodeProcessorResult* get_gcode_result();

    //get gcode filename
    std::string get_gcode_filename();

    bool is_valid_gcode_file();

    //get the plate's center point origin
    Vec3d get_center_origin();
    //get the plate's top-left corner origin
    Vec3d get_topleft_origin();
    /* size and position related functions*/
    //set position and size
    void set_pos_and_size(Vec3d& origin, int width, int depth, int height, bool with_instance_move, bool do_clear = true);

    // BBS
    Vec2d get_size() const { return Vec2d(m_width, m_depth); }
    ModelObjectPtrs get_objects() { return m_model->objects; }
    ModelObjectPtrs get_objects_on_this_plate();
    std::set<std::pair<int, int>>& get_obj_and_inst_set() { return obj_to_instance_set; }
    std::set<std::pair<int, int>>& get_obj_and_inst_outside_set() { return instance_outside_set; }
    ModelInstance* get_instance(int obj_id, int instance_id);
    BoundingBoxf3 get_objects_bounding_box();

    Vec3d get_origin() const { return m_origin; }
    //Vec3d calculate_wipe_tower_size(const DynamicPrintConfig &config, const double w, const double wipe_volume, int plate_extruder_size = 0, bool use_global_objects = false) const;
    // legacy_behavior: restore the old estimate/placement logic, used only by CLI call
    // sites so headless output stays unchanged while GUI gets the newer logic.
    // Non-legacy callers must pass a full config (print + printer + filament presets).
    // hotend_as_extruder_override: <0 read handle_hotend_as_extruder from config,
    // 0 force off, >0 force on. CLI downward_check forces it on for a multi-head target.
    Vec3d estimate_wipe_tower_size(const DynamicPrintConfig & config, const double w, const double wipe_volume, int extruder_count = 1, int plate_extruder_size = 0, bool use_global_objects = false, bool enable_wrapping_detection = false, bool legacy_behavior = false, int hotend_as_extruder_override = -1) const;
    arrangement::ArrangePolygon estimate_wipe_tower_polygon(const DynamicPrintConfig & config, int plate_index, Vec3d& wt_pos, Vec3d& wt_size, int extruder_count = 1, int plate_extruder_size = 0, bool use_global_objects = false, bool legacy_behavior = false) const;

    // "Optimal" first position for this plate's wipe tower: hugs the parts' inflated hull
    // toward the printer's native default direction, then clears forbidden regions. Only
    // the tower moves. out_pos is plate-local. Returns false if no usable position is found.
    bool compute_optimal_wipe_tower_pos(const DynamicPrintConfig &config, const Vec3d &wt_size, Vec2d &out_pos) const;
    bool check_objects_empty_and_gcode3mf(std::vector<int> &result) const;
    // get used filaments from config, 1 based idx
    std::vector<int> get_extruders(bool conside_custom_gcode = false) const;
    std::vector<int> get_extruders_under_cli(bool conside_custom_gcode, DynamicPrintConfig& full_config) const;
    std::vector<int> get_extruders_without_support(bool conside_custom_gcode = false) const;
    // get used filaments from gcode result, 1 based idx
    std::vector<int> get_used_filaments();
    int  get_logical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const;
    int  get_physical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const;
    int  get_physical_extruder_by_logical_extruder(const DynamicConfig& g_config, int logical_extruder) const;
    bool check_filament_printable(const DynamicPrintConfig & config, wxString& error_message);
    // True when every used filament has a currently groupable nozzle compatible with its diameter,
    // flow type and extruder restrictions.
    bool all_used_filaments_have_groupable_nozzle() const;
    // True when a used 2.85mm/TPU285 filament is present but the printer preset has no TPU285 nozzle.
    bool check_missing_tpu285_nozzle(const DynamicPrintConfig &config) const;
    bool check_tpu_printable_status(const DynamicPrintConfig & config, const std::vector<int> &tpu_filaments);
    bool check_mixture_of_pla_and_petg(const DynamicPrintConfig & config);
    bool check_multi_filament_without_prime_tower(const DynamicPrintConfig &config);
    bool check_mixture_filament_compatible(const DynamicPrintConfig& config, std::string &error_msg);
    bool check_compatible_of_nozzle_and_filament(const DynamicPrintConfig & config, const std::vector<std::string>& filament_presets, std::string& error_msg);
    bool check_flow_compatible_of_nozzle_and_filament(const DynamicPrintConfig & config, const std::vector<std::string>& filament_presets, std::string& error_msg);
    bool check_tpu_nozzle_has_multiple_filaments(const DynamicPrintConfig &config, std::string &error_msg);
    bool check_high_temp_need_wrapping_detection(const DynamicPrintConfig &config, std::string &warning_text) const;
    // Returns true when the plate uses any brittle carbon-fiber filament (PPS-CF / PPA-CF).
    bool check_brittle_filament(const DynamicPrintConfig &config) const;
    bool check_high_shrinkage_filament(const DynamicPrintConfig &config, std::string &filament_names) const;
    bool check_single_extruder_mixed_filament_risk(const DynamicPrintConfig &config, std::string &warning_text) const;

    /* instance related operations*/
    //judge whether instance is bound in plate or not
    bool contain_instance(int obj_id, int instance_id);
    bool contain_instance_totally(ModelObject* object, int instance_id) const;
    //judge whether instance is totally included in plate or not
    bool contain_instance_totally(int obj_id, int instance_id) const;

    //judge whether the plate's origin is at the left of instance or not
    bool is_left_top_of(int obj_id, int instance_id);

    //check whether instance is outside the plate or not
    bool check_outside(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);

    //judge whether instance is intesected with plate or not
    bool intersect_instance(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);

    //add an instance into plate
    int add_instance(int obj_id, int instance_id, bool move_position, BoundingBoxf3* bounding_box = nullptr);

    //remove instance from plate
    int remove_instance(int obj_id, int instance_id);

    //translate instance on the plate
    void translate_all_instance(Vec3d position);

    //duplicate all instance for count
    void duplicate_all_instance(unsigned int dup_count, bool need_skip, std::map<int, bool>& skip_objects);

    //update instance exclude state
    void update_instance_exclude_status(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);

    //update object's index caused by original object deleted
    void update_object_index(int obj_idx_removed, int obj_idx_max);

    // set objects configs when enabling spiral vase mode.
    void set_vase_mode_related_object_config(int obj_id = -1);

    //whether it is empty
    bool empty() { return obj_to_instance_set.empty(); }

    int printable_instance_size();

    //whether it is has printable instances
    bool has_printable_instances();
    bool is_all_instances_unprintable();

    //move instances to left or right PartPlate
    void move_instances_to(PartPlate& left_plate, PartPlate& right_plate, BoundingBoxf3* bounding_box = nullptr);

    /*rendering related functions*/
    const Pointfs& get_shape() const { return m_shape; }
    bool set_shape(const Pointfs& shape, const Pointfs& exclude_areas, const std::vector<Pointfs>& extruder_areas, const std::vector<double>& extruder_heights, Vec2d position, float height_to_lid, float height_to_rod);
    void set_heat_soak_areas(const Pointfs& heat_soak_areas, Vec2d position);
    // Highest heat-soak prompt level among instances and sliced toolpaths: 0 / 1 / 2.
    int  get_heat_soak_level() const;
    void update_toolpath_heat_soak_level(const GCodeProcessorResult& gcode_result);
    const std::vector<Pointfs>& get_extruder_areas() const { return m_extruder_areas; }
    const std::vector<double>& get_extruder_heights() const { return m_extruder_heights; }
    bool contains(const Vec3d& point) const;
    bool contains(const GLVolume& v) const;
    bool contains(const BoundingBoxf3& bb) const;
    bool intersects(const BoundingBoxf3& bb) const;

    void render(bool bottom, bool only_body = false, bool force_background_color = false, HeightLimitMode mode = HEIGHT_LIMIT_NONE, int hover_id = -1, bool render_cali = false);
    void set_selected();
    void set_unselected();
    void set_hover_id(int id) { m_hover_id = id; }
    const BoundingBoxf3& get_bounding_box(bool extended = false) { return extended ? m_extended_bounding_box : m_bounding_box; }
    const BoundingBox get_bounding_box_crd();
    BoundingBoxf3 get_plate_box() {return get_build_volume();}
    BoundingBoxf3 get_build_volume(bool use_share = false) const;

    const std::vector<BoundingBoxf3>& get_exclude_areas() const { return m_exclude_bounding_box; }


    /*status related functions*/
    //update status
    void update_states();

    //is locked or not
    bool is_locked() const { return m_locked; }
    void lock(bool state) { m_locked = state; }

    // Has this plate's wipe tower already been placed once? Resets to false only when the
    // plate object itself is freshly constructed (new plate, delete_plate(), or 3mf reload).
    bool is_wipe_tower_placed() const { return m_wipe_tower_placed; }
    void set_wipe_tower_placed(bool state) { m_wipe_tower_placed = state; }
    const WipeTowerReloadBaseline &get_wipe_tower_baseline() const { return m_wipe_tower_baseline; }
    void set_wipe_tower_baseline(const WipeTowerReloadBaseline &baseline) { m_wipe_tower_baseline = baseline; }

    //is a printable plate or not
    bool is_printable() const { return m_printable; }

    //can be sliced or not
    bool can_slice() const
    {
        return m_ready_for_slice && !m_apply_invalid;
    }

    bool can_helio_slice() const {
        return m_ready_for_slice && !m_apply_invalid && !m_helio_apply_invalid;
    }

    void update_slice_ready_status(bool ready_slice)
    {
        m_ready_for_slice = ready_slice;
    }

    //does plate contain object partly outside plate
    bool has_outside_object() {
        return !instance_outside_set.empty();
    }

    //bedtype mismatch or not
    bool is_apply_result_invalid() const
    {
        return m_apply_invalid;
    }
    bool is_helio_apply_result_invalid() const {
        return m_helio_apply_invalid;
    }
    void update_apply_result_invalid(bool invalid)
    {
        m_apply_invalid = invalid;
    }

    void update_helio_apply_result_invalid(bool invalid) {
        m_helio_apply_invalid = invalid;
    }

    // Helio result per-plate storage
    const HelioPlateResult* get_helio_result() const;
    void set_helio_result(const HelioPlateResult& result);
    void clear_helio_result();
    bool has_helio_result() const;

    //is slice result valid or not
    bool is_slice_result_valid() const
    {
        return m_slice_result_valid;
    }

    // 用来判断两个时刻之间有没有发生过"切片结果被置无效"
    size_t get_slice_invalid_epoch() const
    {
        return m_slice_invalid_epoch;
    }

    //is slice result ready for print
    bool is_slice_result_ready_for_print() const
    {
        bool result = m_slice_result_valid;
        int  WARNING_BIT = (1<<11);
        if (result)
            result = m_gcode_result ? (!m_gcode_result->toolpath_outside && (m_gcode_result->gcode_check_result.error_code & ~WARNING_BIT) == 0 &&
                                       !m_gcode_result->filament_printable_reuslt.has_value()) :
                                      false; // && !m_gcode_result->conflict_result.has_value()  gcode conflict can also print
        return result;
    }

    // check whether plate's slice result valid for export to file
    bool is_slice_result_ready_for_export()
    {
        return is_slice_result_ready_for_print() && has_printable_instances();
    }

    //invalid sliced result
    void update_slice_result_valid_state(bool valid = false);

    void update_slicing_percent(float percent)
    {
        m_slice_percent = percent;
    }

    float get_slicing_percent() { return m_slice_percent; }

    /*slice related functions*/
    //update current slice context into backgroud slicing process
    void update_slice_context(BackgroundSlicingProcess& process);
    //return the fff print object
    Print* fff_print() { return m_print; }
    //return the slice result
    GCodeProcessorResult* get_slice_result() { return m_gcode_result; }

    std::string           get_tmp_gcode_path();
    std::string           get_temp_config_3mf_path();
    //this API should only be used for command line usage
    void set_tmp_gcode_path(std::string new_path)
    {
        m_tmp_gcode_path = new_path;
    }
    //load gcode from file
    int load_gcode_from_file(const std::string& filename);
    //load thumbnail data from file
    int load_thumbnail_data(std::string filename, ThumbnailData& thumb_data);
    //load pattern thumbnail data from file
    int load_pattern_thumbnail_data(std::string filename);
    //load pattern box data from file
    int load_pattern_box_data(std::string filename);

    std::vector<int> get_first_layer_print_sequence() const;
    std::vector<LayerPrintSequence> get_other_layers_print_sequence() const;
    void set_first_layer_print_sequence(const std::vector<int> &sorted_filaments);
    void set_other_layers_print_sequence(const std::vector<LayerPrintSequence>& layer_seq_list);
    void update_first_layer_print_sequence(size_t filament_nums);
    void update_first_layer_print_sequence_when_delete_filament(size_t filamen_id);

    void print() const;

    std::map<std::string, std::string> get_diff_object_setting();
    std::map<std::string, std::string> get_diff_plate_setting();

    void on_extruder_count_changed(int extruder_count);
    void set_filament_count(int filament_count);
    void on_filament_added();
    void on_filament_deleted(int filament_count, int filament_id);

    friend class cereal::access;
    friend class UndoRedo::StackImpl;

    template<class Archive> void load(Archive& ar) {
        std::vector<std::pair<int, int>>	objects_and_instances;
        std::vector<std::pair<int, int>>	instances_outside;

        ar(m_plate_index, m_print_index, m_locked, m_selected, m_ready_for_slice, m_slice_result_valid, m_apply_invalid, m_printable, m_tmp_gcode_path, objects_and_instances, instances_outside, m_config, m_name, m_wipe_tower_placed, m_group_id);

        for (std::vector<std::pair<int, int>>::iterator it = objects_and_instances.begin(); it != objects_and_instances.end(); ++it)
            obj_to_instance_set.insert(std::pair(it->first, it->second));

        for (std::vector<std::pair<int, int>>::iterator it = instances_outside.begin(); it != instances_outside.end(); ++it)
            instance_outside_set.insert(std::pair(it->first, it->second));
    }
    template<class Archive> void save(Archive& ar) const {
        std::vector<std::pair<int, int>>	objects_and_instances;
        std::vector<std::pair<int, int>>	instances_outside;

        for (std::set<std::pair<int, int>>::iterator it = instance_outside_set.begin(); it != instance_outside_set.end(); ++it)
            instances_outside.emplace_back(it->first, it->second);

        for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
            objects_and_instances.emplace_back(it->first, it->second);

        ar(m_plate_index, m_print_index, m_locked, m_selected, m_ready_for_slice, m_slice_result_valid, m_apply_invalid, m_printable,m_tmp_gcode_path, objects_and_instances, instances_outside, m_config, m_name, m_wipe_tower_placed, m_group_id);
    }
    /*template<class Archive> void serialize(Archive& ar)
    {
        std::vector<std::pair<int, int>> objects_and_instances;
        for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
            objects_and_instances.emplace_back(it->first, it->second);
        ar(m_plate_index, m_origin, m_width, m_depth, m_height, m_locked, m_ready_for_slice, m_printable, objects_and_instances);
    }*/
};

// A printer group: the plates that are printed on the same printer with the same presets.
// The list keeps the bed geometry of the active group in its own members (m_shape, m_plate_width, ...)
// and stores the geometry of the other groups here, so one project can hold plates of different sizes.
struct PlateGroup
{
    int id{0};

    int   width{0};
    int   depth{0};
    int   height{0};
    float height_to_lid{0.f};
    float height_to_rod{0.f};

    Pointfs              shape;
    Pointfs              exclude_areas;
    Pointfs              wrapping_exclude_areas;
    Pointfs              heat_soak_areas;
    std::vector<Pointfs> extruder_areas;
    std::vector<double>  extruder_heights;
    std::string          logo_texture_filename;
    // shown next to the plates of the group, the name of its printer preset
    std::string          name;

    // Render geometry built from the shape above. It is exchanged with the list's own models
    // (GLModel::swap) while the group is active or one of its plates is drawn.
    ExPolygon print_polygon;
    GLModel   triangles;
    GLModel   exclude_triangles;
    GLModel   wrapping_detection_triangles;
    GLModel   heat_soak_inner_lines;
    GLModel   heat_soak_outer_lines;
    GLModel   gridlines;
    GLModel   gridlines_bolder;
    GLModel   del_icon;
    GLModel   arrange_icon;
    GLModel   orient_icon;
    GLModel   lock_icon;
    GLModel   plate_settings_icon;
    GLModel   plate_filament_map_icon;
    GLModel   plate_idx_icon;

    // Frame around the plates of the group and its label, rebuilt when the key changes.
    GLModel     frame;
    GLModel     label;
    GLTexture   label_texture;
    std::string frame_key;
    std::string label_key;
    // how far the bed model of the printer reaches beyond the printable area
    Vec2d       bed_overhang_min{Vec2d::Zero()};
    Vec2d       bed_overhang_max{Vec2d::Zero()};
};

class PartPlateList : public ObjectBase
{
    Plater* m_plater; //Plater reference, not own it
    Model* m_model; //Model reference, not own it
    Bed3D *           m_bed3d{nullptr};
    PrinterTechnology  printer_technology;

    std::vector<PartPlate*> m_plate_list;
    std::map<int, PrintBase*> m_print_list;
    std::map<int, GCodeResult*> m_gcode_result_list;
    std::mutex m_plates_mutex;
    int m_plate_count;
    int m_plate_cols;
    int m_current_plate;
    int m_print_index;

    // Bed size of the active printer group.
    int m_plate_width;
    int m_plate_depth;
    int m_plate_height;

    // All printer groups, the active one included. The entry of the active group is only
    // refreshed by store_active_group(), read the groups through group().
    std::vector<std::unique_ptr<PlateGroup>> m_groups;
    int m_active_group{0};
    // grid cell size the plates were laid out with
    Vec2d m_layout_stride{Vec2d::Zero()};

    float m_height_to_lid;
    float m_height_to_rod;
    PartPlate::HeightLimitMode m_height_limit_mode{PartPlate::HEIGHT_LIMIT_BOTH};

    PartPlate unprintable_plate;
    Pointfs m_shape;
    Pointfs m_exclude_areas;
    Pointfs m_wrapping_exclude_areas;
    Pointfs m_heat_soak_areas;
    std::vector<Pointfs> m_extruder_areas;
    std::vector<double> m_extruder_heights;
    BoundingBoxf3 m_bounding_box;
    bool m_intialized;
    std::string m_logo_texture_filename;
    GLTexture m_logo_texture;
    GLTexture m_del_texture;
    GLTexture m_del_hovered_texture;
    GLTexture m_del_ban_texture;
    GLTexture m_arrange_texture;
    GLTexture m_arrange_hovered_texture;
    GLTexture m_orient_texture;
    GLTexture m_orient_hovered_texture;
    GLTexture m_locked_texture;
    GLTexture m_locked_hovered_texture;
    GLTexture m_lockopen_texture;
    GLTexture m_lockopen_hovered_texture;
    GLTexture m_plate_settings_texture;
    GLTexture m_plate_settings_changed_texture;
    GLTexture m_plate_settings_hovered_texture;
    GLTexture m_plate_settings_changed_hovered_texture;
    GLTexture m_plate_set_filament_map_texture;
    GLTexture m_plate_set_filament_map_hovered_texture;
    GLTexture m_plate_name_edit_texture;
    GLTexture m_plate_name_edit_hovered_texture;
    GLTexture m_idx_textures[MAX_PLATE_COUNT];
    // set render option
    bool render_bedtype_logo = true;
    bool render_plate_settings = true;
    bool render_cali_logo = true;

    bool m_is_dark = false;

    int m_filament_count = 1;

    ThumbnailData m_thumbnail_assembly_view_data;
    void init();
    //compute the origin for printable plate with index i
    Vec3d compute_origin(int index, int column_count);
    //compute the origin for unprintable plate
    Vec3d compute_origin_for_unprintable();
    //compute shape position
    Vec2d compute_shape_position(int index, int cols);

    // printer groups
    PlateGroup *find_group(int group_id);
    // Copies the geometry of the active group from the list members into its PlateGroup.
    void store_active_group();
    // Exchanges the render models of the list with the ones stored in the group.
    void swap_group_models(PlateGroup &group);
    // Makes a group the active one for the list members only: no plate is moved or reshaped.
    void switch_group_members(int group_id);
    // Applies position and bed size / bed shape of the plate's own group.
    void place_plate(PartPlate *plate, const Vec3d &origin, bool with_instance_move, bool do_clear = true);
    void shape_plate(PartPlate *plate, const Vec2d &pos);
    // True if a plate belongs to another group than the active one.
    bool has_mixed_groups();
    // Builds the render models of the active group from its bed shape.
    void build_shape_models();
    // Recomputes positions and shapes of all plates, objects move with their plate.
    void relayout_plates();
    struct GroupScope;
    // Group of a plate, the active group if the plate refers to a group that is gone.
    int  plate_group_id(const PartPlate *plate);
    // Position of a plate when every printer group has a block of its own (lines of plates, groups below each other).
    Vec2d compute_group_row_position(int index);
    void render_group_frames();
    //generate icon textures
    void generate_icon_textures();
    void release_icon_textures();

    friend class cereal::access;
    friend class UndoRedo::StackImpl;
    friend class PartPlate;
//render plate repetitive object and so on
private:
    void  generate_print_polygon(ExPolygon &print_polygon);
    void  generate_exclude_polygon(ExPolygon &exclude_polygon);
    void  calc_triangles(const ExPolygon &poly);
    void  calc_vertex_for_icons(int index, GLModel &gl_model);
    void  calc_exclude_triangles(const ExPolygon &poly);
    void  calc_heat_soak_lines();
    void  apply_heat_soak_to_plates();
    void  calc_triangles_from_polygon(const ExPolygon &poly, GLModel& render_model);
    void  calc_gridlines(const ExPolygon &poly, const BoundingBox &pp_bbox);
    void  calc_vertex_for_number(int index, bool one_number, GLModel &gl_model);
private:
    int                                   m_plate_hover_index{-1};
    int                                   m_plate_hover_action{-1};

    std::vector<Geometry::Transformation> m_plate_trans; // MAX_PLATE_COUNT
    unsigned int                          m_plate_mats_vbo{0};
    bool                                  m_update_plate_mats_vbo{true};

    std::vector<Geometry::Transformation> m_unselected_plate_trans;
    unsigned int                          m_unselected_plate_mats_vbo{0};
    bool                                  m_update_unselected_plate_mats_vbo{true};
    ExPolygon                             m_print_polygon;
    GLModel                               m_triangles;
    GLModel                               m_exclude_triangles;
    GLModel                               m_wrapping_detection_triangles;
    GLModel                               m_heat_soak_inner_lines;
    GLModel                               m_heat_soak_outer_lines;
    bool                                  m_heat_soak_visible{false};
    GLModel                               m_gridlines;
    GLModel                               m_gridlines_bolder;
    GLModel                               m_del_icon;
    GLModel                               m_arrange_icon;
    GLModel                               m_orient_icon;
    GLModel                               m_lock_icon;
    GLModel                               m_plate_settings_icon;
    GLModel                               m_plate_filament_map_icon;
    GLModel                               m_plate_idx_icon;
    float                                 m_scale_factor{1.0f};

public:
    class BedTextureInfo {
    public:
        class TexturePart {
        public:
            // position
            float x;
            float y;
            float w;
            float h;
            unsigned int vbo_id;
            std::string filename;
            GLTexture* texture { nullptr };
            Vec2d offset;
            GLModel*    buffer{nullptr};
            TexturePart(float xx, float yy, float ww, float hh, std::string file){
                x = xx; y = yy;
                w = ww; h = hh;
                filename = file;
                texture = nullptr;
                buffer = nullptr;
                vbo_id = 0;
                offset = Vec2d(0, 0);
            }

            TexturePart(const TexturePart& part) {
                this->x = part.x;
                this->y = part.y;
                this->w = part.w;
                this->h = part.h;
                this->offset = part.offset;
                this->buffer    = part.buffer;
                this->filename  = part.filename;
                this->texture   = part.texture;
                this->vbo_id    = part.vbo_id;
            }

            void  update_pos(float xx, float yy, float ww, float hh){
                x        = xx;
                y        = yy;
                w        = ww;
                h        = hh;
            }
            void update_file(std::string file) {
                filename = file;
            }

            void update_buffer();
            void reset();
        private:
            void release_vbo();
        };
        std::vector<TexturePart> parts;
        void                     reset();

        // Resolve SVG + position for double-extruder bottom texture parts.
        // Priority:
        //   1) bind_name  -> "<left_bottom_base>_<bind>.svg", pos prefers longer then rect
        //   2) end_name   -> "<bottom_base>_<end>.svg" at bottom_rect
        //   3) longer rect / bottom_rect -> update_pos only
        // left_bottom_base / bottom_base are filenames without ".svg".
        // bed_type + longer_ignore_list: skip bottom_rect_longer when bed type is listed.
        static void apply_bottom_texture(
            TexturePart &               part,
            const std::string &         left_bottom_base,
            const std::string &         bottom_base,
            const std::string &         bind_name,
            const std::string &         bottom_texture_end_name,
            const std::array<float, 4> &bottom_rect,
            const std::array<float, 4> &bottom_rect_longer,
            BedType                     bed_type,
            const std::vector<std::string> &longer_ignore_list);
    };

    static const unsigned int MAX_PLATES_COUNT = MAX_PLATE_COUNT;
    static GLTexture bed_textures[(unsigned int)btCount];
    static bool is_load_bedtype_textures;
    static bool is_load_cali_texture;
    static bool is_load_extruder_only_area_textures;

    PartPlateList(int width, int depth, int height, Plater* platerObj, Model* modelObj, PrinterTechnology tech = ptFFF);
    PartPlateList(Plater* platerObj, Model* modelObj, PrinterTechnology tech = ptFFF);
    ~PartPlateList();

    //this may be happened after machine changed
    void reset_size(int width, int depth, int height, bool reload_objects = true, bool update_shapes = false);
    //clear all the instances in the plate, but keep the plates
    void clear(bool delete_plates = false, bool release_print_list = false, bool except_locked = false, int plate_index = -1);
    //clear all the instances in the plate, and delete the plates, only keep the first default plate
    void reset(bool do_init);
    //compute the origin for printable plate with index i using new width
    Vec3d compute_origin_using_new_size(int i, int new_width, int new_depth);

    void update_plate_trans(int count);
    void update_unselected_plate_trans(int count);
    //reset partplate to init states
    void reinit();
    void set_bed3d(Bed3D* _bed3d);
    Bed3D *get_bed3d() { return m_bed3d; }
    //get the plate stride
    double plate_stride_x();
    double plate_stride_y();

    /* printer groups */
    int  get_group_count() const { return (int) m_groups.size(); }
    int  get_active_group_id() const { return m_active_group; }
    std::vector<int> get_group_ids() const;
    // Geometry of a group, the active one included. Falls back to the active group for an unknown id.
    const PlateGroup &group(int group_id);
    void set_group_name(int group_id, const std::string &name);
    // True if plates of more than one printer group exist. Each group then has a block of its own.
    bool has_printer_groups() { return has_mixed_groups(); }
    // Number of plates in a group.
    int  get_group_plate_count(int group_id) const;
    // Creates a new group with the bed of the active group and returns its id.
    int  create_group();
    // Moves a plate into a group. The plate takes the bed of that group.
    void set_plate_group(int plate_index, int group_id);
    // Makes the group of the current plate the active one. Returns true if the active group changed.
    bool activate_current_plate_group();
    // Lays the plates out again if the largest bed in use changed, e.g. after a group lost its last plate.
    void update_group_layout();
    void get_plate_size(int& width, int& depth, int& height) {
        width = m_plate_width;
        depth = m_plate_depth;
        height = m_plate_height;
    }
    // Pantheon: update plates after moving plate to the front
    void update_plates();
    /*basic plate operations*/
    //create an empty plate and return its index
    int create_plate(bool adjust_position = true);

    //destroy print which has the index of print_index
    int destroy_print(int print_index);

    void add_plate();
    //delete a plate by index
    int delete_plate(int index);

    //delete a plate by pointer
    //int delete_plate(PartPlate* plate);
    void delete_selected_plate();

    bool check_all_plate_local_bed_type(const std::vector<BedType>& cur_bed_types);
    //get a plate pointer by index
    PartPlate* get_plate(int index);

    void get_height_limits(float& height_to_lid, float& height_to_rod)
    {
        height_to_lid = m_height_to_lid;
        height_to_rod = m_height_to_rod;
    }

    void set_height_limits_mode(PartPlate::HeightLimitMode mode)
    {
        m_height_limit_mode = mode;
    }

    int get_curr_plate_index() const { return m_current_plate; }
    PartPlate* get_curr_plate() { return m_plate_list[m_current_plate]; }
    const PartPlate *get_curr_plate() const { return m_plate_list[m_current_plate]; }
    // Accessor for the virtual (unprintable) plate used to park off-bed instances.
    PartPlate&       get_unprintable_plate() { return unprintable_plate; }
    const PartPlate& get_unprintable_plate() const { return unprintable_plate; }
    ThumbnailData &get_thumbnail_assembly_view_data() { return m_thumbnail_assembly_view_data; }
    const ThumbnailData &get_thumbnail_assembly_view_data() const { return m_thumbnail_assembly_view_data; }
    void reset_thumbnail_assembly_view_data() { m_thumbnail_assembly_view_data.reset(); }

    std::vector<PartPlate*>& get_plate_list() { return m_plate_list; };

    PartPlate* get_selected_plate();

    std::vector<PartPlate*> get_nonempty_plate_list();

    std::vector<const GCodeProcessorResult*> get_nonempty_plates_slice_results();
    // Resets plate_idx's tower to the machine default position, pulled back into the
    // legal range and clear of forbidden regions.
    void set_default_wipe_tower_pos_for_plate(int plate_idx, bool init_pos = false);

    // The active printer's native default wipe tower position (plate-local, min corner),
    // before any clamping or forbidden-region avoidance.
    Vec2d get_machine_default_wipe_tower_pos() const;

    //compute the origin for printable plate with index i
    Vec3d get_current_plate_origin() { return compute_origin(m_current_plate, m_plate_cols); }
    Vec2d get_current_shape_position() { return compute_shape_position(m_current_plate, m_plate_cols); }
    Pointfs get_exclude_area() { return m_exclude_areas; }
    Pointfs get_wrapping_exclude_area() const { return m_wrapping_exclude_areas; }

    std::set<int> get_extruders(bool conside_custom_gcode = false) const;

    //select plate
    int select_plate(int index);

    //get the plate counts, not including the invalid plate
    int get_plate_count() const;

    //update the plate cols due to plate count change
    void update_plate_cols();

    void update_all_plates_pos_and_size(bool adjust_position = true, bool with_unprintable_move = true, bool switch_plate_type = false, bool do_clear = true);

    //get the plate cols
    int get_plate_cols() { return m_plate_cols; }

    //move the plate to position index
    int move_plate_to_index(int old_index, int new_index);

    //lock plate
    int lock_plate(int index, bool state);

    //is locked
    bool is_locked(int index) { return m_plate_list[index]->is_locked();}

    //find plate by print index, return -1 if not found
    int find_plate_by_print_index(int index);

    /*instance related operations*/
    //find instance in which plate, return -1 when not found
    //this function only judges whether it is intersect with plate
    int find_instance(int obj_id, int instance_id);
    int find_instance(BoundingBoxf3& bounding_box);

    //find instance belongs to which plate
    //this function not only judges whether it is intersect with plate, but also judges whether it is fully included in plate
    //returns -1 when can not find any plate
    int find_instance_belongs(int obj_id, int instance_id);

    //notify instance's update, need to refresh the instance in plates
    int notify_instance_update(int obj_id, int instance_id, bool is_new = false);

    //notify instance is removed
    int notify_instance_removed(int obj_id, int instance_id);

    //add instance to special plate, need to remove from the original plate
    int add_to_plate(int obj_id, int instance_id, int plate_id);

    //reload all objects
    int reload_all_objects(bool except_locked = false, int plate_index = -1);

    //reload objects for newly created plate
    int construct_objects_list_for_new_plate(int plate_index);
    std::vector<Vec2d> get_plate_wrapping_detection_area();
    /* arrangement related functions */
    //compute the plate index
    int compute_plate_index(arrangement::ArrangePolygon& arrange_polygon);
    //preprocess an arrangement::ArrangePolygon, return true if it is in a locked plate
    bool preprocess_arrange_polygon(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected);
    bool preprocess_arrange_polygon_other_locked(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected);
    bool preprocess_exclude_areas(arrangement::ArrangePolygons& unselected, bool enable_wrapping_detect, int num_plates = 16, float inflation = 0);
    bool preprocess_nonprefered_areas(arrangement::ArrangePolygons& regions, int num_plates = 1, float inflation=0);

    void postprocess_bed_index_for_selected(arrangement::ArrangePolygon& arrange_polygon);
    void postprocess_bed_index_for_unselected(arrangement::ArrangePolygon& arrange_polygon);
    void postprocess_bed_index_for_current_plate(arrangement::ArrangePolygon& arrange_polygon);

    //postprocess an arrangement:;ArrangePolygon
    void postprocess_arrange_polygon(arrangement::ArrangePolygon& arrange_polygon, bool selected);

    /*rendering related functions*/
    void render_instance(bool  bottom,
                         bool  only_current           = false,
                         bool  only_body              = false,
                         bool  force_background_color = false,
                         int   hover_id               = -1,
                         bool  show_grid              = true,
                         bool  enable_multi_instance  = true);
    void render_instance_grid(bool bottom);
    void render_unselected_grid(bool bottom);
    void render_instance_background(bool force_default_color = false);
    void render_unselected_background(bool force_default_color);
    void render_grid(bool bottom);
    void render_wrapping_detection_area(bool force_default_color);
    void render_exclude_area(bool force_default_color);
    void render_heat_soak_area(bool force_default_color);
    void render_instance_exclude_area(bool force_default_color);
    void render_unselected_exclude_area(bool force_default_color);

    void on_change_color_mode(bool is_dark) { m_is_dark = is_dark; }
    void render(bool bottom, bool only_current = false, bool only_body = false, int hover_id = -1, bool render_cali = false, bool show_grid = true, bool enable_multi_instance = true);
    void render_for_picking_pass();
    void set_render_option(bool bedtype_texture, bool plate_settings);
    void set_render_cali(bool value = true) { render_cali_logo = value; }
    BoundingBoxf3& get_bounding_box() { return m_bounding_box; }
    //int select_plate_by_hover_id(int hover_id);
    int select_plate_by_obj(int obj_index, int instance_index);
    void calc_bounding_boxes();
    void select_plate_view();
    bool set_shapes(const Pointfs              &shape,
                    const Pointfs              &exclude_areas,
                    const Pointfs              &wrapping_exclude_areas,
                    const std::vector<Pointfs> &extruder_areas,
                    const std::vector<double>  &extruder_heights,
                    const std::string          &custom_texture,
                    float                       height_to_lid,
                    float                       height_to_rod);
    void set_heat_soak_areas(const Pointfs &heat_soak_areas);
    // Pure query: highest heat-soak prompt level on the current plate (0 / 1 / 2).
    int  get_cur_plate_soak_level() const;
    void set_heat_soak_visible(bool visible);
    bool is_heat_soak_visible() const;
    void set_hover_id(int id);
    void reset_hover_id();
    bool intersects(const BoundingBoxf3 &bb);
    bool contains(const BoundingBoxf3 &bb);

    const std::string &get_logo_texture_filename() { return m_logo_texture_filename; }
    void               update_logo_texture_filename(const std::string &texture_filename);
    /*slice related functions*/
    //update current slice context into backgroud slicing process
    void update_slice_context_to_current_plate(BackgroundSlicingProcess& process);
    //return the current fff print object
    Print& get_current_fff_print() const;
    //return the slice result
    GCodeProcessorResult* get_current_slice_result() const;
    //will create a plate and load gcode, return the plate index
    int create_plate_from_gcode_file(const std::string& filename);

    //invalid all the plater's slice result
    void invalid_all_slice_result();
    //set current plater's slice result to valid
    void update_current_slice_result_state(bool valid) { m_plate_list[m_current_plate]->update_slice_result_valid_state(valid); }
    //is slice result valid or not
    bool is_all_slice_results_valid() const;
    bool is_all_slice_results_ready_for_print() const;
    bool is_all_plates_ready_for_slice() const;
    bool is_all_slice_result_ready_for_export() const;
    void print() const;

    //get the all the sliced result
    void get_sliced_result(std::vector<bool>& sliced_result, std::vector<std::string>& gcode_paths);
    //retruct plates structures after de-serialize
    int rebuild_plates_after_deserialize(std::vector<bool>& previous_sliced_result, std::vector<std::string>& previous_gcode_paths);

    //retruct plates structures after auto-arrangement
    int rebuild_plates_after_arrangement(bool recycle_plates = true, bool except_locked = false, int plate_index = -1);

    /* load/store releted functions, with_gcode = true and plate_idx = -1, export all gcode
    * if with_gcode = true and specify plate_idx, export plate_idx gcode only
    */
    int store_to_3mf_structure(PlateDataPtrs& plate_data_list, bool with_slice_info = true, int plate_idx = -1);
    int load_from_3mf_structure(PlateDataPtrs& plate_data_list, int filament_count = 1);
    //load gcode files
    int load_gcode_files();

    template<class Archive> void serialize(Archive& ar)
    {
        //ar(cereal::base_class<ObjectBase>(this));
        //Cancel undo/redo for m_shape ,m_plate_width, m_plate_depth, m_plate_height,Because the printing area of different models is different, currently if the grid changes, it cannot correspond to the model on the left ui
        ar(m_height_to_lid, m_height_to_rod, m_height_limit_mode, m_plate_count, m_current_plate, m_plate_list, unprintable_plate);
        //ar(m_plate_width, m_plate_depth, m_plate_height, m_plate_count, m_current_plate);
    }
    struct Rect
    {
        int x;
        int y;
        int w;
        int h;
    };
    bool calc_extruder_only_area(Rect &left_only_rect, Rect &right_only_rect);
    void init_bed_type_info(const VendorProfile::PrinterModel *printer_model = nullptr, int current_extruder_count = 0);
    bool init_extruder_only_area_info();
    void load_bedtype_textures(const VendorProfile::PrinterModel *printer_model = nullptr, int current_extruder_count = 0);
    void load_extruder_only_area_textures();

    void show_cali_texture(bool show = true);
    void init_cali_texture_info();
    void load_cali_textures();

    void on_extruder_count_changed(int extruder_count);

    void set_filament_count(int filament_count);
    void on_filament_deleted(int filament_count, int filament_id);
    void on_filament_added(int filament_count);

    std::map<int, bool> m_allow_bed_type_in_double_nozzle;
    BedTextureInfo bed_texture_info[btCount];
    BedTextureInfo cali_texture_info;
    BedTextureInfo extruder_only_area_info[(unsigned char) Slic3r::ExtruderOnlyAreaType::btAreaCount];
};

} // namespace GUI
} // namespace Slic3r

namespace cereal
{
    template <class Archive> struct specialize<Archive, Slic3r::GUI::PartPlate, cereal::specialization::member_load_save> {};
}
#endif //__part_plate_hpp_
