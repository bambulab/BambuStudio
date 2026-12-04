#include <cstddef>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <vector>
#include <string>
#include <future>
#include <GL/glew.h>
#include <boost/algorithm/string.hpp>
#include <boost/optional.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include "libslic3r/Log.hpp"
#include <boost/nowide/convert.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/GCode/BedExcludeChecker.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "slic3r/GUI/OpenGLManager.hpp"

#include "I18N.hpp"
#include "GUI_App.hpp"
#include "DeviceCore/DevConfigUtil.h"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "BackgroundSlicingProcess.hpp"
#include "FilamentMapPanel.hpp"
#include "Widgets/Label.hpp"
#include "3DBed.hpp"
#include "PartPlate.hpp"
#include "WipeTowerPlacement.hpp"
#include "GLCanvas3D.hpp"
#include "Camera.hpp"
#include "GUI_Colors.hpp"
#include "GUI_ObjectList.hpp"
#include "Tab.hpp"
#include "format.hpp"
#include "../Utils/HelioDragon.hpp"
#include <imgui/imgui_internal.h>
#include <wx/dcgraph.h>
using boost::optional;
namespace fs = boost::filesystem;

static const float GROUND_Z = -0.03f;
static const float GRABBER_X_FACTOR = 0.20f;
static const float GRABBER_Y_FACTOR = 0.03f;
static const float GRABBER_Z_VALUE = 0.5f;
static unsigned int GLOBAL_PLATE_INDEX = 0;

static const double LOGICAL_PART_PLATE_GAP = 1. / 5.;
// printer groups: extra distance between the rows of two groups, margins of the frame around a group
static const double PRINTER_GROUP_ROW_GAP       = 75.;
static const int    PRINTER_GROUP_MAX_COLS      = 4;   // plates of a group next to each other before a new line starts
static const double PRINTER_GROUP_FRAME_LEFT    = 8.;
static const double PRINTER_GROUP_FRAME_BOTTOM  = 8.;
static const double PRINTER_GROUP_FRAME_RIGHT   = 28.; // room for the plate icons
static const double PRINTER_GROUP_FRAME_TOP     = 20.; // room for the plate name
static const double PRINTER_GROUP_FRAME_RADIUS  = 8.;
static const double PRINTER_GROUP_LABEL_HEIGHT  = 18.;
static const int PARTPLATE_ICON_SIZE = 16;
static const int PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE = 12;
static const int PARTPLATE_PLATE_NAME_FIX_HEIGHT_SIZE = 20;
static const int PARTPLATE_ICON_GAP_TOP = 3;
static const int PARTPLATE_NAME_EDIT_ICON_GAP_LEFT = 3;
static const int PARTPLATE_ICON_GAP_LEFT = 3;
static const int PARTPLATE_ICON_GAP_Y = 5;
static const int PARTPLATE_TEXT_OFFSET_X1 = 3;
static const int PARTPLATE_TEXT_OFFSET_X2 = 1;
static const int PARTPLATE_TEXT_OFFSET_Y = 1;
static const int PARTPLATE_PLATENAME_OFFSET_Y  = 10;


namespace {

// Heat-soak zones are two nested rectangles: inner rect first (points [0, 4)),
// then outer rect (points [4, 8)).
constexpr size_t HEAT_SOAK_POINTS_PER_RECT = 4;
constexpr size_t HEAT_SOAK_TOTAL_POINTS    = HEAT_SOAK_POINTS_PER_RECT * 2;

std::array<Slic3r::Polygon, 2> make_heat_soak_polygons(const Slic3r::Pointfs &heat_soak_area)
{
	std::array<Slic3r::Polygon, 2> polygons;
	for (size_t polygon_idx = 0; polygon_idx < polygons.size(); ++polygon_idx) {
		const size_t begin = polygon_idx * HEAT_SOAK_POINTS_PER_RECT;
		for (size_t i = begin; i < begin + HEAT_SOAK_POINTS_PER_RECT && i < heat_soak_area.size(); ++i)
			polygons[polygon_idx].append({scale_(heat_soak_area[i].x()), scale_(heat_soak_area[i].y())});
	}
	return polygons;
}

} // namespace


std::array<unsigned char, 4>  PlateTextureForeground = {0x0, 0xae, 0x42, 0xff};

namespace Slic3r {

std::pair<float, float> get_wipe_tower_default_pos(const DynamicPrintConfig &config, int plate_width, int plate_depth)
{
    auto opt = config.option<ConfigOptionPoint>("default_wipe_tower_pos");
    double nx = std::clamp(opt ? opt->value.x() : 0.644, 0.0, 1.0);
    double ny = std::clamp(opt ? opt->value.y() : 0.977, 0.0, 1.0);
    return {static_cast<float>(nx * plate_width), static_cast<float>(ny * plate_depth)};
}

arrangement::ArrangePolygon init_clamped_wipe_tower_pos(
    DynamicPrintConfig &config,
    const GUI::PartPlate *plate,
    int plate_index,
    int plate_width,
    int plate_depth,
    int extruder_count,
    int plate_extruder_count,
    bool legacy_behavior)
{
    auto [x, y] = get_wipe_tower_default_pos(config, plate_width, plate_depth);

    ConfigOptionFloats *wipe_x_option = config.option<ConfigOptionFloats>("wipe_tower_x", true);
    ConfigOptionFloats *wipe_y_option = config.option<ConfigOptionFloats>("wipe_tower_y", true);
    ConfigOptionFloat wt_x_opt(x);
    ConfigOptionFloat wt_y_opt(y);
    wipe_x_option->set_at(&wt_x_opt, plate_index, 0);
    wipe_y_option->set_at(&wt_y_opt, plate_index, 0);

    Vec3d wipe_tower_size, wipe_tower_pos;
    auto ap = plate->estimate_wipe_tower_polygon(
        config, plate_index, wipe_tower_pos, wipe_tower_size,
        extruder_count, plate_extruder_count, true, legacy_behavior);

    wt_x_opt.value = wipe_tower_pos(0);
    wt_y_opt.value = wipe_tower_pos(1);
    wipe_x_option->set_at(&wt_x_opt, plate_index, 0);
    wipe_y_option->set_at(&wt_y_opt, plate_index, 0);

    return ap;
}

namespace GUI {

std::array<float, 4> PartPlate::SELECT_COLOR		= { 0.2666f, 0.2784f, 0.2784f, 1.0f }; //{ 0.4196f, 0.4235f, 0.4235f, 1.0f };
std::array<float, 4> PartPlate::UNSELECT_COLOR		= { 0.82f, 0.82f, 0.82f, 1.0f };
std::array<float, 4> PartPlate::UNSELECT_DARK_COLOR		= { 0.384f, 0.384f, 0.412f, 1.0f };
std::array<float, 4> PartPlate::DEFAULT_COLOR		= { 0.5f, 0.5f, 0.5f, 1.0f };
std::array<float, 4> PartPlate::LINE_TOP_COLOR		= { 0.89f, 0.89f, 0.89f, 1.0f };
std::array<float, 4> PartPlate::LINE_TOP_DARK_COLOR		= { 0.431f, 0.431f, 0.463f, 1.0f };
std::array<float, 4> PartPlate::LINE_TOP_SEL_COLOR  = { 0.5294f, 0.5451, 0.5333f, 1.0f};
std::array<float, 4> PartPlate::LINE_TOP_SEL_DARK_COLOR = { 0.298f, 0.298f, 0.3333f, 1.0f};
std::array<float, 4> PartPlate::LINE_BOTTOM_COLOR	= { 0.8f, 0.8f, 0.8f, 0.4f };
std::array<float, 4> PartPlate::HEIGHT_LIMIT_TOP_COLOR		= { 0.6f, 0.6f, 1.0f, 1.0f };
std::array<float, 4> PartPlate::HEIGHT_LIMIT_BOTTOM_COLOR	= { 0.4f, 0.4f, 1.0f, 1.0f };


void PartPlate::update_render_colors()
{
	PartPlate::SELECT_COLOR			= GLColor(RenderColor::colors[RenderCol_Plate_Selected]);
	PartPlate::UNSELECT_COLOR		= GLColor(RenderColor::colors[RenderCol_Plate_Unselected]);
	PartPlate::DEFAULT_COLOR		= GLColor(RenderColor::colors[RenderCol_Plate_Default]);
	PartPlate::LINE_TOP_COLOR		= GLColor(RenderColor::colors[RenderCol_Plate_Line_Top]);
	PartPlate::LINE_BOTTOM_COLOR	= GLColor(RenderColor::colors[RenderCol_Plate_Line_Bottom]);
}

void PartPlate::load_render_colors()
{
	RenderColor::colors[RenderCol_Plate_Selected] = IMColor(SELECT_COLOR);
	RenderColor::colors[RenderCol_Plate_Unselected] = IMColor(UNSELECT_COLOR);
	RenderColor::colors[RenderCol_Plate_Default] = IMColor(DEFAULT_COLOR);
	RenderColor::colors[RenderCol_Plate_Line_Top] = IMColor(LINE_TOP_COLOR);
	RenderColor::colors[RenderCol_Plate_Line_Bottom] = IMColor(LINE_BOTTOM_COLOR);
}


PartPlate::PartPlate()
	: ObjectBase(-1), m_plater(nullptr), m_model(nullptr), m_quadric(nullptr)
{
	assert(this->id().invalid());
	init();
}

PartPlate::PartPlate(PartPlateList *partplate_list, Vec3d origin, int width, int depth, int height, Plater* platerObj, Model* modelObj, bool printable, PrinterTechnology tech)
	:m_partplate_list(partplate_list), m_plater(platerObj), m_model(modelObj), printer_technology(tech), m_origin(origin), m_width(width), m_depth(depth), m_height(height),  m_printable(printable)
{
	init();
}

PartPlate::~PartPlate()
{
	clear();
	//if (m_quadric != nullptr)
	//	::gluDeleteQuadric(m_quadric);
	release_opengl_resource();

	//boost::nowide::remove(m_tmp_gcode_path.c_str());
}

void PartPlate::init()
{
	m_locked = false;
	m_ready_for_slice = true;
	m_slice_result_valid = false;
	m_slice_percent = 0.0f;
	m_hover_id = -1;
	m_selected = false;
	//m_quadric = ::gluNewQuadric();
	//if (m_quadric != nullptr)
	//	::gluQuadricDrawStyle(m_quadric, GLU_FILL);

	m_print_index = -1;
	m_print = nullptr;
	// 先判断 m_plater，命令行和校准不能调用 wxGetApp()
	const ConfigBase* printer_config = nullptr;
	if (m_plater) {
		if (PresetBundle* bundle = wxGetApp().preset_bundle)
			printer_config = &bundle->printers.get_edited_preset().config;
	}
	reset_default_filament_map_mode(printer_config);
}

BedType PartPlate::get_bed_type(bool load_from_project) const
{
	std::string bed_type_key = "curr_bed_type";

	if (m_config.has(bed_type_key)) {
		BedType bed_type = m_config.opt_enum<BedType>(bed_type_key);
		return bed_type;
	}

	if (!load_from_project || !m_plater || !wxGetApp().preset_bundle)
		return btDefault;

	DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
	if (proj_cfg.has(bed_type_key))
		return proj_cfg.opt_enum<BedType>(bed_type_key);
	return btDefault;
}

void PartPlate::set_bed_type(BedType bed_type)
{
    std::string bed_type_key = "curr_bed_type";

    // should be called in GUI context
    assert(m_plater != nullptr);

    // update slice state
    BedType old_real_bed_type = get_bed_type();
    if (old_real_bed_type == btDefault) {
        DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
        if (proj_cfg.has(bed_type_key))
            old_real_bed_type = proj_cfg.opt_enum<BedType>(bed_type_key);
    }
    BedType new_real_bed_type = bed_type;
    if (bed_type == BedType::btDefault) {
        DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
        if (proj_cfg.has(bed_type_key))
            new_real_bed_type = proj_cfg.opt_enum<BedType>(bed_type_key);
    }
    if (old_real_bed_type != new_real_bed_type) {
        update_slice_result_valid_state(false);
    }

    if (bed_type == BedType::btDefault)
        m_config.erase(bed_type_key);
    else
        m_config.set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(bed_type));
}

void PartPlate::reset_bed_type()
{
    m_config.erase("curr_bed_type");
}

void PartPlate::set_print_seq(PrintSequence print_seq)
{
    std::string print_seq_key = "print_sequence";

    // should be called in GUI context
    assert(m_plater != nullptr);

    // update slice state
    PrintSequence old_real_print_seq = get_print_seq();
    if (old_real_print_seq == PrintSequence::ByDefault) {
        auto curr_preset_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
        if (curr_preset_config.has(print_seq_key))
            old_real_print_seq = curr_preset_config.option<ConfigOptionEnum<PrintSequence>>(print_seq_key)->value;
    }

    PrintSequence new_real_print_seq = print_seq;

    if (print_seq == PrintSequence::ByDefault) {
        auto curr_preset_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
        if (curr_preset_config.has(print_seq_key))
            new_real_print_seq = curr_preset_config.option<ConfigOptionEnum<PrintSequence>>(print_seq_key)->value;
    }

    if (old_real_print_seq != new_real_print_seq) {
        update_slice_result_valid_state(false);
    }

    //print_seq_same_global = same_global;
    if (print_seq == PrintSequence::ByDefault)
        m_config.erase(print_seq_key);
    else
        m_config.set_key_value(print_seq_key, new ConfigOptionEnum<PrintSequence>(print_seq));
}

PrintSequence PartPlate::get_print_seq() const
{
    std::string print_seq_key = "print_sequence";

    if (m_config.has(print_seq_key)) {
        PrintSequence print_seq = m_config.opt_enum<PrintSequence>(print_seq_key);
        return print_seq;
    }

    return PrintSequence::ByDefault;
}

PrintSequence PartPlate::get_real_print_seq(bool* plate_same_as_global) const
{
	PrintSequence global_print_seq = wxGetApp().global_print_sequence();
    PrintSequence curr_plate_seq = get_print_seq();
    if (curr_plate_seq == PrintSequence::ByDefault) {
		curr_plate_seq = global_print_seq;
    }

	if(plate_same_as_global)
		*plate_same_as_global = (curr_plate_seq == global_print_seq);

    return curr_plate_seq;
}

std::vector<int> PartPlate::get_real_filament_maps(const DynamicConfig& g_config, bool* use_global_param) const
{
	auto maps = get_filament_maps();
	if (!maps.empty()) {
		if (use_global_param) { *use_global_param = false; }
		return maps;
	}
	auto g_maps = g_config.option<ConfigOptionInts>("filament_map")->values;
	if (use_global_param) { *use_global_param = true; }
	return g_maps;
}

FilamentMapMode PartPlate::get_real_filament_map_mode(const DynamicConfig& g_config, bool* use_global_param) const
{
	auto mode = get_filament_map_mode();
	if (FilamentMapMode::fmmDefault != mode) {
		if (use_global_param) { *use_global_param = false; };
		return mode;
	}

	auto g_mode = g_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode")->value;
	if (use_global_param) { *use_global_param = true; }
	return g_mode;
}

std::vector<int> PartPlate::get_real_filament_volume_maps(const DynamicConfig& g_config, bool* use_global_param) const
{
	auto maps = get_filament_volume_maps();
	if (!maps.empty()) {
		if (use_global_param) { *use_global_param = false; }
		return maps;
	}
	auto g_maps = g_config.option<ConfigOptionInts>("filament_volume_map")->values;
	if (use_global_param) { *use_global_param = true; }
	return g_maps;
}

bool PartPlate::has_spiral_mode_config() const
{
	std::string key = "spiral_mode";
	return m_config.has(key);
}

bool PartPlate::get_spiral_vase_mode() const
{
	std::string key = "spiral_mode";
	if (m_config.has(key)) {
		return m_config.opt_bool(key);
	}
	else {
		DynamicPrintConfig* global_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
		if (global_config->has(key))
			return global_config->opt_bool(key);
	}
	return false;
}

void PartPlate::set_spiral_vase_mode(bool spiral_mode, bool as_global)
{
	std::string key = "spiral_mode";
	if (as_global)
		m_config.erase(key);
	else {
		if (spiral_mode) {
			if (get_spiral_vase_mode())
				return;
			// Secondary confirmation
			auto answer = static_cast<TabPrintPlate*>(wxGetApp().plate_tab)->show_spiral_mode_settings_dialog(false);
			if (answer == wxID_YES) {
				m_config.set_key_value(key, new ConfigOptionBool(true));
				set_vase_mode_related_object_config();
			}
		}
		else
			m_config.set_key_value(key, new ConfigOptionBool(false));
	}
}

bool PartPlate::valid_instance(int obj_id, int instance_id) const
{
	if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
	{
		ModelObject* object = m_model->objects[obj_id];
		if ((instance_id >= 0) && (instance_id < object->instances.size()))
			return true;
	}

	return false;
}

void PartPlate::calc_bounding_boxes() const {
	BoundingBoxf3* bounding_box = const_cast<BoundingBoxf3*>(&m_bounding_box);
	*bounding_box = BoundingBoxf3();
	for (const Vec2d& p : m_shape) {
		bounding_box->merge({ p(0), p(1), 0.0 });
	}

	BoundingBoxf3* extended_bounding_box = const_cast<BoundingBoxf3*>(&m_extended_bounding_box);
	*extended_bounding_box = m_bounding_box;

	double half_x = bounding_box->size().x() * GRABBER_X_FACTOR;
	double half_y = bounding_box->size().y() * 1.0f * GRABBER_Y_FACTOR;
	double half_z = GRABBER_Z_VALUE;
	Vec3d center(bounding_box->center().x(), bounding_box->min(1) -half_y, GROUND_Z);
	m_grabber_box.min = Vec3d(center.x() - half_x, center.y() - half_y, center.z() - half_z);
	m_grabber_box.max = Vec3d(center.x() + half_x, center.y() + half_y, center.z() + half_z);
	m_grabber_box.defined = true;
	extended_bounding_box->merge(m_grabber_box);

    //calc exclude area bounding box
    m_exclude_bounding_box.clear();
    BoundingBoxf3 exclude_bb;
    for (int index = 0; index < m_exclude_area.size(); index ++) {
		const Vec2d& p = m_exclude_area[index];

		if (index % 4 == 0)
			exclude_bb = BoundingBoxf3();

		exclude_bb.merge({ p(0), p(1), 0.0 });

		if (index % 4 == 3)
		{
			exclude_bb.max(2) = m_depth;
			exclude_bb.min(2) = GROUND_Z;
			m_exclude_bounding_box.emplace_back(exclude_bb);
		}
	}
}

void PartPlate::calc_height_limit() {
	Lines3 bottom_h_lines, top_lines, top_h_lines, common_lines;
	int shape_count = m_shape.size();
	float first_z = 0.02f;
	for (int i = 0; i < shape_count; i++) {
		auto &cur_p = m_shape[i];
		Vec3crd p1(scale_(cur_p.x()), scale_(cur_p.y()), scale_(first_z));
		Vec3crd p2(scale_(cur_p.x()), scale_(cur_p.y()), scale_(m_height_to_rod));
		Vec3crd p3(scale_(cur_p.x()), scale_(cur_p.y()), scale_(m_height_to_lid));

		common_lines.emplace_back(p1, p2);
		top_lines.emplace_back(p2, p3);

		Vec2d next_p;
		if (i < (shape_count - 1)) {
			next_p = m_shape[i+1];

		}
		else {
			next_p = m_shape[0];
		}
		Vec3crd p4(scale_(cur_p.x()), scale_(cur_p.y()), scale_(m_height_to_rod));
		Vec3crd p5(scale_(next_p.x()), scale_(next_p.y()), scale_(m_height_to_rod));
		bottom_h_lines.emplace_back(p4, p5);

		Vec3crd p6(scale_(cur_p.x()), scale_(cur_p.y()), scale_(m_height_to_lid));
		Vec3crd p7(scale_(next_p.x()), scale_(next_p.y()), scale_(m_height_to_lid));
		top_h_lines.emplace_back(p6, p7);
	}
	//std::copy(bottom_lines.begin(), bottom_lines.end(), std::back_inserter(bottom_h_lines));
	std::copy(top_lines.begin(), top_lines.end(), std::back_inserter(top_h_lines));
    m_height_limit_common.reset();
    if (!m_height_limit_common.init_model_from_lines(common_lines))
		BOOST_LOG_TRIVIAL(error) << "Unable to create height limit bottom lines\n";
    m_height_limit_bottom.reset();
    if (!m_height_limit_bottom.init_model_from_lines(bottom_h_lines))
		BOOST_LOG_TRIVIAL(error) << "Unable to create height limit bottom lines\n";
    m_height_limit_top.reset();
    if (!m_height_limit_top.init_model_from_lines(top_h_lines))
		BOOST_LOG_TRIVIAL(error) << "Unable to create height limit top lines\n";
}

int PartPlate::get_right_icon_offset_bed(int i)
{
    if (&wxGetApp() && wxGetApp().plater()) {
        auto offset = wxGetApp().plater()->get_right_icon_offset_bed(i);
        if (i > 0 && offset == 0) {
            return 0;
        }
        return offset == 0 ? PARTPLATE_ICON_GAP_LEFT : offset;
    } else {
        return PARTPLATE_ICON_GAP_LEFT;
    }
}

void PartPlate::calc_vertex_for_plate_name(GLTexture &texture, GLModel &gl_model)
{
	if (texture.get_width() > 0 && texture.get_height()) {
	    wxCoord   w, h;
        auto      bed_ext = get_extents(m_partplate_list->m_shape);
		auto      factor  = bed_ext.size()(1) / 200.0;
		ExPolygon poly;
		float     offset_x = 1;
		w                  = int(factor * (texture.get_width() * 16) / texture.get_height());
		h                  = PARTPLATE_PLATE_NAME_FIX_HEIGHT_SIZE;
		Vec2d p            = bed_ext[3] + Vec2d(0, PARTPLATE_PLATENAME_OFFSET_Y + h * texture.m_original_height / texture.get_height());
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w - offset_x), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w - offset_x), scale_(p(1))});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x), scale_(p(1))});

		auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
        gl_model.reset();
        if (!gl_model.init_model_from_poly(triangles, GROUND_Z))
			BOOST_LOG_TRIVIAL(error) << "Unable to generate geometry buffers for icons\n";
	}
}

void PartPlate::calc_vertex_for_plate_name_edit_icon(GLTexture *texture, int index, GLModel &gl_model)
{
    auto    bed_ext = get_extents(m_partplate_list->m_shape);
	auto    factor  = bed_ext.size()(1) / 200.0;
	wxCoord w, h;
	h = int(factor * 16);
	ExPolygon poly;
	Vec2d     p        = bed_ext[3];
	float     offset_x = 1;
	h = PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE;
	p += Vec2d(0, PARTPLATE_PLATENAME_OFFSET_Y + h);
    std::vector<Vec2f> triangles;
	if (texture && texture->get_width() > 0 && texture->get_height()) {
		w    = int(factor * (texture->get_original_width() * 16) / texture->get_height()) + 1;

        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w + PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w + PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE), scale_(p(1))});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + w), scale_(p(1))});

		triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
	} else {

        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x + PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE), scale_(p(1) - h)});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x + PARTPLATE_EDIT_PLATE_NAME_ICON_SIZE), scale_(p(1))});
        poly.contour.append({scale_(p(0) + PARTPLATE_NAME_EDIT_ICON_GAP_LEFT + offset_x), scale_(p(1))});

		triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    }
    gl_model.reset();
    if (!gl_model.init_model_from_poly(triangles, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to generate geometry buffers for icons\n";
}

bool PartPlate::calc_bed_3d_boundingbox(BoundingBoxf3 &box_in_plate_origin) {
    if (m_partplate_list && m_partplate_list->m_bed3d && !m_partplate_list->m_bed3d->get_model_filename().empty()) {
        auto cur_bed = m_partplate_list->m_bed3d;
        auto cur_box = cur_bed->get_cur_bed_model_box();
        if (cur_box.size().x() > 1.0f) {
            Vec3d min_ = cur_box.min - m_origin;
            Vec3d max_ = cur_box.max - m_origin;
            cur_box.reset();
            cur_box.merge(min_);
            cur_box.merge(max_);
            box_in_plate_origin = cur_box;
            return true;
        }
    }
	return false;
}

void PartPlate::render_logo_texture(GLTexture &logo_texture, GLModel &logo_buffer, bool bottom)
{
	//check valid
	if (logo_texture.unsent_compressed_data_available()) {
		// sends to gpu the already available compressed levels of the main texture
		logo_texture.send_compressed_data_to_gpu();
	}

	if (logo_buffer.is_initialized()) {
			if (bottom)
				glsafe(::glFrontFace(GL_CW));

			// show the temporary texture while no compressed data is available
            logo_texture.set_wrap_mode_u(GLTexture::ESamplerWrapMode::Clamp);
            logo_texture.set_wrap_mode_v(GLTexture::ESamplerWrapMode::Clamp);
            logo_texture.bind(0);
            logo_buffer.render_geometry();
            logo_texture.unbind();

			if (bottom)
				glsafe(::glFrontFace(GL_CCW));
	}
}

void PartPlate::render_logo(bool bottom, bool render_cali)
{
	// render printer custom texture logo
    auto real_gcode = wxGetApp().plater()->only_gcode_mode();
	if (m_partplate_list->m_logo_texture_filename.empty()) {
		m_partplate_list->m_logo_texture.reset();
    } else {
        if (m_partplate_list->m_logo_texture.get_id() == 0 || m_partplate_list->m_logo_texture.get_source() != m_partplate_list->m_logo_texture_filename) {
            m_partplate_list->m_logo_texture.reset();

            if (boost::algorithm::iends_with(m_partplate_list->m_logo_texture_filename, ".svg")) {
                // starts generating the main texture, compression will run asynchronously
                GLint max_tex_size  = OpenGLManager::get_gl_info().get_max_tex_size();
                GLint logo_tex_size = (max_tex_size < 2048) ? max_tex_size : 2048;
                if (!m_partplate_list->m_logo_texture.load_from_svg_file(m_partplate_list->m_logo_texture_filename, true, false, false, logo_tex_size)) {
                    BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % m_partplate_list->m_logo_texture_filename;
                    return;
                }
            } else if (boost::algorithm::iends_with(m_partplate_list->m_logo_texture_filename, ".png")) {
                // Upload uncompressed RGBA immediately.
                // MultiThreaded DXT used to allocate an empty compressed texture and fill it
                // asynchronously; the temporary preview path (see 3DBed) was removed, so large /
                // fully-opaque custom bed PNGs often stayed black until compress+upload finished
                // (and without request_extra_frame they could stay black forever when idle).
                if (!m_partplate_list->m_logo_texture.load_from_file(m_partplate_list->m_logo_texture_filename, true, GLTexture::None, true)) {
                    BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % m_partplate_list->m_logo_texture_filename;
                    return;
                }
            } else {
                BOOST_LOG_TRIVIAL(warning)
                                            << boost::format("can not load logo texture from %1%, unsupported format") % m_partplate_list->m_logo_texture_filename;
                return;
            }
        } else if (m_partplate_list->m_logo_texture.unsent_compressed_data_available()) {
            // sends to gpu the already available compressed levels of the main texture
            m_partplate_list->m_logo_texture.send_compressed_data_to_gpu();

            // the temporary texture is not needed anymore, reset it
            // if (temp_texture->get_id() != 0)
            //    temp_texture->reset();

            // canvas.request_extra_frame();
        }
        BoundingBoxf3 box_in_plate_origin;
        if (calc_bed_3d_boundingbox(box_in_plate_origin)) {
            if ((m_cur_bed_boundingbox.center() - box_in_plate_origin.center()).norm() > 1.0f) {
				set_logo_box_by_bed(box_in_plate_origin);
			}
        }
        if (m_logo_triangles.is_initialized() && !real_gcode) {
			render_logo_texture(m_partplate_list->m_logo_texture, m_logo_triangles, bottom);
		}
        if (!m_partplate_list->render_bedtype_logo) {
			return;
		}
    }

    if (!wxGetApp().plater()->is_printer_configed_by_BBL()) { // for Third party printer
        return;
    }

	m_partplate_list->load_bedtype_textures();
	m_partplate_list->load_cali_textures();
    m_partplate_list->load_extruder_only_area_textures();
	// btDefault should be skipped
	auto curr_bed_type = get_bed_type();
	if (curr_bed_type == btDefault) {
        DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
        if (proj_cfg.has(std::string("curr_bed_type")))
            curr_bed_type = proj_cfg.opt_enum<BedType>(std::string("curr_bed_type"));
	}
	int bed_type_idx = (int)curr_bed_type;
    auto is_single_extruder = wxGetApp().preset_bundle->get_printer_extruder_count() == 1;
    if (!is_single_extruder) {
        if (m_partplate_list->m_allow_bed_type_in_double_nozzle.find(bed_type_idx) == m_partplate_list->m_allow_bed_type_in_double_nozzle.end()) {
            bed_type_idx = 0;
        }
    }
	// render bed textures
    if (!real_gcode) {
        for (auto &part : m_partplate_list->bed_texture_info[bed_type_idx].parts) {
            if (part.texture) {
                if (part.buffer && part.buffer->is_initialized()
                    //&& part.vbo_id != 0
                ) {
                    if (part.offset.x() != m_origin.x() || part.offset.y() != m_origin.y()) {
                        part.offset = Vec2d(m_origin.x(), m_origin.y());
                        // part.update_buffer();
                    }
                    render_logo_texture(*(part.texture), *(part.buffer), bottom);
                }
            }
        }
	}


	// render cali texture
	if (render_cali) {
		for (auto& part : m_partplate_list->cali_texture_info.parts) {
			if (part.texture) {
                if (part.buffer && part.buffer->is_initialized()) {
					if (part.offset.x() != m_origin.x() || part.offset.y() != m_origin.y()) {
						part.offset = Vec2d(m_origin.x(), m_origin.y());
						//part.update_buffer();
					}
					render_logo_texture(*(part.texture),
						*(part.buffer),
						bottom);
				}
			}
		}
	}

	//render extruder_only_area_info
    bool is_zh        = wxGetApp().app_config->get("language") == "zh_CN";
    int  language_idx = (int) (is_zh ? ExtruderOnlyAreaType::Chinese:ExtruderOnlyAreaType::Engilish);
    if (!is_single_extruder && !real_gcode) {
        for (auto &part : m_partplate_list->extruder_only_area_info[language_idx].parts) {
            if (part.texture) {
                if (part.buffer && part.buffer->is_initialized()) {
                    if (part.offset.x() != m_origin.x() || part.offset.y() != m_origin.y()) {
                        part.offset = Vec2d(m_origin.x(), m_origin.y());
                    }
                    render_logo_texture(*(part.texture), *(part.buffer), bottom);
                }
            }
        }
	}
}

void PartPlate::render_height_limit(PartPlate::HeightLimitMode mode)
{
	const bool relevant_for_print_mode = m_print && should_show_height_limit_lines(*m_print);
	if (relevant_for_print_mode && mode != HEIGHT_LIMIT_NONE)
	{
		// draw lower limit
		const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
		p_ogl_manager->set_line_width(3.0f * m_scale_factor);
        m_height_limit_common.set_color(HEIGHT_LIMIT_BOTTOM_COLOR);
        m_height_limit_common.render_geometry();

		if ((mode == HEIGHT_LIMIT_BOTTOM) || (mode == HEIGHT_LIMIT_BOTH)) {
			p_ogl_manager->set_line_width(3.0f * m_scale_factor);
            m_height_limit_bottom.set_color(HEIGHT_LIMIT_BOTTOM_COLOR);
            m_height_limit_bottom.render_geometry();
        }
		// draw upper limit
		if ((mode == HEIGHT_LIMIT_TOP) || (mode == HEIGHT_LIMIT_BOTH)){
			p_ogl_manager->set_line_width(3.0f * m_scale_factor);
            m_height_limit_top.set_color(HEIGHT_LIMIT_TOP_COLOR);
            m_height_limit_top.render_geometry();
		}
	}
}


void PartPlate::render_icon_texture(GLModel &icon, GLTexture &texture)
{
    GLuint tex_id = (GLuint) texture.get_id();
    glsafe(::glActiveTexture(GL_TEXTURE0 + 0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, tex_id));
    icon.render_geometry();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
}

void PartPlate::show_tooltip(const std::string tooltip)
{
    const auto scale = m_plater->get_current_canvas3D()->get_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6 * scale, 3 * scale});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, {3 * scale});
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImGuiWrapper::COL_WINDOW_BACKGROUND);
    ImGui::PushStyleColor(ImGuiCol_Border, {0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 1.00f, 1.00f, 1.00f));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(tooltip.c_str());
    ImGui::EndTooltip();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
}

void PartPlate::render_plate_name_texture()
{
     if (m_name_change) {
         m_name_change = false;
         generate_plate_name_texture();
    }
    if (m_name_texture.get_id() == 0)
		generate_plate_name_texture();
    if (!m_plate_name_icon.is_initialized()) {
		return;
	}
    glsafe(::glActiveTexture(GL_TEXTURE0 + 0));
    GLuint tex_id = (GLuint) m_name_texture.get_id();
    glsafe(::glBindTexture(GL_TEXTURE_2D, tex_id));
    m_plate_name_icon.render_geometry();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
}

void PartPlate::render_icons(bool bottom, bool only_body, int hover_id, bool render_name_edit_icon)
{
    if (!only_body) {
        // The delete button is disabled when only one plate is left: at least one plate must remain.
        const bool del_disabled = m_partplate_list->get_plate_count() <= 1;
        if (del_disabled) {
            render_icon_texture(m_partplate_list->m_del_icon, m_partplate_list->m_del_ban_texture);
            if (hover_id == 1)
                show_tooltip(_u8L("At least one plate is required"));
        }
        else if (hover_id == 1) {
            render_icon_texture(m_partplate_list->m_del_icon, m_partplate_list->m_del_hovered_texture);
            show_tooltip(_u8L("Remove current plate"));
        }
        else
            render_icon_texture(m_partplate_list->m_del_icon, m_partplate_list->m_del_texture);

        if (hover_id == 2){
            render_icon_texture(m_partplate_list->m_orient_icon, m_partplate_list->m_orient_hovered_texture);
            show_tooltip(_u8L("Auto orient objects on current plate"));
        }
        else
            render_icon_texture(m_partplate_list->m_orient_icon, m_partplate_list->m_orient_texture);

        if (hover_id == 3){
            render_icon_texture(m_partplate_list->m_arrange_icon, m_partplate_list->m_arrange_hovered_texture);
            show_tooltip(_u8L("Arrange objects on current plate"));
        }
        else
            render_icon_texture(m_partplate_list->m_arrange_icon, m_partplate_list->m_arrange_texture);

        if (hover_id == 4) {
            if (this->is_locked()) {
                render_icon_texture(m_partplate_list->m_lock_icon, m_partplate_list->m_locked_hovered_texture);
                show_tooltip(_u8L("Unlock current plate"));
            } else {
                render_icon_texture(m_partplate_list->m_lock_icon, m_partplate_list->m_lockopen_hovered_texture);
                show_tooltip(_u8L("Lock current plate"));
            }
        } else {
            if (this->is_locked())
                render_icon_texture(m_partplate_list->m_lock_icon, m_partplate_list->m_locked_texture);
            else
                render_icon_texture(m_partplate_list->m_lock_icon, m_partplate_list->m_lockopen_texture);
        }

		int extruder_count = wxGetApp().preset_bundle->get_printer_extruder_count();
        bool has_multiple_nozzle = false;
        {
            auto nozzle_count_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
            if (nozzle_count_opt)
                has_multiple_nozzle = std::any_of(nozzle_count_opt->values.begin(), nozzle_count_opt->values.end(), [](int i) { return i > 1; });
        }
        if (extruder_count == 2 || has_multiple_nozzle) {
            const auto full_config = wxGetApp().preset_bundle->full_config();
            if (should_skip_filament_grouping(full_config)) {
                m_partplate_list->m_plate_filament_map_icon.set_visible(false);
            } else {
                if (hover_id == PLATE_FILAMENT_MAP_ID){
                    render_icon_texture(m_partplate_list->m_plate_filament_map_icon, m_partplate_list->m_plate_set_filament_map_hovered_texture);
                    show_tooltip(_u8L("Edit filament grouping"));
                }
                else
                    render_icon_texture(m_partplate_list->m_plate_filament_map_icon, m_partplate_list->m_plate_set_filament_map_texture);

                m_partplate_list->m_plate_filament_map_icon.set_visible(true);
            }
        } else {
            m_partplate_list->m_plate_filament_map_icon.set_visible(false);
        }

        if (render_name_edit_icon) {
            if (hover_id == PLATE_NAME_ID) {
                render_icon_texture(m_plate_name_edit_icon, m_partplate_list->m_plate_name_edit_hovered_texture);
                show_tooltip(_u8L("Edit current plate name"));
            }
            else
                render_icon_texture(m_plate_name_edit_icon, m_partplate_list->m_plate_name_edit_texture);
        }

        if (m_partplate_list->render_plate_settings) {
            bool has_plate_settings = get_bed_type() != BedType::btDefault || get_print_seq() != PrintSequence::ByDefault || !get_first_layer_print_sequence().empty() ||
                                      !get_other_layers_print_sequence().empty() || has_spiral_mode_config();
            if (hover_id == 5) {
                if (!has_plate_settings)
                    render_icon_texture(m_partplate_list->m_plate_settings_icon, m_partplate_list->m_plate_settings_hovered_texture);
                else
                    render_icon_texture(m_partplate_list->m_plate_settings_icon, m_partplate_list->m_plate_settings_changed_hovered_texture);
                show_tooltip(_u8L("Customize current plate"));
            } else {
                if (!has_plate_settings)
                    render_icon_texture(m_partplate_list->m_plate_settings_icon, m_partplate_list->m_plate_settings_texture);
                else
                    render_icon_texture(m_partplate_list->m_plate_settings_icon, m_partplate_list->m_plate_settings_changed_texture);
            }
            m_partplate_list->m_plate_settings_icon.set_visible(true);
        }
        else {
            m_partplate_list->m_plate_settings_icon.set_visible(false);
        }
    }
    if (render_name_edit_icon) {
        render_plate_name_texture();
    }
}

void PartPlate::render_plate_name_icon_and_texture(bool only_body, int hover_id)
{
    if (!only_body) {
        if (hover_id == PLATE_NAME_ID)
            render_icon_texture(m_plate_name_edit_icon, m_partplate_list->m_plate_name_edit_hovered_texture);
        else
            render_icon_texture(m_plate_name_edit_icon, m_partplate_list->m_plate_name_edit_texture);
    }
    render_plate_name_texture();
}

void PartPlate::render_numbers(bool bottom)
{
    if (m_plate_index >=0 && m_plate_index < MAX_PLATE_COUNT) {
		render_icon_texture(m_partplate_list->m_plate_idx_icon, m_partplate_list->m_idx_textures[m_plate_index]);
    }
}

void PartPlate::render_label(GLCanvas3D& canvas) const {
	std::string label = (boost::format("Plate %1%") % (m_plate_index + 1)).str();
	const Camera& camera = wxGetApp().plater()->get_camera();
	Transform3d world_to_eye = camera.get_view_matrix();
	Transform3d world_to_screen = camera.get_projection_matrix() * world_to_eye;
	const std::array<int, 4>& viewport = camera.get_viewport();

	BoundingBoxf3* bounding_box = const_cast<BoundingBoxf3*>(&m_bounding_box);
	Vec3d screen_box_center = world_to_screen * bounding_box->min;

	float x = 0.0f;
	float y = 0.0f;
	if (camera.get_type() == Camera::EType::Perspective) {
		x = (0.5f + 0.001f * 0.5f * (float)screen_box_center(0)) * viewport[2];
		y = (0.5f - 0.001f * 0.5f * (float)screen_box_center(1)) * viewport[3];
	}
	else {
		x = (0.5f + 0.5f * (float)screen_box_center(0)) * viewport[2];
		y = (0.5f - 0.5f * (float)screen_box_center(1)) * viewport[3];
	}

	ImGuiWrapper& imgui = *wxGetApp().imgui();
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.75f, 0.75f, 0.75f, 1.0f));
	imgui.set_next_window_pos(x, y, ImGuiCond_Always, 0.5f, 0.5f);
	imgui.begin(label, ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
	ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
	float win_w = ImGui::GetWindowWidth();
	float label_len = imgui.calc_text_size(label).x;
	ImGui::SetCursorPosX(0.5f * (win_w - label_len));
	ImGui::AlignTextToFramePadding();
	imgui.text(label);

	// force re-render while the windows gets to its final size (it takes several frames)
	if (ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
		canvas.request_extra_frame();

	imgui.end();
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(2);

}

void PartPlate::render_grabber(const float* render_color, bool use_lighting) const
{
	BoundingBoxf3* bounding_box = const_cast<BoundingBoxf3*>(&m_bounding_box);
	const Vec3d& center = m_grabber_box.center();

	if (use_lighting)
		glsafe(::glEnable(GL_LIGHTING));
	glsafe(::glColor4fv(render_color));
	glsafe(::glPushMatrix());

	glsafe(::glTranslated(center(0), center(1), center(2)));

	Vec3d angles(Vec3d::Zero());
	glsafe(::glRotated(Geometry::rad2deg(angles(2)), 0.0, 0.0, 1.0));
	glsafe(::glRotated(Geometry::rad2deg(angles(1)), 0.0, 1.0, 0.0));
	glsafe(::glRotated(Geometry::rad2deg(angles(0)), 1.0, 0.0, 0.0));

	float half_x = bounding_box->size().x() * GRABBER_X_FACTOR;
	float half_y = bounding_box->size().y() * GRABBER_Y_FACTOR;
	float half_z = GRABBER_Z_VALUE;
	// face min x
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef(-(GLfloat)half_x, 0, 0.0f));
	glsafe(::glRotatef(-90.0f, 0.0f, 1.0f, 0.0f));
	render_face(half_z, half_y);
	glsafe(::glPopMatrix());

	// face max x
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef((GLfloat)half_x, 0, 0.0f));
	glsafe(::glRotatef(90.0f, 0.0f, 1.0f, 0.0f));
	render_face(half_z, half_y);
	glsafe(::glPopMatrix());

	// face min y
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef(0.0f, -(GLfloat)half_y, 0.0f));
	glsafe(::glRotatef(90.0f, 1.0f, 0.0f, 0.0f));
	render_face(half_x, half_z);
	glsafe(::glPopMatrix());

	// face max y
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef(0.0f, (GLfloat)half_y, 0.0f));
	glsafe(::glRotatef(-90.0f, 1.0f, 0.0f, 0.0f));
	render_face(half_x, half_z);
	glsafe(::glPopMatrix());

	// face min z
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef(0.0f, 0.0f, -(GLfloat)half_z));
	glsafe(::glRotatef(180.0f, 1.0f, 0.0f, 0.0f));
	render_face(half_x, half_y);
	glsafe(::glPopMatrix());

	// face max z
	glsafe(::glPushMatrix());
	glsafe(::glTranslatef(0.0f, 0.0f, (GLfloat)half_z));
	render_face(half_x, half_y);
	glsafe(::glPopMatrix());

	glsafe(::glPopMatrix());

	if (use_lighting)
		glsafe(::glDisable(GL_LIGHTING));
}

void PartPlate::render_face(float x_size, float y_size) const
{
	::glBegin(GL_TRIANGLES);
	::glNormal3f(0.0f, 0.0f, 1.0f);
	::glVertex3f(-(GLfloat)x_size, -(GLfloat)y_size, 0.0f);
	::glVertex3f((GLfloat)x_size, -(GLfloat)y_size, 0.0f);
	::glVertex3f((GLfloat)x_size, (GLfloat)y_size, 0.0f);
	::glVertex3f((GLfloat)x_size, (GLfloat)y_size, 0.0f);
	::glVertex3f(-(GLfloat)x_size, (GLfloat)y_size, 0.0f);
	::glVertex3f(-(GLfloat)x_size, -(GLfloat)y_size, 0.0f);
	glsafe(::glEnd());
}

void PartPlate::render_arrows(const float* render_color, bool use_lighting) const
{
#if 0
	if (m_quadric == nullptr)
		return;
	double radius = m_grabber_box.size().y() * 0.5f;
	double height = radius * 2.0f;
	double position = m_grabber_box.size().x() * 0.8f;
	if (use_lighting)
		glsafe(::glEnable(GL_LIGHTING));

	glsafe(::glColor4fv(render_color));
	glsafe(::glPushMatrix());
	glsafe(::glTranslated(m_grabber_box.center().x(), m_grabber_box.center().y(), m_grabber_box.center().z()));
	glsafe(::glRotated(90.0, 0.0, 1.0, 0.0));
	glsafe(::glTranslated(0.0, 0.0, position));

	::gluQuadricOrientation(m_quadric, GLU_OUTSIDE);
	::gluCylinder(m_quadric, 0.9 * radius, 0.0, height, 36, 1);
	::gluQuadricOrientation(m_quadric, GLU_INSIDE);
	::gluDisk(m_quadric, 0.0, 0.9 * radius, 36, 1);
	glsafe(::glPopMatrix());

	glsafe(::glPushMatrix());
	glsafe(::glTranslated(m_grabber_box.center().x(), m_grabber_box.center().y(), m_grabber_box.center().z()));
	glsafe(::glRotated(-90.0, 0.0, 1.0, 0.0));
	glsafe(::glTranslated(0.0, 0.0, position));
	::gluQuadricOrientation(m_quadric, GLU_OUTSIDE);
	::gluCylinder(m_quadric, 0.9 * radius, 0.0, height, 36, 1);
	::gluQuadricOrientation(m_quadric, GLU_INSIDE);
	::gluDisk(m_quadric, 0.0, 0.9 * radius, 36, 1);
	glsafe(::glPopMatrix());

	if (use_lighting)
		glsafe(::glDisable(GL_LIGHTING));
#endif
}

void PartPlate::render_left_arrow(const float* render_color, bool use_lighting) const
{
#if 0
	if (m_quadric == nullptr)
		return;
	double radius = m_grabber_box.size().y() * 0.5f;
	double height = radius * 2.0f;
	double position = m_grabber_box.size().x() * 0.8f;
	if (use_lighting)
		glsafe(::glEnable(GL_LIGHTING));

	glsafe(::glColor4fv(render_color));

	glsafe(::glPushMatrix());
	glsafe(::glTranslated(m_grabber_box.center().x(), m_grabber_box.center().y(), m_grabber_box.center().z()));
	glsafe(::glRotated(-90.0, 0.0, 1.0, 0.0));
	glsafe(::glTranslated(0.0, 0.0, position));
	::gluQuadricOrientation(m_quadric, GLU_OUTSIDE);
	::gluCylinder(m_quadric, 0.9 * radius, 0.0, height, 36, 1);
	::gluQuadricOrientation(m_quadric, GLU_INSIDE);
	::gluDisk(m_quadric, 0.0, 0.9 * radius, 36, 1);
	glsafe(::glPopMatrix());

	if (use_lighting)
		glsafe(::glDisable(GL_LIGHTING));
#endif
}
void PartPlate::render_right_arrow(const float* render_color, bool use_lighting) const
{
#if 0
	if (m_quadric == nullptr)
		return;
	double radius = m_grabber_box.size().y() * 0.5f;
	double height = radius * 2.0f;
	double position = m_grabber_box.size().x() * 0.8f;
	if (use_lighting)
		glsafe(::glEnable(GL_LIGHTING));

	glsafe(::glColor4fv(render_color));
	glsafe(::glPushMatrix());
	glsafe(::glTranslated(m_grabber_box.center().x(), m_grabber_box.center().y(), m_grabber_box.center().z()));
	glsafe(::glRotated(90.0, 0.0, 1.0, 0.0));
	glsafe(::glTranslated(0.0, 0.0, position));
	::gluQuadricOrientation(m_quadric, GLU_OUTSIDE);
	::gluCylinder(m_quadric, 0.9 * radius, 0.0, height, 36, 1);
	::gluQuadricOrientation(m_quadric, GLU_INSIDE);
	::gluDisk(m_quadric, 0.0, 0.9 * radius, 36, 1);
	glsafe(::glPopMatrix());

	if (use_lighting)
		glsafe(::glDisable(GL_LIGHTING));
#endif
}

void PartPlate::on_render_for_picking() {
	//glsafe(::glDisable(GL_DEPTH_TEST));
    const Camera &camera   = wxGetApp().plater()->get_picking_camera();
    auto          view_mat = camera.get_view_matrix();
    auto          proj_mat = camera.get_projection_matrix();

    const auto& shader = wxGetApp().get_shader("flat");
    wxGetApp().bind_shader(shader);
    auto cur_model_mat = m_partplate_list->m_plate_trans[m_plate_index];
    if (m_partplate_list->get_curr_plate_index() != m_plate_index) {
        cur_model_mat.set_offset(cur_model_mat.get_offset() + Vec3d(get_right_icon_offset_bed(1), 0, 0));
        shader->set_uniform("view_model_matrix", view_mat * cur_model_mat.get_matrix());
    } else {
        shader->set_uniform("view_model_matrix", view_mat * cur_model_mat.get_matrix());
    }
    shader->set_uniform("projection_matrix", proj_mat);

    std::vector<GLModel *> gl_models = {&m_partplate_list->m_triangles, &m_partplate_list->m_del_icon, &m_partplate_list->m_orient_icon, &m_partplate_list->m_arrange_icon,
                                        &m_partplate_list->m_lock_icon, &m_partplate_list->m_plate_settings_icon,
                                        &m_partplate_list->m_plate_filament_map_icon,//some case not show
                                        &m_plate_name_edit_icon};
    for (size_t i = 0; i < gl_models.size(); i++) {
        if (!gl_models[i]->get_visible()) {
            continue;
        }
        if (!camera.getFrustum().intersects(gl_models[i]->get_bounding_box().transformed(cur_model_mat.get_matrix()))) {
            continue;
        }
        int hover_id                  =  i;
        std::array<float, 4> color    = picking_color_component(hover_id);
        gl_models[i]->set_color(-1, color);
        gl_models[i]->render_geometry();
	}
    wxGetApp().unbind_shader();
}

std::array<float, 4> PartPlate::picking_color_component(int idx) const
{
	static const float INV_255 = 1.0f / 255.0f;
	unsigned int id = PLATE_BASE_ID - this->m_plate_index * GRABBER_COUNT - idx;
	return std::array<float, 4> {
		float((id >> 0) & 0xff)* INV_255, // red
			float((id >> 8) & 0xff)* INV_255, // greeen
			float((id >> 16) & 0xff)* INV_255, // blue
			float(picking_checksum_alpha_channel(id & 0xff, (id >> 8) & 0xff, (id >> 16) & 0xff))* INV_255
	};
}

void PartPlate::release_opengl_resource()
{
}

std::vector<int> PartPlate::get_extruders(bool conside_custom_gcode) const
{
	std::vector<int> plate_extruders;
    if (check_objects_empty_and_gcode3mf(plate_extruders)) {
        return plate_extruders;
    }
	// if 3mf file
	const DynamicPrintConfig& glb_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
	int glb_support_intf_extr = glb_config.opt_int("support_interface_filament");
	int glb_support_extr = glb_config.opt_int("support_filament");
	bool glb_support = glb_config.opt_bool("enable_support");
	int glb_raft_layers = glb_config.opt_int("raft_layers");
	const GlobalFeatureFilaments global_features = GlobalFeatureFilaments::from_config(glb_config, wxGetApp().filaments_cnt());

	for (int obj_idx = 0; obj_idx < m_model->objects.size(); obj_idx++) {
		if (!contain_instance_totally(obj_idx, 0))
			continue;

		ModelObject* mo = m_model->objects[obj_idx];
		for (ModelVolume* mv : mo->volumes) {
			std::vector<int> volume_extruders = mv->get_extruders(global_features);
			plate_extruders.insert(plate_extruders.end(), volume_extruders.begin(), volume_extruders.end());
		}

		// layer range
        for (auto layer_range : mo->layer_config_ranges) {
            for (const char *key : {"extruder", "wall_filament", "sparse_infill_filament", "solid_infill_filament"}) {
                if (layer_range.second.has(key)) {
                    if (auto id = layer_range.second.option(key)->getInt(); id > 0)
                        plate_extruders.push_back(id);
                }
            }
		}

		// enable_support and raft_layers each fall back to the global value on their own. An object
		// that overrides raft_layers only must keep the global enable_support, otherwise its support
		// filament is dropped from the plate and the prime tower silently disappears. A raft alone
		// still consumes the support filament, so raft_layers > 0 counts as support as well.
		bool obj_support = glb_support;
		int obj_raft_layers = glb_raft_layers;
		const ConfigOption* obj_support_opt = mo->config.option("enable_support");
		const ConfigOption* obj_raft_opt    = mo->config.option("raft_layers");
		if (obj_support_opt != nullptr)
			obj_support = obj_support_opt->getBool();
		if (obj_raft_opt != nullptr)
			obj_raft_layers = obj_raft_opt->getInt();

		if (!obj_support && obj_raft_layers <= 0)
			continue;

		int obj_support_intf_extr = 0;
		const ConfigOption* support_intf_extr_opt = mo->config.option("support_interface_filament");
		if (support_intf_extr_opt != nullptr)
			obj_support_intf_extr = support_intf_extr_opt->getInt();
		if (obj_support_intf_extr != 0)
			plate_extruders.push_back(obj_support_intf_extr);
		else if (glb_support_intf_extr != 0)
			plate_extruders.push_back(glb_support_intf_extr);

		int obj_support_extr = 0;
		const ConfigOption* support_extr_opt = mo->config.option("support_filament");
		if (support_extr_opt != nullptr)
			obj_support_extr = support_extr_opt->getInt();
		if (obj_support_extr != 0)
			plate_extruders.push_back(obj_support_extr);
		else if (glb_support_extr != 0)
			plate_extruders.push_back(glb_support_extr);
	}

	if (conside_custom_gcode && CustomGCode::tool_changes_active(wxGetApp().preset_bundle->project_config)) {
		//BBS
        int nums_extruders = 0;
        if (const ConfigOptionStrings *color_option = dynamic_cast<const ConfigOptionStrings *>(wxGetApp().preset_bundle->project_config.option("filament_colour"))) {
            nums_extruders = color_option->values.size();
			if (m_model->plates_custom_gcodes.find(m_plate_index) != m_model->plates_custom_gcodes.end()) {
				for (auto item : m_model->plates_custom_gcodes.at(m_plate_index).gcodes) {
					if (item.type == CustomGCode::Type::ToolChange && item.extruder <= nums_extruders)
						plate_extruders.push_back(item.extruder);
				}
			}
		}
	}

	std::sort(plate_extruders.begin(), plate_extruders.end());
	auto it_end = std::unique(plate_extruders.begin(), plate_extruders.end());
	plate_extruders.resize(std::distance(plate_extruders.begin(), it_end));

	// Expand mixed filament slots to their physical components
	auto& project_config = wxGetApp().preset_bundle->project_config;
	auto* is_mixed_opt = project_config.option<ConfigOptionBools>("filament_is_mixed");
	auto* comp_strs_opt = project_config.option<ConfigOptionStrings>("filament_mixed_components");
	if (is_mixed_opt && comp_strs_opt && has_any_mixed_filament(is_mixed_opt->values)) {
		std::vector<unsigned int> ext_0based;
		for (int e : plate_extruders)
			if (e >= 1) ext_0based.push_back((unsigned int)(e - 1));
		auto expanded = expand_mixed_filaments(ext_0based, is_mixed_opt->values, comp_strs_opt->values);
		plate_extruders.clear();
		for (unsigned int e : expanded)
			plate_extruders.push_back((int)(e + 1));
	}

	return plate_extruders;
}

std::vector<int> PartPlate::get_extruders_under_cli(bool conside_custom_gcode, DynamicPrintConfig& full_config) const
{
    std::vector<int> plate_extruders;

    // if 3mf file
    int glb_support_intf_extr = full_config.opt_int("support_interface_filament");
    int  glb_support_extr       = full_config.opt_int("support_filament");
    bool glb_support = full_config.opt_bool("enable_support");
    int  glb_raft_layers = full_config.opt_int("raft_layers");
    const GlobalFeatureFilaments global_features = GlobalFeatureFilaments::from_full_config(full_config);

    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
    {
        int obj_id = it->first;
        int instance_id = it->second;

        if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
        {
            ModelObject* object = m_model->objects[obj_id];
            ModelInstance* instance = object->instances[instance_id];

            if (!instance->printable)
                continue;

            for (ModelVolume* mv : object->volumes) {
                std::vector<int> volume_extruders = mv->get_extruders(global_features);
                plate_extruders.insert(plate_extruders.end(), volume_extruders.begin(), volume_extruders.end());
            }

            // layer range
            for (auto layer_range : object->layer_config_ranges) {
                for (const char *key : {"extruder", "wall_filament", "sparse_infill_filament", "solid_infill_filament"}) {
                    if (layer_range.second.has(key)) {
                        if (auto id = layer_range.second.option(key)->getInt(); id > 0)
                            plate_extruders.push_back(id);
                    }
                }
            }

            // Same independent fallback as get_extruders(): an object overriding raft_layers only
            // must not lose the global enable_support, or its support filament never reaches the
            // plate. raft_layers > 0 keeps counting as support because a raft uses that filament.
            bool obj_support = glb_support;
            int  obj_raft_layers = glb_raft_layers;
            const ConfigOption* obj_support_opt = object->config.option("enable_support");
            const ConfigOption* obj_raft_opt    = object->config.option("raft_layers");
            if (obj_support_opt != nullptr)
                obj_support = obj_support_opt->getBool();
            if (obj_raft_opt != nullptr)
                obj_raft_layers = obj_raft_opt->getInt();

            if (!obj_support && obj_raft_layers <= 0)
                continue;

            int obj_support_intf_extr = 0;
            const ConfigOption* support_intf_extr_opt = object->config.option("support_interface_filament");
            if (support_intf_extr_opt != nullptr)
                obj_support_intf_extr = support_intf_extr_opt->getInt();
            if (obj_support_intf_extr != 0)
                plate_extruders.push_back(obj_support_intf_extr);
            else if (glb_support_intf_extr != 0)
                plate_extruders.push_back(glb_support_intf_extr);

            int obj_support_extr = 0;
            const ConfigOption* support_extr_opt = object->config.option("support_filament");
            if (support_extr_opt != nullptr)
                obj_support_extr = support_extr_opt->getInt();
            if (obj_support_extr != 0)
                plate_extruders.push_back(obj_support_extr);
            else if (glb_support_extr != 0)
                plate_extruders.push_back(glb_support_extr);
        }
    }

    if (conside_custom_gcode && CustomGCode::tool_changes_active(full_config)) {
        //BBS
        int nums_extruders = 0;
        if (const ConfigOptionStrings *color_option = dynamic_cast<const ConfigOptionStrings *>(full_config.option("filament_colour"))) {
            nums_extruders = color_option->values.size();
            if (m_model->plates_custom_gcodes.find(m_plate_index) != m_model->plates_custom_gcodes.end()) {
                for (auto item : m_model->plates_custom_gcodes.at(m_plate_index).gcodes) {
                    if (item.type == CustomGCode::Type::ToolChange && item.extruder <= nums_extruders)
                        plate_extruders.push_back(item.extruder);
                }
            }
        }
    }

    std::sort(plate_extruders.begin(), plate_extruders.end());
    auto it_end = std::unique(plate_extruders.begin(), plate_extruders.end());
    plate_extruders.resize(std::distance(plate_extruders.begin(), it_end));

    if (auto* is_mixed_opt = full_config.option<ConfigOptionBools>("filament_is_mixed")) {
        if (auto* comp_strs_opt = full_config.option<ConfigOptionStrings>("filament_mixed_components")) {
            if (has_any_mixed_filament(is_mixed_opt->values)) {
                std::vector<unsigned int> ext_0based;
                for (int e : plate_extruders)
                    if (e >= 1) ext_0based.push_back((unsigned int)(e - 1));
                auto expanded = expand_mixed_filaments(ext_0based, is_mixed_opt->values, comp_strs_opt->values);
                plate_extruders.clear();
                for (unsigned int e : expanded)
                    plate_extruders.push_back((int)(e + 1));
            }
        }
    }

    return plate_extruders;
}

bool PartPlate::check_objects_empty_and_gcode3mf(std::vector<int> &result) const
{
    if (m_model->objects.empty()) {//objects is empty
        if (wxGetApp().plater() && wxGetApp().plater()->is_gcode_3mf()) { // if gcode.3mf file
            for (int i = 0; i < slice_filaments_info.size(); i++) {
                result.push_back(slice_filaments_info[i].id + 1);
            }
        }
        return true;
    }
    return false;
}

std::vector<int> PartPlate::get_extruders_without_support(bool conside_custom_gcode) const
{
	std::vector<int> plate_extruders;
    if (check_objects_empty_and_gcode3mf(plate_extruders)) {
        return plate_extruders;
    }
	// if 3mf file
	const DynamicPrintConfig& glb_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
	const GlobalFeatureFilaments global_features = GlobalFeatureFilaments::from_config(glb_config, wxGetApp().filaments_cnt());

	for (int obj_idx = 0; obj_idx < m_model->objects.size(); obj_idx++) {
		if (!contain_instance_totally(obj_idx, 0))
			continue;

		ModelObject* mo = m_model->objects[obj_idx];
		for (ModelVolume* mv : mo->volumes) {
			std::vector<int> volume_extruders = mv->get_extruders(global_features);
			plate_extruders.insert(plate_extruders.end(), volume_extruders.begin(), volume_extruders.end());
		}
	}

	if (conside_custom_gcode && CustomGCode::tool_changes_active(wxGetApp().preset_bundle->project_config)) {
		//BBS
		int nums_extruders = 0;
		if (const ConfigOptionStrings* color_option = dynamic_cast<const ConfigOptionStrings*>(wxGetApp().preset_bundle->project_config.option("filament_colour"))) {
			nums_extruders = color_option->values.size();
			if (m_model->plates_custom_gcodes.find(m_plate_index) != m_model->plates_custom_gcodes.end()) {
				for (auto item : m_model->plates_custom_gcodes.at(m_plate_index).gcodes) {
					if (item.type == CustomGCode::Type::ToolChange && item.extruder <= nums_extruders)
						plate_extruders.push_back(item.extruder);
				}
			}
		}
	}

	std::sort(plate_extruders.begin(), plate_extruders.end());
	auto it_end = std::unique(plate_extruders.begin(), plate_extruders.end());
	plate_extruders.resize(std::distance(plate_extruders.begin(), it_end));

	auto& project_config = wxGetApp().preset_bundle->project_config;
	auto* is_mixed_opt = project_config.option<ConfigOptionBools>("filament_is_mixed");
	auto* comp_strs_opt = project_config.option<ConfigOptionStrings>("filament_mixed_components");
	if (is_mixed_opt && comp_strs_opt && has_any_mixed_filament(is_mixed_opt->values)) {
		std::vector<unsigned int> ext_0based;
		for (int e : plate_extruders)
			if (e >= 1) ext_0based.push_back((unsigned int)(e - 1));
		auto expanded = expand_mixed_filaments(ext_0based, is_mixed_opt->values, comp_strs_opt->values);
		plate_extruders.clear();
		for (unsigned int e : expanded)
			plate_extruders.push_back((int)(e + 1));
	}

	return plate_extruders;
}

/* -1 is invalid, return physical extruder idx*/

/* machine has 1 extruder*/
/* logical extruder: 0-unique*/
/* physical extruder: 0-unique*/

/* machine have 2 extruders*/
/* logical extruder: 0-left, 1-right*/
/* physical extruder: 0-right, 1-left*/
int PartPlate::get_physical_extruder_by_logical_extruder(const DynamicConfig& g_config, int logical_extruder) const
{
    const auto the_map = g_config.option<ConfigOptionInts>("physical_extruder_map");
    if (!the_map) {
        return -1;
    }

	if (logical_extruder < 0 || logical_extruder >= (int)the_map->values.size())
		return -1;
	return the_map->values[logical_extruder];
}

/* logical extruder: 0-default 1-left, 2-right in filament_map*/
int PartPlate::get_physical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const
{
	const std::vector<int>& filament_map = get_real_filament_maps(g_config);
	if (idx <= 0 || idx > (int)filament_map.size())
	{
		return -1;
	}

	const auto the_map = g_config.option<ConfigOptionInts>("physical_extruder_map");
	if (!the_map)
	{
		return -1;
	}

	int zero_base_logical_idx = filament_map[idx - 1] - 1;
	if (zero_base_logical_idx < 0 || zero_base_logical_idx >= (int)the_map->values.size())
		return -1;
	return the_map->values[zero_base_logical_idx];
}

int PartPlate::get_logical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const
{
    const std::vector<int>& filament_map = get_real_filament_maps(g_config);
    if (idx <= 0 || idx > (int)filament_map.size()) {
        return -1;
    }

    return filament_map[idx - 1] - 1;
}


std::vector<int> PartPlate::get_used_filaments()
{
	std::vector<int> used_filaments;
    if (check_objects_empty_and_gcode3mf(used_filaments)) {
        return used_filaments;
    }

	GCodeProcessorResult* result = get_slice_result();
	if (!result)
		return used_filaments;

	std::set<int> used_extruders_set;
	PrintEstimatedStatistics& ps = result->print_statistics;
	for (const auto& item : ps.total_volumes_per_extruder)
		used_extruders_set.emplace(item.first + 1);

	return std::vector(used_extruders_set.begin(), used_extruders_set.end());
}

bool PartPlate::check_filament_printable(const DynamicPrintConfig &config, wxString& error_message)
{
    error_message.clear();
    FilamentMapMode mode = this->get_real_filament_map_mode(config);

    std::vector<int> used_filaments = get_extruders(true);  // 1 base
    auto fil_preset_names = wxGetApp().preset_bundle->filament_presets;
    const PresetCollection& fil_collection = wxGetApp().preset_bundle->filaments;

    // Non-manual modes: only auto filament-map modes need an extra gate below.
    if (mode != fmmManual) {
        if (!is_auto_filament_map_mode(mode))
            return true;

        // Auto modes: each used filament must support at least one configured machine nozzle volume type.
        if (used_filaments.empty())
            return true;

        std::set<NozzleVolumeType> machine_volume_types;
        auto collect_machine_volume_types = [&](const ConfigOptionEnumsGeneric *opt) {
            if (!opt)
                return;
            for (int v : opt->values) {
                auto nvt = static_cast<NozzleVolumeType>(v);
                if (nvt != nvtHybrid && nvt >= nvtStandard && nvt < nvtCount)
                    machine_volume_types.insert(nvt);
            }
        };
        collect_machine_volume_types(config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type"));
        if (machine_volume_types.empty())
            collect_machine_volume_types(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type"));
        if (machine_volume_types.empty())
            return true;

        auto volume_names = ConfigOptionEnum<NozzleVolumeType>::get_enum_names();
        for (auto filament_idx : used_filaments) {
            int filament_id = filament_idx - 1;
            if (filament_id < 0 || filament_id >= (int)fil_preset_names.size())
                continue;

            auto fil_preset = wxGetApp().preset_bundle->filaments.find_preset(fil_preset_names[filament_id]);
            if (!fil_preset)
                continue;
            std::string fil_name = fil_preset->alias.empty() ? fil_preset->name : fil_preset->alias;

            std::vector<std::string>   filament_variants;
            if (fil_preset->config.has("filament_extruder_variant"))
                filament_variants = fil_preset->config.option<ConfigOptionStrings>("filament_extruder_variant")->values;
            else
                filament_variants = {"Direct Drive Standard"};

            bool compatible = false;
            for (NozzleVolumeType machine_nvt : machine_volume_types) {
                if (is_nozzle_printable_for_filament(machine_nvt, filament_variants, fil_collection.is_bbl_brand_filament(*fil_preset))) {
                    compatible = true;
                    break;
                }
            }
            if (compatible)
                continue;

            // Every configured machine nozzle is incompatible at this point, so list them all.
            wxString incompatible_nozzles;
            for (NozzleVolumeType machine_nvt : machine_volume_types) {
                if (machine_nvt >= (NozzleVolumeType) volume_names.size())
                    continue;
                if (!incompatible_nozzles.empty())
                    incompatible_nozzles += "/";
                incompatible_nozzles += _L(volume_names.at(machine_nvt));
            }
            error_message = wxString::Format(_L("The %s nozzle can not print %s."), incompatible_nozzles, from_u8(fil_name));
            return false;
        }

        return true;
    }

    auto filament_map = get_real_filament_maps(config);
    auto filament_volume_map = get_real_filament_volume_maps(config);
    auto hotend_as_extruder_opt = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    bool single_ext_multi_nozzle = hotend_as_extruder_opt && hotend_as_extruder_opt->value;

    for (auto filament_idx : used_filaments) {
        int              filament_id               = filament_idx - 1;
        if (filament_id < 0 || filament_id >= (int)fil_preset_names.size())
            continue;
        auto filament_printable_opt = config.option<ConfigOptionInts>("filament_printable");
        if (!filament_printable_opt || filament_id >= (int)filament_printable_opt->values.size())
            continue;
        int              filament_printable_status = filament_printable_opt->values.at(filament_id);
        if (filament_id >= (int)filament_map.size())
            continue;
        int              extruder_idx              = filament_map[filament_id] - 1;

        auto        fil_preset = wxGetApp().preset_bundle->filaments.find_preset(fil_preset_names[filament_id]);
        std::string fil_name   = fil_preset->alias.empty() ? fil_preset->name : fil_preset->alias;

        if (extruder_idx >= 0 && !(filament_printable_status >> extruder_idx & 1)) {
            std::string pp_pt         = wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
            int         pp_ext_id     = (extruder_idx == 0) ? DEPUTY_EXTRUDER_ID : MAIN_EXTRUDER_ID;
            wxString    extruder_name = _L(DevPrinterConfigUtil::get_toolhead_display_name(pp_pt, pp_ext_id, ToolHeadComponent::Nozzle, ToolHeadNameCase::LowerCase, true));
            error_message          = wxString::Format(_L("The %s nozzle can not print %s."), extruder_name, from_u8(fil_name));
            return false;
        }

        std::vector<std::string> filament_variants;
        if (fil_preset->config.has("filament_extruder_variant"))
            filament_variants = fil_preset->config.option<ConfigOptionStrings>("filament_extruder_variant")->values;
        else
            filament_variants = {"Direct Drive Standard"};

        auto extruder_variant_opt = config.option<ConfigOptionStrings>("printer_extruder_variant");
        if (!extruder_variant_opt || extruder_idx < 0 || extruder_idx >= (int)extruder_variant_opt->values.size())
            continue;

        std::string      extruder_variant = extruder_variant_opt->values.at(extruder_idx);
        NozzleVolumeType variant_name     = convert_to_nvt_type(extruder_variant);
        // In single-extruder multi-nozzle mode the filament carries its own nozzle selection, which
        // takes precedence over the extruder-level variant.
        if (single_ext_multi_nozzle && extruder_idx == 0 && filament_id < (int) filament_volume_map.size()) {
            const auto assigned = static_cast<NozzleVolumeType>(filament_volume_map[filament_id]);
            // Hybrid 只是混合喷嘴架的汇总值，不是这一槽指定的流量。
            if (assigned == nvtHybrid || assigned >= nvtCount)
                continue;
            variant_name = assigned;
        }

        if (!is_nozzle_printable_for_filament(variant_name, filament_variants, fil_collection.is_bbl_brand_filament(*fil_preset))) {
            auto             volume_names = ConfigOptionEnum<NozzleVolumeType>::get_enum_names();
            std::string      volume       = volume_names.at(variant_name);
            error_message                 = wxString::Format(_L("The %s nozzle can not print %s."), _L(volume), from_u8(fil_name));
            return false;
        }
    }
    return true;
}

bool PartPlate::all_used_filaments_have_groupable_nozzle() const
{
    const std::vector<int> used_filaments = get_extruders(true); // 1-based
    if (used_filaments.empty())
        return true;

    const PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return false;

    for (int filament_idx : used_filaments) {
        const int filament_id = filament_idx - 1;
        if (filament_id < 0 || !bundle->has_compatible_installed_nozzle(static_cast<size_t>(filament_id)))
            return false;
    }
    return true;
}

bool PartPlate::check_missing_tpu285_nozzle(const DynamicPrintConfig &config) const
{
    std::vector<int> used_filaments = get_extruders(true); // 1-based
    if (used_filaments.empty())
        return false;

    const PresetCollection &fil_collection = wxGetApp().preset_bundle->filaments;
    const auto             &fil_preset_names = wxGetApp().preset_bundle->filament_presets;

    auto is_tpu285_filament = [&](const Preset *fil_preset) -> bool {
        if (!fil_preset)
            return false;
        if (fil_preset->config.has("filament_extruder_variant")) {
            for (const auto &variant : fil_preset->config.option<ConfigOptionStrings>("filament_extruder_variant")->values) {
                if (convert_to_nvt_type(variant) == nvtTPU285)
                    return true;
            }
        }
        // Official 2.85mm TPU also stores the physical diameter; keep that as a fallback identity.
        if (fil_collection.is_bbl_brand_filament(*fil_preset)) {
            if (auto *diam = fil_preset->config.option<ConfigOptionFloats>("filament_diameter"); diam && !diam->values.empty()) {
                if (std::abs(diam->values.front() - 2.85) < 1e-3)
                    return true;
            }
        }
        return false;
    };

    bool uses_tpu285_filament = false;
    for (int filament_idx : used_filaments) {
        int filament_id = filament_idx - 1;
        if (filament_id < 0 || filament_id >= (int) fil_preset_names.size())
            continue;
        if (is_tpu285_filament(fil_collection.find_preset(fil_preset_names[filament_id]))) {
            uses_tpu285_filament = true;
            break;
        }
    }
    if (!uses_tpu285_filament)
        return false;

    auto add_volume_type = [](std::set<NozzleVolumeType> &types, NozzleVolumeType nvt) {
        if (nvt != nvtHybrid && nvt >= nvtStandard && nvt < nvtCount)
            types.insert(nvt);
    };

    std::set<NozzleVolumeType> configured_types;
    auto collect_from_opt = [&](const ConfigOptionEnumsGeneric *opt) {
        if (!opt)
            return;
        for (int v : opt->values)
            add_volume_type(configured_types, static_cast<NozzleVolumeType>(v));
    };
    collect_from_opt(config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type"));
    collect_from_opt(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type"));

    if (PresetBundle *bundle = wxGetApp().preset_bundle) {
        const NozzleInventory &nozzles = bundle->nozzle_inventory;
        for (int eid = 0; eid < nozzles.extruder_count(); ++eid)
            for (const NozzleSlot &slot : nozzles.slots(eid))
                if (!slot.empty())
                    add_volume_type(configured_types, slot.volume_type);
    }
    if (configured_types.count(nvtTPU285))
        return false;

    // Only offer "add TPU285 nozzle" when the printer preset can actually carry that type.
    auto contains_tpu285 = [](const ConfigOptionStrings *opt) {
        if (!opt)
            return false;
        for (const auto &variant : opt->values) {
            if (variant.find("TPU285") != std::string::npos)
                return true;
        }
        return false;
    };
    if (contains_tpu285(config.option<ConfigOptionStrings>("extruder_variant_list")) ||
        contains_tpu285(config.option<ConfigOptionStrings>("printer_extruder_variant")))
        return true;

    const int extruder_count = wxGetApp().preset_bundle->get_printer_extruder_count();
    for (int eid = 0; eid < extruder_count; ++eid) {
        if (get_extruder_supported_nozzle_volume_types(config, eid).count(nvtTPU285))
            return true;
    }
    return false;
}

bool PartPlate::check_tpu_printable_status(const DynamicPrintConfig & config, const std::vector<int> &tpu_filaments)
{
	// do not limit the num of tpu filament in slicing
	return true;
}

bool PartPlate::check_multi_filament_without_prime_tower(const DynamicPrintConfig &config)
{
    int  filament_used_count = get_used_filaments().size();
    if (filament_used_count == 0) { filament_used_count = get_extruders(true).size(); }
    auto prime_tower_enabled = config.option<ConfigOptionBool>("enable_prime_tower");
    auto by_object_plate        = m_config.option<ConfigOptionEnum<PrintSequence>>("print_sequence");
    bool is_by_object        = false;
    if (by_object_plate)
        is_by_object = by_object_plate->value == PrintSequence::ByObject;
    else
        is_by_object = config.option<ConfigOptionEnum<PrintSequence>>("print_sequence")->value == PrintSequence::ByObject;
    int object_count = get_obj_and_inst_set().size();
    is_by_object     = is_by_object && (object_count > 1);
    if ((!is_by_object) && (filament_used_count > 1) && prime_tower_enabled && (!(prime_tower_enabled->value))) { return false; }
    return true;
}

bool PartPlate::check_mixture_of_pla_and_petg(const DynamicPrintConfig &config)
{
    auto printer_model = wxGetApp().preset_bundle->printers.get_edited_preset().config.opt_string("printer_model");
	if (printer_model == "Bambu Lab X2D") {
		return true;
	}
    bool has_pla = false;
    bool has_petg = false;

    auto* is_support_opt = config.option<ConfigOptionBools>("filament_is_support");
    std::vector<int> used_filaments = get_extruders(true); // 1 base
    if (!used_filaments.empty()) {
        for (auto filament_idx : used_filaments) {
            int                 filament_id        = filament_idx - 1;
            // dedicated support filaments (e.g. Support for PLA/PETG) are derived from a base
            // filament_type and are not treated as a PLA/PETG mixture with the model filaments
            bool is_support_filament = is_support_opt && is_support_opt->get_at(filament_id);
            if (is_support_filament)
                continue;
            if (filament_id < config.option<ConfigOptionStrings>("filament_type")->values.size()) {
                std::string filament_type = config.option<ConfigOptionStrings>("filament_type")->values.at(filament_id);
                if (filament_type == "PLA")
                    has_pla = true;
                if (filament_type == "PETG")
                    has_petg = true;
            } else {
                BOOST_LOG_TRIVIAL(info) << "check error:array bound";
            }
        }
    }

    if (has_pla && has_petg)
        return false;

    return true;
}

bool PartPlate::check_brittle_filament(const DynamicPrintConfig &config) const
{
    const ConfigOptionStrings *filament_types = config.option<ConfigOptionStrings>("filament_type");
    if (filament_types == nullptr) return false;

    for (int filament_idx : get_extruders(true)) {
        int filament_id = filament_idx - 1;
        if (filament_id < 0 || filament_id >= (int) filament_types->values.size()) continue;

        const std::string &filament_type = filament_types->values.at(filament_id);
        if (filament_type == "PPS-CF" || filament_type == "PPA-CF") return true;
    }

    return false;
}

bool PartPlate::check_mixture_filament_compatible(const DynamicPrintConfig &config, std::string &error_msg)
{
    static std::unordered_map<std::string, std::unordered_set<std::string>> incompatible_filament_pairs;

    auto add_incompatibility = [&](std::string filament_type1, std::string filament_type2) {
        incompatible_filament_pairs[filament_type1].insert(filament_type2);
        incompatible_filament_pairs[filament_type2].insert(filament_type1);
    };

    if (incompatible_filament_pairs.empty()) { add_incompatibility("PVA", "PETG"); }

    std::vector<int>         used_filaments = get_extruders(true); // 1 based idx
    std::vector<std::string> filament_types;
    auto                     filament_type_opt = config.option<ConfigOptionStrings>("filament_type");
    for (auto filament : used_filaments) {
        int filament_idx = filament - 1;
        if (filament_idx >= 0 && filament_type_opt && filament_idx < filament_type_opt->values.size()) {
            filament_types.push_back(filament_type_opt->values[filament_idx]);
        } else {
            BOOST_LOG_TRIVIAL(info) << "todo:check this case" ;
        }
    };

    {
        std::unordered_set<std::string> seen;
        filament_types.erase(std::remove_if(filament_types.begin(), filament_types.end(), [&](const std::string &s) { return !seen.insert(s).second; }), filament_types.end());
    }

    std::vector<std::pair<std::string, std::string>> conflicts;

    for (size_t i = 0; i < filament_types.size(); i++) {
        auto it = incompatible_filament_pairs.find(filament_types[i]);
        if (it == incompatible_filament_pairs.end()) continue;
        for (size_t j = i + 1; j < filament_types.size(); ++j) {
            if (it->second.count(filament_types[j])) { conflicts.emplace_back(filament_types[i], filament_types[j]); }
        }
    }

    if (!conflicts.empty()) {
        // TODO: add the full text if has multi conflict
        auto conflict = conflicts.front();
        error_msg     = GUI::format(_L("Mixing %1% with %2% in printing is not recommended.\n"), conflict.first, conflict.second);
    }
    return conflicts.empty();
}

bool PartPlate::check_compatible_of_nozzle_and_filament(const DynamicPrintConfig &config, const std::vector<std::string> &filament_presets, std::string &error_msg)
{
    error_msg.clear();

    auto volume_type_opt = config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    if (volume_type_opt == nullptr || volume_type_opt->values.empty())
        return true;

    auto get_filament_alias = [](std::string preset_name) -> std::string {
        size_t      at_pos = preset_name.find('@');
        std::string alias  = preset_name.substr(0, at_pos);
        size_t      first  = alias.find_first_not_of(' ');
        if (first == std::string::npos) return "";
        size_t last = alias.find_last_not_of(' ');
        return alias.substr(first, last - first + 1);
    };

    auto filament_nozzle_diameter = [&config](size_t filament_idx) -> float {
        const auto *selected = config.option<ConfigOptionStrings>("filament_diameter_map");
        if (selected != nullptr && filament_idx < selected->values.size() &&
            !selected->values[filament_idx].empty() &&
            selected->values[filament_idx].find(';') == std::string::npos) {
            const double diameter = string_to_double_decimal_point(selected->values[filament_idx].c_str());
            if (diameter > 0.)
                return float(diameter);
        }
        const auto *opt = config.option<ConfigOptionFloatsNullable>("nozzle_diameter");
        if (opt == nullptr || opt->values.empty())
            return 0.f;
        return float(opt->get_at(filament_idx));
    };

    auto get_nozzle_msg = [](const float nozzle_diameter, const NozzleVolumeType volume_type) -> std::string {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << nozzle_diameter;
        std::string nozzle_msg = oss.str();
        ((nozzle_msg += "mm ") += _u8L(get_nozzle_volume_type_string(volume_type))) += _u8L(" nozzle");
        return nozzle_msg;
    };

    auto get_incompatible_filament_msg = [](const std::set<std::string> &incompatible_selected_filaments) -> std::string {
        std::string filament_str;
        size_t      idx = 0;
        for (const auto &filament : incompatible_selected_filaments) {
            if (idx > 0) filament_str += ',';
            filament_str += filament;
            ++idx;
        }
        return filament_str;
    };

    const std::vector<int> filament_map        = get_real_filament_maps(config);
    const std::vector<int> filament_volume_map = get_real_filament_volume_maps(config);
    std::map<std::pair<float, NozzleVolumeType>, std::set<std::string>> incompatible_selected_map;

    for (int used_filament : get_extruders(true)) {
        if (used_filament <= 0)
            continue;
        const size_t filament_idx = static_cast<size_t>(used_filament - 1);
        if (filament_idx >= filament_presets.size())
            continue;

        const float diameter = filament_nozzle_diameter(filament_idx);
        if (diameter <= 0.f)
            continue;

        NozzleVolumeType volume_type = nvtStandard;
        if (filament_idx < filament_volume_map.size())
            volume_type = static_cast<NozzleVolumeType>(filament_volume_map[filament_idx]);
        if (int(volume_type) < 0 || volume_type == nvtHybrid || volume_type >= nvtCount) {
            const int extruder_idx = (filament_idx < filament_map.size()) ? filament_map[filament_idx] - 1 : 0;
            if (extruder_idx >= 0 && extruder_idx < static_cast<int>(volume_type_opt->values.size()))
                volume_type = static_cast<NozzleVolumeType>(volume_type_opt->values[extruder_idx]);
            if (int(volume_type) < 0 || volume_type == nvtHybrid || volume_type >= nvtCount)
                continue;
        }

        const std::string alias = get_filament_alias(filament_presets[filament_idx]);
        if (alias.empty())
            continue;

        const std::vector<std::string> incompatible =
            Print::get_incompatible_filaments_by_nozzle(diameter, volume_type);
        if (std::find(incompatible.begin(), incompatible.end(), alias) != incompatible.end())
            incompatible_selected_map[{diameter, volume_type}].insert(alias);
    }

    if (incompatible_selected_map.empty()) return true;

    if (incompatible_selected_map.size() == 1) {
        auto             elem                  = incompatible_selected_map.begin();
        float            nozzle_diameter       = elem->first.first;
        NozzleVolumeType volume_type           = elem->first.second;
        auto             incompatible_selected = elem->second;
        error_msg = GUI::format(_L("It is not recommended to print the following filament(s) with %1%: %2%\n"), get_nozzle_msg(nozzle_diameter, volume_type),
                                get_incompatible_filament_msg(incompatible_selected));
    } else {
        std::string warning_msg = _u8L("It is not recommended to use the following nozzle and filament combinations:\n");
        for (auto &elem : incompatible_selected_map) {
            float            nozzle_diameter       = elem.first.first;
            NozzleVolumeType volume_type           = elem.first.second;
            auto             incompatible_selected = elem.second;
            warning_msg += GUI::format(_L("%1% with %2%\n"),get_nozzle_msg(nozzle_diameter, volume_type), get_incompatible_filament_msg(incompatible_selected));
        }
        error_msg = warning_msg;
    }
    return false;
}

bool PartPlate::check_flow_compatible_of_nozzle_and_filament(const DynamicPrintConfig &config, const std::vector<std::string> &filament_presets, std::string &error_msg)
{
    // TODO(shancang): Generic filament of XP printers
    auto diameters = config.option<ConfigOptionFloats>("nozzle_diameter")->values;
    if (diameters.size() < 2)
        return true;

    // Generic nozzle/filament flow compatibility check covering every machine topology:
    // single-extruder single-nozzle, single-extruder multi-nozzle (handle_hotend_as_extruder),
    // and multi-extruder multi-nozzle. The auto/manual split mirrors check_filament_printable().
    error_msg.clear();

    std::vector<int> used_filaments = get_extruders(true); // 1-based filament indices
    if (used_filaments.empty())
        return true;

    auto volume_names = ConfigOptionEnum<NozzleVolumeType>::get_enum_names();

    const PresetCollection &fil_collection = wxGetApp().preset_bundle->filaments;

    // Resolve a used filament (1-based) to its preset; nullptr when out of range.
    auto get_fil_preset = [&](int filament_idx) -> Preset * {
        int filament_id = filament_idx - 1;
        if (filament_id < 0 || filament_id >= (int) filament_presets.size())
            return nullptr;
        return wxGetApp().preset_bundle->filaments.find_preset(filament_presets[filament_id]);
    };

    // Nozzle variants a filament preset supports (with a sane fallback).
    auto get_filament_variants = [](const Preset *fil_preset) -> std::vector<std::string> {
        if (fil_preset && fil_preset->config.has("filament_extruder_variant"))
            return fil_preset->config.option<ConfigOptionStrings>("filament_extruder_variant")->values;
        return {"Direct Drive Standard"};
    };

    const FilamentMapMode mode = get_real_filament_map_mode(config);

    // Auto filament-map modes: the slicer/firmware picks which nozzle each filament runs on, so a
    // filament is compatible as long as ANY nozzle volume type installed on the machine can print it.
    if (mode != fmmManual) {
        if (!is_auto_filament_map_mode(mode))
            return true;

        std::set<NozzleVolumeType> machine_volume_types;
        auto collect = [&](const ConfigOptionEnumsGeneric *opt) {
            if (!opt)
                return;
            for (int v : opt->values) {
                auto nvt = static_cast<NozzleVolumeType>(v);
                if (nvt != nvtHybrid && nvt < nvtCount)
                    machine_volume_types.insert(nvt);
            }
        };
        collect(config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type"));
        if (machine_volume_types.empty())
            collect(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type"));
        if (machine_volume_types.empty())
            return true;

        for (int filament_idx : used_filaments) {
            Preset *fil_preset = get_fil_preset(filament_idx);
            if (!fil_preset)
                continue;

            const auto &variants          = get_filament_variants(fil_preset);
            const bool  variants_complete = fil_collection.is_bbl_brand_filament(*fil_preset);
            bool        compatible        = std::any_of(machine_volume_types.begin(), machine_volume_types.end(),
                [&](NozzleVolumeType machine_nvt) { return is_nozzle_printable_for_filament(machine_nvt, variants, variants_complete); });
            if (compatible)
                continue;

            wxString volume;
            for (NozzleVolumeType m : machine_volume_types) {
                if ((size_t) m >= volume_names.size())
                    continue;
                if (!volume.IsEmpty())
                    volume += "/";
                volume += _L(volume_names.at(m));
            }
            error_msg = GUI::format(_L("The %s nozzle can not print %s."), volume, fil_preset->alias.empty() ? fil_preset->name : fil_preset->alias);
            return false;
        }
        return true;
    }

    auto filament_volume_map = get_real_filament_volume_maps(config);
    for (int filament_idx : used_filaments) {
        int     filament_id = filament_idx - 1;
        Preset *fil_preset  = get_fil_preset(filament_idx);
        if (!fil_preset || filament_id >= (int) filament_volume_map.size())
            continue;
        NozzleVolumeType assigned = (NozzleVolumeType) filament_volume_map[filament_id];
        if (assigned == nvtHybrid || assigned >= nvtCount)
            continue; // no concrete nozzle request, nothing to validate
        const auto &variants  = get_filament_variants(fil_preset);
        bool        supported = is_nozzle_printable_for_filament(assigned, variants, fil_collection.is_bbl_brand_filament(*fil_preset));
        if (!supported) {
            std::string volume = ((size_t) assigned < volume_names.size()) ? volume_names.at(assigned) : std::string();
            error_msg          = GUI::format(_L("The %s nozzle can not print %s."), _L(volume), fil_preset->alias.empty() ? fil_preset->name : fil_preset->alias);
            return false;
        }
    }

    return true;
}

bool PartPlate::check_tpu_nozzle_has_multiple_filaments(const DynamicPrintConfig &config, std::string &error_msg)
{
    error_msg.clear();
    // Independent fixed nozzles may each carry a TPU filament; their capacity is checked during nozzle assignment.
    if (is_single_ext_multi_nozzle(config))
        return false;

    std::vector<NozzleVolumeType> tpu_nozzle_volume_type = {nvtTPUHighFlow, nvtTPU285};

    std::vector<int> used_filaments = get_extruders(true);  // 1 base

    std::unordered_map<NozzleVolumeType, int> nozzle_fils;
    if (!used_filaments.empty()) {
        for (auto filament_idx : used_filaments) {
            int filament_id = filament_idx - 1;
            std::vector<int> filament_map  = get_real_filament_maps(config);
            if (filament_id < 0 || filament_id >= (int)filament_map.size())
                continue;
            int              extruder_idx  = filament_map[filament_id] - 1;
            auto nozzle_volume_opt = config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
            if (extruder_idx < 0 || !nozzle_volume_opt || extruder_idx >= (int)nozzle_volume_opt->values.size())
                continue;

            NozzleVolumeType volume_type = (NozzleVolumeType) nozzle_volume_opt->values.at(extruder_idx);
            nozzle_fils[volume_type]++;
        }

        for (auto tpu_volume : tpu_nozzle_volume_type) {
            if (nozzle_fils[tpu_volume] > 1) {
                std::string volume_name = ConfigOptionEnum<NozzleVolumeType>::get_enum_names()[tpu_volume];
                error_msg = GUI::format(_L("The %s nozzle does not support automatic filament switching.\n"), volume_name) +
                            GUI::format(_L("Please change the nozzle type or reassign the filaments and try again."));
                return true;
            }
        }
    }
    return false;
}

bool PartPlate::check_high_temp_need_wrapping_detection(const DynamicPrintConfig &config, std::string &warning_text) const
{
    warning_text.clear();

    // 1、判断当前机型是否支持触碰裹头检测
    std::string printer_type = wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
    if (!DevPrinterConfigUtil::support_wrapping_detection(printer_type))
        return false;

    // 2. 检查是否开启了触碰裹头检测
    bool enable_wrapping_detection = false;
    if (config.has("enable_wrapping_detection"))
        enable_wrapping_detection = config.option<ConfigOptionBool>("enable_wrapping_detection")->value;

    if (enable_wrapping_detection)
        return false;

    // 3. 检查当前盘是否使用了高温料，并收集高温料名称
    std::vector<int> used_filaments = get_extruders(true); // 1 base
    if (used_filaments.empty())
        return false;

    std::set<std::string> high_temp_types;
    for (auto filament_idx : used_filaments) {
        int filament_id = filament_idx - 1;
        if (filament_id < config.option<ConfigOptionStrings>("filament_type")->values.size()) {
            std::string filament_type = config.option<ConfigOptionStrings>("filament_type")->values.at(filament_id);
            FilamentTempType temp_type = Print::get_filament_temp_type(filament_type);
            if (temp_type == FilamentTempType::HighTemp) {
                high_temp_types.insert(filament_type);
            }
        }
    }

    if (!high_temp_types.empty()) {
        std::string filament_names;
        for (auto it = high_temp_types.begin(); it != high_temp_types.end(); ++it) {
            if (it != high_temp_types.begin()) {
                filament_names += ", ";
            }
            filament_names += *it;
        }
        warning_text = GUI::format(_L("Risk of nozzle clumping detected with the current high-temperature filament (%s). We recommend enabling clumping detection (via probing). This feature uses a quick probing sequence to check for nozzle buildup during the print and utilizes the prime tower to absorb oozing before resuming."), filament_names);
        return true;
    }

    return false;
}

bool PartPlate::check_high_shrinkage_filament(const DynamicPrintConfig &config, std::string &filament_names_text) const
{
    filament_names_text.clear();

    std::vector<int> used_filaments = get_extruders(true); // 1 base
    if (used_filaments.empty()){
        return false;
	}

	static const std::set<std::string> high_shrinkage_filament_ids = {
		"GFN08",         // PA6-GF
		"GFB00", "GFB99",// ABS
		"GFB50",         // ABS-GF
		"GFB01", "GFB98",// ASA
		"GFT01",         // PET-CF
		"GFB51",         // ASA-CF
		"GFN05",         // PA6-CF
		"GFC00", "GFC99",// PC
		"GFC01",         // PC FR
		"GFN04",         // PAHT-CF
		"GFN06", "GFN97",// PPA-CF
		"GFT02", "GFT98",// PPS-CF
		"GFG50", "GFG98",// PETG-CF
		"GFG00",         // PETG Basic
		"GFA06",         // PLA Silk+
		"GFG01",         // PETG Translucent
		"GFG02", "GFG96" // PETG HF
	};

	auto *filament_ids = config.option<ConfigOptionStrings>("filament_ids");
	const auto &filament_presets = wxGetApp().preset_bundle->filament_presets;
    std::set<std::string> found_filaments;

    for (auto filament_idx : used_filaments) {
        int filament_config_idx = filament_idx - 1;
        if (filament_config_idx < 0)
            continue;

        auto fil_preset = filament_config_idx < filament_presets.size() ? wxGetApp().preset_bundle->filaments.find_preset(filament_presets[filament_config_idx]) : nullptr;
        std::string filament_name = fil_preset != nullptr ? fil_preset->label(false) : "";
        std::string filament_id;

        if (filament_ids && filament_config_idx < filament_ids->values.size())
            filament_id = filament_ids->values.at(filament_config_idx);
        else if (fil_preset != nullptr)
            filament_id = fil_preset->filament_id;

        if (high_shrinkage_filament_ids.count(filament_id) > 0)
            found_filaments.insert(filament_name.empty() ? filament_id : filament_name);
	}

    if (!found_filaments.empty()) {
        std::string filament_names;
        for (auto it = found_filaments.begin(); it != found_filaments.end(); ++it) {
            if (it != found_filaments.begin())
                filament_names += ", ";
            filament_names += *it;
        }
        filament_names_text = filament_names;
        return true;
    }

    return false;
}

bool PartPlate::check_single_extruder_mixed_filament_risk(const DynamicPrintConfig &config, std::string &warning_text) const
{
    warning_text.clear();

    auto *nozzle_diameter_opt = config.option<ConfigOptionFloatsNullable>("nozzle_diameter");
    if (!nozzle_diameter_opt || nozzle_diameter_opt->values.size() > 1)
        return false;

    if (is_single_ext_multi_nozzle(wxGetApp().preset_bundle->printers.get_edited_preset().config))
        return false;

    auto *is_mixed_opt = wxGetApp().preset_bundle->project_config.option<ConfigOptionBools>("filament_is_mixed");
    if (!is_mixed_opt || !has_any_mixed_filament(is_mixed_opt->values))
        return false;

    auto is_mixed_slot = [&](int extruder_1based) {
        size_t idx = (size_t)(extruder_1based - 1);
        return idx < is_mixed_opt->values.size() && is_mixed_opt->values[idx];
    };

    const std::string mixed_warn_msg = _u8L("Printing mixed-color filament on a single-extruder printer requires frequent filament changes and flushing, "
                                            "which may significantly increase waste and the risk of nozzle / waste-chute clogging.");

    for (int obj_idx = 0; obj_idx < (int)m_model->objects.size(); ++obj_idx) {
        if (!contain_instance_totally(obj_idx, 0))
            continue;
        ModelObject *mo = m_model->objects[obj_idx];
        int obj_ext = mo->config.has("extruder") ? mo->config.extruder() : 1;
        if (is_mixed_slot(obj_ext)) {
            warning_text = mixed_warn_msg;
            return true;
        }
        for (ModelVolume *mv : mo->volumes) {
            int vol_ext = mv->config.has("extruder") ? mv->config.extruder() : obj_ext;
            if (is_mixed_slot(vol_ext)) {
                warning_text = mixed_warn_msg;
                return true;
            }
        }
    }

    return false;
}

/*Vec3d PartPlate::calculate_wipe_tower_size(const DynamicPrintConfig &config, const double w, const double wipe_volume, int plate_extruder_size, bool use_global_objects) const
{
    Vec3d  wipe_tower_size;
    double layer_height = 0.08f; // hard code layer height
    double max_height   = 0.f;
    wipe_tower_size.setZero();

    const ConfigOption *layer_height_opt = config.option("layer_height");
    if (layer_height_opt)
        layer_height = layer_height_opt->getFloat();

    std::vector<int> plate_extruders = get_extruders(true);
	plate_extruder_size = plate_extruders.size();
    if (plate_extruder_size == 0)
        return wipe_tower_size;

    for (int obj_idx = 0; obj_idx < m_model->objects.size(); obj_idx++) {
        if (!use_global_objects && !contain_instance_totally(obj_idx, 0))
            continue;

        BoundingBoxf3 bbox = m_model->objects[obj_idx]->bounding_box();
        max_height         = std::max(bbox.size().z(), max_height);
    }
    wipe_tower_size(2) = max_height;

    auto timelapse_type    = config.option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
    bool timelapse_enabled = timelapse_type ? (timelapse_type->value == TimelapseType::tlSmooth) : false;
    int nozzle_nums = wxGetApp().preset_bundle->get_printer_extruder_count();
    double extra_spacing     = config.option("prime_tower_infill_gap")->getFloat() / 100.;
    double depth             = std::sqrt(wipe_volume * (nozzle_nums == 2 ? plate_extruder_size : (plate_extruder_size - 1)) / layer_height * extra_spacing);
    if (timelapse_enabled || plate_extruder_size > 1) {
        float min_wipe_tower_depth = WipeTower::get_limit_depth_by_height(max_height);
        depth = std::max((double) min_wipe_tower_depth, depth);
        wipe_tower_size(0) = wipe_tower_size(1) = depth;
    }

    return wipe_tower_size;
}*/

Vec3d PartPlate::estimate_wipe_tower_size(const DynamicPrintConfig & config, const double w, const double wipe_volume, int extruder_count, int plate_extruder_size, bool use_global_objects, bool enable_wrapping_detection, bool legacy_behavior, int hotend_as_extruder_override) const
{
    Vec3d wipe_tower_size = Vec3d::Zero();
    // empty plate
    if (plate_extruder_size == 0)
    {
        std::vector<int> plate_extruders = get_extruders(true);
        plate_extruder_size = plate_extruders.size();
    }
    if (plate_extruder_size == 0)
        return wipe_tower_size;

    // Nozzles of the filaments already on this plate. CLI has no preset bundle, so it reads the
    // plate through get_extruders_under_cli; the argument is only read.
    const std::vector<int> nozzle_filaments = legacy_behavior ?
                                                   get_extruders_under_cli(true, const_cast<DynamicPrintConfig &>(config)) :
                                                   get_extruders(true);

    double max_height = 0.;
    for (int obj_idx = 0; obj_idx < m_model->objects.size(); obj_idx++) {
        if (!use_global_objects && !contain_instance_totally(obj_idx, 0))
            continue;
        auto mo = m_model->objects[obj_idx];
        for (size_t i = 0; i < mo->instances.size(); ++i) {
            BoundingBoxf3 bbox = mo->instance_bounding_box(i);
            max_height         = std::max(bbox.max.z(), max_height);
        }
    }
    wipe_tower_size(2) = max_height;

    //const DynamicPrintConfig &dconfig = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto timelapse_type    = config.option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
    bool smooth_timelapse = timelapse_type ? (timelapse_type->value == TimelapseType::tlSmooth) : false;
    bool need_wipe_tower = smooth_timelapse | enable_wrapping_detection;
    double extra_spacing     = config.option("prime_tower_infill_gap")->getFloat() / 100.;
    const ConfigOptionBool* use_rib_wall_opt = config.option<ConfigOptionBool>("prime_tower_rib_wall");
    bool use_rib_wall = use_rib_wall_opt ? use_rib_wall_opt->value: true;
    double rib_width = config.option("prime_tower_rib_width")->getFloat();

    // CLI (legacy_behavior) arranges before Print::apply(); it must keep reading the plate's
    // Print config so headless output stays unchanged.
    const ConfigBase &tower_cfg = legacy_behavior ? static_cast<const ConfigBase &>(m_print->config())
                                                  : static_cast<const ConfigBase &>(config);
    assert(legacy_behavior || config.option("filament_change_length") != nullptr);

    double filament_change_volume=0.;
    {
        std::vector<double>             filament_change_lengths;
        auto                filament_change_lengths_opt = tower_cfg.option<ConfigOptionFloats>("filament_change_length");
        if (filament_change_lengths_opt) filament_change_lengths = filament_change_lengths_opt->values;
        double length = filament_change_lengths.empty() ? 0 : *std::max_element(filament_change_lengths.begin(), filament_change_lengths.end());
        double diameter = 1.75;
        std::vector<double> diameters;
        auto                filament_diameter_opt = tower_cfg.option<ConfigOptionFloats>("filament_diameter");
        if (filament_diameter_opt) diameters = filament_diameter_opt->values;
        diameter = diameters.empty() ? diameter : *std::max_element(diameters.begin(), diameters.end());
        filament_change_volume = length * PI * diameter * diameter / 4.;
    }
    // Match Print::wipe_tower_data(): a single-colour plate with smooth timelapse still slices
    // a real, non-zero tower, so the estimate must not stay at 0 either. Wrapping detection alone
    // does not force this in Print::wipe_tower_data(), so it must not force it here either.
    int filament_depth_count = extruder_count == 2 ? plate_extruder_size : (plate_extruder_size - 1);
    if (!legacy_behavior && plate_extruder_size == 1 && smooth_timelapse) filament_depth_count = 1;
    double volume = wipe_volume * filament_depth_count;
    if (extruder_count == 2) volume += filament_change_volume * (int) (plate_extruder_size / 2);

    // For single extruder treating hotends as extruders (e.g. N1X),
    // every nozzle change needs ramming. Add ramming volume analogous to
    // the filament_change_volume addition for dual-extruder machines above.
    // hotend_as_extruder_override lets CLI downward_check apply this for the
    // machine being validated, which may differ from the slicing printer.
    bool handle_hotend_as_extruder = false;
    if (hotend_as_extruder_override < 0) {
        auto hotend_as_ext_opt = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
        handle_hotend_as_extruder = hotend_as_ext_opt && hotend_as_ext_opt->value;
    } else {
        handle_hotend_as_extruder = hotend_as_extruder_override > 0;
    }
    if (handle_hotend_as_extruder && plate_extruder_size >= 2 && filament_change_volume > 0)
        volume += filament_change_volume * (plate_extruder_size - 1);

    // Shared with Print::wipe_tower_data() so the preview box and pre-slice clearance checks agree.
    const double sizing_height = wipe_tower_estimate_layer_height(config, nozzle_filaments);

    double depth;
    if (use_rib_wall) {
        depth = std::sqrt(volume / sizing_height * extra_spacing);
        if (need_wipe_tower || plate_extruder_size > 1) {
            float min_wipe_tower_depth = WipeTower::get_limit_depth_by_height(max_height);
            double volume_depth         = depth;
            depth = std::max((double) min_wipe_tower_depth, depth);
            // Slicing forces wrapping towers to this depth; do not estimate below it.
            if (enable_wrapping_detection)
                depth = std::max(depth, WipeTower::wrapping_wipe_tower_depth);
            rib_width = std::min(rib_width, depth / 2);
            const ConfigOptionFloat *extra_rib_opt    = tower_cfg.option<ConfigOptionFloat>("prime_tower_extra_rib_length");
            const double             extra_rib_length = extra_rib_opt ? extra_rib_opt->value : 0.;
            depth = rib_width / std::sqrt(2) + std::max(depth + extra_rib_length, volume_depth);
            wipe_tower_size(0) = wipe_tower_size(1) = depth;
        }
    }
    else {
        depth  =  volume / (sizing_height * w) *extra_spacing;
        if (need_wipe_tower || depth > EPSILON) {
            float min_wipe_tower_depth = WipeTower::get_limit_depth_by_height(max_height);
            depth = std::max((double)min_wipe_tower_depth, depth);
            // Slicing forces wrapping towers to this depth; do not estimate below it.
            if (enable_wrapping_detection)
                depth = std::max(depth, WipeTower::wrapping_wipe_tower_depth);
        }
        wipe_tower_size(0) = w;
        wipe_tower_size(1) = depth;
    }

    return wipe_tower_size;
}

arrangement::ArrangePolygon PartPlate::estimate_wipe_tower_polygon(const DynamicPrintConfig& config, int plate_index, Vec3d& wt_pos, Vec3d& wt_size, int extruder_count, int plate_extruder_size, bool use_global_objects, bool legacy_behavior) const
{
	const ConfigOptionFloats* wtx_opt = dynamic_cast<const ConfigOptionFloats*>(config.option("wipe_tower_x"));
	const ConfigOptionFloats* wty_opt = dynamic_cast<const ConfigOptionFloats*>(config.option("wipe_tower_y"));
	float x, y;
	if (legacy_behavior) {
		// An out-of-range plate_index silently falls back to plate 0's stored position.
		x = wtx_opt->get_at(plate_index);
		y = wty_opt->get_at(plate_index);
	} else if (plate_index >= 0 && (size_t)plate_index < wtx_opt->values.size() && (size_t)plate_index < wty_opt->values.size()) {
		x = wtx_opt->get_at(plate_index);
		y = wty_opt->get_at(plate_index);
	} else {
		// No wipe_tower_x/y entry of its own yet (overflow plate): get_at() would silently
		// fall back to plate 0's position, so use the machine default instead.
		Vec2d def_pos = m_partplate_list ? m_partplate_list->get_machine_default_wipe_tower_pos() : Vec2d(0.0, 0.0);
		x = (float)def_pos.x();
		y = (float)def_pos.y();
	}
	float w = dynamic_cast<const ConfigOptionFloat*>(config.option("prime_tower_width"))->value;
	//float a = dynamic_cast<const ConfigOptionFloat*>(config.option("wipe_tower_rotation_angle"))->value;
	std::vector<double> v = dynamic_cast<const ConfigOptionFloats*>(config.option("filament_prime_volume"))->values;
	if (config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value == pvmSaving) {
		for (auto& val : v)
			val = 15.f;
	}
    const ConfigOptionBool * wrapping_opt = dynamic_cast<const ConfigOptionBool *>(config.option("enable_wrapping_detection"));
	bool enable_wrapping = (wrapping_opt != nullptr) && wrapping_opt->value;
	wt_size = estimate_wipe_tower_size(config, w, get_max_element(v), extruder_count, plate_extruder_size, use_global_objects, enable_wrapping, legacy_behavior);
	if (!legacy_behavior)
		w = (float) wt_size(0); // rib-wall towers are square (width == depth), not prime_tower_width
	int plate_width=m_width, plate_depth=m_depth;
	float depth = wt_size(1);
	float margin = WIPE_TOWER_MARGIN, wp_brim_width = 0.f;
	const ConfigOption* wipe_tower_brim_width_opt = config.option("prime_tower_brim_width");
	if (wipe_tower_brim_width_opt) {
		wp_brim_width = wipe_tower_brim_width_opt->getFloat();
        if (wp_brim_width < 0) wp_brim_width = WipeTower::get_auto_brim_by_height((float) wt_size.z());
		BOOST_LOG_TRIVIAL(info) << boost::format("arrange wipe_tower: wp_brim_width %1%") % wp_brim_width;
	}

	if (legacy_behavior) {
		// Legal range pre-subtracts the brim width.
		x = std::clamp(x, margin, (float)plate_width - w - margin - wp_brim_width);
		y = std::clamp(y, margin, (float)plate_depth - depth - margin - wp_brim_width);
	} else {
		// Same legal range as the pre-slice dragging clamp: margin alone, no brim.
		x = std::clamp(x, margin, (float)plate_width - w - margin);
		y = std::clamp(y, margin, (float)plate_depth - depth - margin);

		// Push clear of forbidden regions. CALLER CONTRACT: only persist wt_pos back to config
		// when the input position was a default, never a user-placed tower (would relocate it).
		std::vector<ForbiddenRect2d> forbidden;
		for (const BoundingBoxf3 &b : get_exclude_areas())
			forbidden.push_back({b.min.x() - m_origin(0), b.min.y() - m_origin(1),
								  b.max.x() - m_origin(0), b.max.y() - m_origin(1)});
		if (enable_wrapping && m_partplate_list) {
			const Pointfs wrap_pts = m_partplate_list->get_wrapping_exclude_area();
			if (!wrap_pts.empty()) {
				BoundingBoxf wrap_bb(wrap_pts);
				forbidden.push_back({wrap_bb.min.x(), wrap_bb.min.y(), wrap_bb.max.x(), wrap_bb.max.y()});
			}
		}
		// Avoid using the tower's brim footprint (2x brim, matching an existing tower's
		// real bbox convention elsewhere), not just the bare wall.
		avoid_wipe_tower_with_brim_footprint(x, y, w, depth,
											  margin, (float)plate_width - w - margin,
											  margin, (float)plate_depth - depth - margin,
											  forbidden, wp_brim_width, wipe_tower_line_width(config));
	}

    wt_pos(0) = x;
    wt_pos(1) = y;
    wt_pos(2) = 0.f;

	arrangement::ArrangePolygon wipe_tower_ap;
	Polygon ap({
		{scaled(x - wp_brim_width), scaled(y - wp_brim_width)},
		{scaled(x + w + wp_brim_width), scaled(y - wp_brim_width)},
		{scaled(x + w + wp_brim_width), scaled(y + depth + wp_brim_width)},
		{scaled(x - wp_brim_width), scaled(y + depth + wp_brim_width)}
		});
	wipe_tower_ap.bed_idx = plate_index;
	wipe_tower_ap.setter = NULL; // do not move wipe tower

	wipe_tower_ap.poly.contour = std::move(ap);
	wipe_tower_ap.translation = { scaled(0.f), scaled(0.f) };
	//wipe_tower_ap.rotation = a;
	wipe_tower_ap.name = "WipeTower";
	wipe_tower_ap.is_virt_object = true;
	wipe_tower_ap.is_wipe_tower = true;

	return wipe_tower_ap;
}

bool PartPlate::compute_optimal_wipe_tower_pos(const DynamicPrintConfig &config, const Vec3d &wt_size, Vec2d &out_pos) const
{
    if (wt_size(0) <= EPSILON || wt_size(1) <= EPSILON)
        return false;

    const Vec2d tower_size(wt_size(0), wt_size(1));

    // 1. Inflated hull of this plate's parts, using the same inflation arrange would apply,
    //    so the tower ends up as close as a real arrange would have allowed.
    arrangement::ArrangeParams params;
    params.min_obj_distance = 0; // auto: let each item's brim/support drive the inflation
    Polygons inflated_parts;
    {
        arrangement::ArrangePolygons aps;
        for (int obj_idx = 0; obj_idx < (int) m_model->objects.size(); ++obj_idx) {
            if (!contain_instance_totally(obj_idx, 0))
                continue;
            ModelObject *mo = m_model->objects[obj_idx];
            if (!mo || mo->instances.empty())
                continue;
            aps.emplace_back(get_instance_arrange_poly(mo->instances[0], config));
        }
        if (aps.empty())
            return false;

        arrangement::update_selected_items_inflation(aps, config, params);
        for (const arrangement::ArrangePolygon &ap : aps) {
            Polygon c = ap.poly.contour;
            c.translate(ap.translation.x(), ap.translation.y());
            // Match arrange's effective inflation: process_arrangeable() floors every item at
            // MIN_SEPARATION after update_selected_items_inflation has run.
            const coord_t infl = std::max(ap.inflation, scaled(WIPE_TOWER_ARRANGE_GAP));
            if (infl > 0) {
                Polygons grown = offset(c, (float) infl);
                for (Polygon &g : grown) inflated_parts.emplace_back(std::move(g));
            } else {
                inflated_parts.emplace_back(std::move(c));
            }
        }
    }

    // 2. Ray from the hull centroid towards the machine's default tower direction, in world coords.
    const Vec2d def_local = m_partplate_list ? m_partplate_list->get_machine_default_wipe_tower_pos()
                                             : Vec2d(0.0, 0.0);
    const Vec2d default_tower_center(m_origin(0) + def_local.x() + tower_size.x() / 2.0,
                                     m_origin(1) + def_local.y() + tower_size.y() / 2.0);
    const Vec2d plate_center(m_origin(0) + m_width / 2.0, m_origin(1) + m_depth / 2.0);

    // Hug gap matches nest (2x brim + wipe_tower_side_gap) plus extra optimal-position clearance.
    const double tower_clearance = wipe_tower_hug_clearance_matching_nest(config, wt_size.z(), params);
    Vec2d optimal_min_world;
    if (!compute_optimal_wipe_tower_min(inflated_parts, plate_center, default_tower_center,
                                             tower_size, tower_clearance, optimal_min_world))
        return false;

    // 3. Tower-only post-pass: pull back into the reachable area then clear forbidden regions.
    //    Overlapping a part is fine here, overlapping a forbidden region is not.
    float x = (float) optimal_min_world.x();
    float y = (float) optimal_min_world.y();

    const ConfigOptionBool *wrapping_opt = dynamic_cast<const ConfigOptionBool *>(config.option("enable_wrapping_detection"));
    const bool enable_wrapping = (wrapping_opt != nullptr) && wrapping_opt->value;

    std::vector<ForbiddenRect2d> forbidden;
    for (const BoundingBoxf3 &b : get_exclude_areas())
        forbidden.push_back({b.min.x(), b.min.y(), b.max.x(), b.max.y()});
    if (enable_wrapping && m_partplate_list) {
        const Pointfs wrap_pts = m_partplate_list->get_wrapping_exclude_area();
        if (!wrap_pts.empty()) {
            BoundingBoxf wrap_bb(wrap_pts);
            forbidden.push_back({wrap_bb.min.x() + m_origin(0), wrap_bb.min.y() + m_origin(1),
                                 wrap_bb.max.x() + m_origin(0), wrap_bb.max.y() + m_origin(1)});
        }
    }

    const double brim = wipe_tower_brim_width(config, wt_size.z());
    wipe_tower_pullback_then_avoid(x, y, tower_size, get_build_volume(true), brim,
                                   wipe_tower_line_width(config), forbidden);

    // First-time seating: commit the pulled hug even if still overlapping forbidden.
    out_pos = Vec2d(x - m_origin(0), y - m_origin(1));
    return true;
}

bool PartPlate::operator<(PartPlate& plate) const
{
	int index = plate.get_index();
	return (this->m_plate_index < index);
}

//set the plate's index
void PartPlate::set_index(int index)
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id update from %1% to %2%") % m_plate_index % index;

	m_plate_index = index;
	if (m_print != nullptr)
		m_print->set_plate_index(index);
}

void PartPlate::clear(bool clear_sliced_result)
{
	obj_to_instance_set.clear();
	instance_outside_set.clear();
	if (clear_sliced_result) {
		m_ready_for_slice = true;
		update_slice_result_valid_state(false);
	}

	return;
}

/* size and position related functions*/
//set position and size
void PartPlate::set_pos_and_size(Vec3d& origin, int width, int depth, int height, bool with_instance_move, bool do_clear)
{
	bool size_changed = false; //size changed means the machine changed
	bool pos_changed = false;

	BOOST_LOG_TRIVIAL(info) << boost::format("plate_id %1%, before, origin {%2%,%3%,%4%}, plate_width %5%, plate_depth %6%, plate_height %7%")\
		% m_plate_index % m_origin.x() % m_origin.y() % m_origin.z() % m_width % m_depth % m_height;
	BOOST_LOG_TRIVIAL(info) << boost::format("with_instance_move %1%, after, origin {%2%,%3%,%4%}, plate_width %5%, plate_depth %6%, plate_height %7%")\
		% with_instance_move % origin.x() % origin.y() % origin.z() % width % depth % height;
	size_changed = ((width != m_width) || (depth != m_depth) || (height != m_height));
	pos_changed = (m_origin != origin);

	if ((!size_changed) && (!pos_changed))
	{
		//size and position the same with before, just return
		return;
	}

	if (with_instance_move && m_model)
	{
		for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
			int obj_id = it->first;
			int instance_id = it->second;
			ModelObject* object = m_model->objects[obj_id];
			ModelInstance* instance = object->instances[instance_id];

			//move this instance into the new plate's same position
			Vec3d offset = instance->get_transformation().get_offset();
			int off_x, off_y;

			if (size_changed)
			{
				//change position due to the bed size changes
				//off_x = (width - m_width) * m_plate_index + (width - m_width) / 2;
				//off_y = (depth - m_depth) * m_plate_index + (depth - m_depth) / 2;
				off_x = origin.x() - m_origin.x() + (width - m_width) / 2;
				off_y = origin.y() - m_origin.y() + (depth - m_depth) / 2;
			}
			else
			{
				//change position due to the plate moves
				off_x = origin.x() - m_origin.x();
				off_y = origin.y() - m_origin.y();
			}
			offset.x() = offset.x() + off_x;
			offset.y() = offset.y() + off_y;

			BOOST_LOG_TRIVIAL(info) << boost::format("object %1%, instance %2%, moved {%3%,%4%} to {%5%, %6%}")\
				% obj_id % instance_id % off_x % off_y % offset.x() % offset.y();

			instance->set_offset(offset);
			object->invalidate_bounding_box();
		}
	}
	else if (do_clear)
	{
		clear();
	}

    if (m_print)
        m_print->set_plate_origin(origin);

	m_origin = origin;
	m_width = width;
	m_depth = depth;
	m_height = height;

	if (with_instance_move && m_plater)
		m_plater->mark_plate_toolbar_image_dirty();

	return;
}

//get the plate's center point origin
Vec3d PartPlate::get_center_origin()
{
	Vec3d origin;

	// Virtual / unprintable plate has no m_shape and a degenerate bbox; fall
	// back to origin+size. Real plates keep the bbox formula for non-rect beds.
	if (m_shape.empty()) {
		origin(0) = m_origin.x() + m_width / 2.0;
		origin(1) = m_origin.y() + m_depth / 2.0;
	} else {
		origin(0) = (m_bounding_box.min(0) + m_bounding_box.max(0)) / 2;//m_origin.x() + m_width / 2;
		origin(1) = (m_bounding_box.min(1) + m_bounding_box.max(1)) / 2; //m_origin.y() + m_depth / 2;
	}
	origin(2) = m_origin.z();

	return origin;
}

//get the plate's top-left corner origin
Vec3d PartPlate::get_topleft_origin()
{
	Vec3d origin;

	// Mirrors get_center_origin(): virtual/unprintable plate has no m_shape,
	// fall back to origin+size; real plates use the bbox for non-rect beds.
	if (m_shape.empty()) {
		origin(0) = m_origin.x();
		origin(1) = m_origin.y() + m_depth;
	} else {
		origin(0) = m_bounding_box.min(0);
		origin(1) = m_bounding_box.max(1);
	}
	origin(2) = m_origin.z();

	return origin;
}

bool PartPlate::generate_plate_name_texture()
{
	auto     bed_ext        = get_extents(m_shape);
	int      bed_width      = bed_ext.size()(0);
	wxString cur_plate_name = from_u8(m_name);
	wxGCDC   dc;
	wxString limitTextWidth = wxControl::Ellipsize(cur_plate_name, dc, wxELLIPSIZE_END, bed_width);
	if (limitTextWidth.size() ==4 && limitTextWidth.rfind("...") != std::string::npos && cur_plate_name.rfind('&') != std::string::npos) {
		// Avoided a bug where the last bit of Ellipsize api in the wxwidgets is an out of bounds array with the '&' symbol
		// wxwidgets version:3.2.2.1
		for (auto it = cur_plate_name.rbegin(); it != cur_plate_name.rend(); ++it) {
			if (*it == '&') {
				cur_plate_name = cur_plate_name.RemoveLast();
			} else {
				break;
			}
		}
		limitTextWidth = wxControl::Ellipsize(cur_plate_name, dc, wxELLIPSIZE_END, bed_width);
	}
    if (limitTextWidth.Length() == 0) {
        if (m_name_texture.get_width() > 0) {
            m_name_texture.reset();
            m_plate_name_icon.reset();
            calc_vertex_for_plate_name_edit_icon(&m_name_texture, 0, m_plate_name_edit_icon);
        } else if (!m_plate_name_edit_icon.is_initialized()) {
            calc_vertex_for_plate_name_edit_icon(&m_name_texture, 0, m_plate_name_edit_icon);
        }
		return false;
	}
	// generate m_name_texture texture from m_name with generate_from_text_string
	m_name_texture.reset();
	auto *   font = &Label::Head_32;
	wxColour NumberForeground(PlateTextureForeground[0], PlateTextureForeground[1], PlateTextureForeground[2], PlateTextureForeground[3]);
	if (!m_name_texture.generate_from_text_string(limitTextWidth.ToUTF8().data(), *font, *wxBLACK, NumberForeground)) {
		BOOST_LOG_TRIVIAL(error) << "generate_from_text_string() failed";
		return false;
	}
    calc_vertex_for_plate_name(m_name_texture, m_plate_name_icon);
    calc_vertex_for_plate_name_edit_icon(&m_name_texture, 0, m_plate_name_edit_icon);
	return true;
}

std::string remove_invisible_ascii(const std::string &name)
{
	std::string new_name;
	for (size_t i = 0; i < name.size(); i++) {
		if (int(name[i]) >= 0 && int(name[i]) < 32) { // 0x00 - 0x1F
			continue;
		}
		new_name += name[i];
	}
	return new_name;
}

void PartPlate::set_plate_name(const std::string &name)
{
	// compare if name equal to m_name, case sensitive
	if (boost::equals(m_name, name)) return;
	if (Plater::has_illegal_filename_characters(name)) {
		if(m_plater)
			Plater::show_illegal_characters_warning(m_plater);
		return;
	}
	if (m_plater)
		m_plater->take_snapshot("set_plate_name");
	m_name = remove_invisible_ascii(name);
	m_name_change = true;
	if (m_plater) {
		ObjectList *obj_list = wxGetApp().obj_list();
		if (obj_list) {
			obj_list->GetModel()->SetCurSelectedPlateFullName(m_plate_index, m_name);
		}
	}
	if (m_print != nullptr)
		m_print->set_plate_name(m_name);
}

//get the print's object, result and index
void PartPlate::get_print(PrintBase** print, GCodeResult** result, int* index)
{
	if (print && (printer_technology == PrinterTechnology::ptFFF))
		*print = m_print;

	if (result)
		*result = m_gcode_result;

	if (index)
		*index = m_print_index;

	return;
}

GCodeProcessorResult *PartPlate::get_gcode_result()
{
	return m_gcode_result;
}


//set the print object, result and it's index
void PartPlate::set_print(PrintBase* print, GCodeResult* result, int index)
{
	if (printer_technology == PrinterTechnology::ptFFF)
		m_print = static_cast<Print*>(print);
	//todo, for other printers

	m_gcode_result = result;
	if (index >= 0)
		m_print_index = index;

	m_print->set_plate_origin(m_origin);

	return;
}

std::string PartPlate::get_gcode_filename()
{
	if (is_slice_result_valid() && get_slice_result()) {
		return m_gcode_result->filename;
	}
	return "";
}

bool PartPlate::is_valid_gcode_file()
{
	if (get_gcode_filename().empty())
		return false;
	boost::filesystem::path gcode_file(m_gcode_result->filename);
	if (!boost::filesystem::exists(gcode_file)) {
		BOOST_LOG_TRIVIAL(info) << "invalid gcode file, file is missing, file = " << m_gcode_result->filename;
		return false;
	}
	return true;
}

ModelObjectPtrs PartPlate::get_objects_on_this_plate() {
    ModelObjectPtrs objects_ptr;
    if (!m_model)
        return objects_ptr;
    // obj_to_instance_set may transiently reference obj_ids that no longer exist
    // in m_model (e.g. during Plater::apply_cut_object_to_model, where the
    // Model is shrunk before notify_instance_removed() reindexes the plates).
    // Drop any out-of-range or null entries so callers never see dangling
    // ModelObject pointers.
    const int object_count = static_cast<int>(m_model->objects.size());
    for (auto it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
        const int obj_id = it->first;
        if (obj_id < 0 || obj_id >= object_count)
            continue;
        if (ModelObject *obj = m_model->objects[obj_id])
            objects_ptr.push_back(obj);
    }
    return objects_ptr;
}

ModelInstance* PartPlate::get_instance(int obj_id, int instance_id)
{
	if (!contain_instance(obj_id, instance_id))
		return nullptr;
	else
		return m_model->objects[obj_id]->instances[instance_id];
}

/* instance related operations*/
//judge whether instance is bound in plate or not
bool PartPlate::contain_instance(int obj_id, int instance_id)
{
	bool result = false;
	std::set<std::pair<int, int>>::iterator it;

	it = obj_to_instance_set.find(std::pair(obj_id, instance_id));
	if (it != obj_to_instance_set.end()) {
		result = true;
	}

	return result;
}

//judge whether instance is bound in plate or not
bool PartPlate::contain_instance_totally(ModelObject* object, int instance_id) const
{
	bool result = false;
	int obj_id = -1;

	for (int index = 0; index < m_model->objects.size(); index ++)
	{
		if (m_model->objects[index] == object)
		{
			obj_id = index;
			break;
		}
	}

	if ((obj_id >= 0 ) && (obj_id < m_model->objects.size()))
		result = contain_instance_totally(obj_id, instance_id);

	return result;
}

//judge whether instance is totally included in plate or not
bool PartPlate::contain_instance_totally(int obj_id, int instance_id) const
{
	bool result = false;
	std::set<std::pair<int, int>>::iterator it;

	it = obj_to_instance_set.find(std::pair(obj_id, instance_id));
	if (it != obj_to_instance_set.end()) {
		it = instance_outside_set.find(std::pair(obj_id, instance_id));
		if (it == instance_outside_set.end())
			result = true;
	}

	return result;
}

//check whether instance is outside the plate or not
bool PartPlate::check_outside(int obj_id, int instance_id, BoundingBoxf3* bounding_box)
{
	bool outside = true;

	ModelObject* object = m_model->objects[obj_id];
	ModelInstance* instance = object->instances[instance_id];

	BoundingBoxf3 instance_box = bounding_box? *bounding_box: object->instance_convex_hull_bounding_box(instance_id);
	Polygon hull = instance->convex_hull_2d();
	BoundingBoxf3 plate_box = get_plate_box();
	if (instance_box.max.z() > plate_box.min.z())
		plate_box.min.z() += instance_box.min.z(); // not considering outsize if sinking

	if (plate_box.contains(instance_box))
	{
		if (m_exclude_bounding_box.size() > 0)
		{
			int index;
			for (index = 0; index < m_exclude_bounding_box.size(); index ++)
			{
				Polygon p = m_exclude_bounding_box[index].polygon(true);  // instance convex hull is scaled, so we need to scale here
				if (intersection({ p }, { hull }).empty() == false)
				//if (m_exclude_bounding_box[index].intersects(instance_box))
				{
					break;
				}
			}
			if (index >= m_exclude_bounding_box.size())
				outside = false;
		}
		else
			outside = false;
	}

	return outside;
}

//judge whether instance is intesected with plate or not
bool PartPlate::intersect_instance(int obj_id, int instance_id, BoundingBoxf3* bounding_box)
{
	bool result = false;

	if (!valid_instance(obj_id, instance_id))
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("plate_id %1%, invalid obj_id %2%, instance_id %3%") % m_plate_index % obj_id % instance_id;
		return false;
	}

	if (m_printable)
	{
		ModelObject* object = m_model->objects[obj_id];
		ModelInstance* instance = object->instances[instance_id];
		BoundingBoxf3 instance_box = bounding_box? *bounding_box: object->instance_convex_hull_bounding_box(instance_id);
		result = get_plate_box().intersects(instance_box);
	}
	else
	{
		// Virtual plate: is_left_top_of() doesn't apply, use bbox intersection.
		ModelObject*  object       = m_model->objects[obj_id];
		BoundingBoxf3 instance_box = bounding_box ? *bounding_box : object->instance_convex_hull_bounding_box(instance_id);
		result = get_plate_box().intersects(instance_box);
	}

	return result;
}

//judge whether the plate's origin is at the left of instance or not
bool PartPlate::is_left_top_of(int obj_id, int instance_id)
{
	bool result = false;

	if (!valid_instance(obj_id, instance_id))
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("plate_id %1%, invalid obj_id %2%, instance_id %3%") % m_plate_index % obj_id % instance_id;
		return false;
	}

	ModelObject* object = m_model->objects[obj_id];
	ModelInstance* instance = object->instances[instance_id];
	std::pair<int, int> pair(obj_id, instance_id);
	BoundingBoxf3 instance_box = object->instance_convex_hull_bounding_box(instance_id);

	result = (m_origin.x() <= instance_box.min.x()) && (m_origin.y() >= instance_box.min.y());
	return result;
}

//add an instance into plate
int PartPlate::add_instance(int obj_id, int instance_id, bool move_position, BoundingBoxf3* bounding_box)
{
	if (!valid_instance(obj_id, instance_id))
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("plate_id %1%, invalid obj_id %2%, instance_id %3%, move_position %4%") % m_plate_index % obj_id % instance_id % move_position;
		return -1;
	}

	ModelObject* object = m_model->objects[obj_id];
	ModelInstance* instance = object->instances[instance_id];
	std::pair<int, int> pair(obj_id, instance_id);

    obj_to_instance_set.insert(pair);

	BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id %1%, add instance obj_id %2%, instance_id %3%, move_position %4%") % m_plate_index % obj_id % instance_id % move_position;

	if (move_position)
	{
		//move this instance into the new position
		Vec3d center = get_center_origin();
		center.z() = instance->get_transformation().get_offset(Z);

		instance->set_offset(center);
		object->invalidate_bounding_box();
	}

	//need to judge whether this instance has an outer part
	bool outside = check_outside(obj_id, instance_id, bounding_box);
	if (outside)
		instance_outside_set.insert(pair);

	if (m_ready_for_slice && outside)
	{
		m_ready_for_slice = false;
	}
	else if ((obj_to_instance_set.size() == 1) && (!m_ready_for_slice) && !outside)
	{
		m_ready_for_slice = true;
	}

	BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% , m_ready_for_slice changes to %2%") % m_plate_index %m_ready_for_slice;
	if (m_plater)
		m_plater->mark_plate_toolbar_image_dirty();
	return 0;
}

//remove instance from plate
int PartPlate::remove_instance(int obj_id, int instance_id)
{
    if (m_partplate_list) m_partplate_list->reset_thumbnail_assembly_view_data();
	bool result;
	std::set<std::pair<int, int>>::iterator it;

	it = obj_to_instance_set.find(std::pair(obj_id, instance_id));
	if (it != obj_to_instance_set.end()) {
		obj_to_instance_set.erase(it);
		BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id %1%, found obj_id %2%, instance_id %3%") % m_plate_index % obj_id % instance_id;
		result = 0;
	}
	else {
		BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id %1%, can not find obj_id %2%, instance_id %3%") % m_plate_index % obj_id % instance_id;
		result = -1;
		return result;
	}

	it = instance_outside_set.find(std::pair(obj_id, instance_id));
	if (it != instance_outside_set.end()) {
		instance_outside_set.erase(it);
	}

	if (!m_ready_for_slice)
		update_states();

	return result;
}

BoundingBoxf3 PartPlate::get_objects_bounding_box()
{
    BoundingBoxf3 bbox;
    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
    {
        int obj_id = it->first;
        int instance_id = it->second;

        if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
        {
            ModelObject* object = m_model->objects[obj_id];
            if ((instance_id >= 0) && (instance_id < object->instances.size()))
            {
                BoundingBoxf3 instance_bbox = object->instance_bounding_box(instance_id);
                bbox.merge(instance_bbox);
            }
        }
    }
    return bbox;
}


//translate instance on the plate
void PartPlate::translate_all_instance(Vec3d position)
{
    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
    {
        int obj_id = it->first;
        int instance_id = it->second;

        if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
        {
            ModelObject* object = m_model->objects[obj_id];
            if ((instance_id >= 0) && (instance_id < object->instances.size()))
            {
                ModelInstance* instance = object->instances[instance_id];
                const Vec3d& offset =  instance->get_offset();
                instance->set_offset(offset + position);
            }
        }
    }
    return;
}

void PartPlate::duplicate_all_instance(unsigned int dup_count, bool need_skip, std::map<int, bool>& skip_objects)
{
    std::set<std::pair<int, int>> old_obj_list = obj_to_instance_set;
    BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id %1%, dup_count %2%") % m_plate_index % dup_count;
    for (std::set<std::pair<int, int>>::iterator it = old_obj_list.begin(); it != old_obj_list.end(); ++it)
    {
        int obj_id = it->first;
        int instance_id = it->second;

        if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
        {
            ModelObject* object = m_model->objects[obj_id];
            ModelInstance* instance = object->instances[instance_id];

            if (need_skip)
            {
                if (skip_objects.find(instance->loaded_id) != skip_objects.end())
                {
                    instance->printable = false;
                    BOOST_LOG_TRIVIAL(info) << boost::format("skipped object, loaded_id %1%, name %2%, set to unprintable, no need to duplicate") % instance->loaded_id % object->name;
                    continue;
                }
            }
            for (size_t index = 0; index < dup_count; index ++)
            {
                ModelObject* newObj = m_model->add_object(*object);
                newObj->name = object->name +"_"+ std::to_string(index+1);
                int new_obj_id = m_model->objects.size() - 1;
                for ( size_t new_instance_id = 0; new_instance_id < newObj->instances.size(); new_instance_id++ )
                {
                    obj_to_instance_set.emplace(std::pair(new_obj_id, new_instance_id));
                    BOOST_LOG_TRIVIAL(info) << boost::format("duplicate object into plate: index_pair [%1%,%2%], obj_id %3%") % new_obj_id % new_instance_id % newObj->id().id;
                }
            }
        }
    }

    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
    {
        int obj_id = it->first;
        int instance_id = it->second;

        if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
        {
            ModelObject* object = m_model->objects[obj_id];
            ModelInstance* instance = object->instances[instance_id];

            if (instance->printable)
            {
                instance->loaded_id = instance->id().id;
                if (need_skip) {
                    while (skip_objects.find(instance->loaded_id) != skip_objects.end())
                    {
                        instance->loaded_id ++;
                        BOOST_LOG_TRIVIAL(info) << boost::format("duplicated id %1% with skip, try new one %2%") %instance->id().id  % instance->loaded_id;
                    }
                }
                BOOST_LOG_TRIVIAL(info) << boost::format("set obj %1% instance %2%'s loaded_id to its id %3%, name %4%") % obj_id %instance_id %instance->loaded_id  % object->name;
            }
        }
    }

    return;
}



//update instance exclude state
void PartPlate::update_instance_exclude_status(int obj_id, int instance_id, BoundingBoxf3* bounding_box)
{
	bool outside;
	std::set<std::pair<int, int>>::iterator it;

	outside = check_outside(obj_id, instance_id, bounding_box);

	it = instance_outside_set.find(std::pair(obj_id, instance_id));
	if (it == instance_outside_set.end()) {
		if (outside)
			instance_outside_set.insert(std::pair(obj_id, instance_id));
	}
	else {
		if (!outside)
			instance_outside_set.erase(it);
	}
}

//update object's index caused by original object deleted
void PartPlate::update_object_index(int obj_idx_removed, int obj_idx_max)
{
	std::set<std::pair<int, int>> temp_set;
	std::set<std::pair<int, int>>::iterator it;
	//update the obj_to_instance_set
	for (it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
	{
		if (it->first >= obj_idx_removed)
			temp_set.insert(std::pair(it->first-1, it->second));
		else
			temp_set.insert(std::pair(it->first, it->second));
	}
	obj_to_instance_set.clear();
	obj_to_instance_set = temp_set;

	//update the instance_outside_set
	temp_set.clear();
	for (it = instance_outside_set.begin(); it != instance_outside_set.end(); ++it)
	{
		if (it->first >= obj_idx_removed)
			temp_set.insert(std::pair(it->first - 1, it->second));
		else
			temp_set.insert(std::pair(it->first, it->second));
	}
	instance_outside_set.clear();
	instance_outside_set = temp_set;

}

void PartPlate::set_vase_mode_related_object_config(int obj_id) {
	ModelObjectPtrs obj_ptrs;
	if (obj_id != -1) {
		ModelObject* object = m_model->objects[obj_id];
		obj_ptrs.push_back(object);
	}
	else
		obj_ptrs = get_objects_on_this_plate();

	DynamicPrintConfig new_object_conf, new_global_conf;
    new_object_conf.set_key_value("wall_loops", new ConfigOptionInt(1));
    new_object_conf.set_key_value("top_shell_layers", new ConfigOptionInt(0));
    new_object_conf.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
    new_object_conf.set_key_value("enable_support", new ConfigOptionBool(false));
    new_object_conf.set_key_value("enforce_support_layers", new ConfigOptionInt(0));
    new_object_conf.set_key_value("ensure_vertical_shell_thickness", new ConfigOptionEnum<EnsureVerticalThicknessLevel>(EnsureVerticalThicknessLevel::evtEnabled));
    new_object_conf.set_key_value("detect_thin_wall", new ConfigOptionBool(false));

	new_global_conf.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    new_global_conf.set_key_value("z_direction_outwall_speed_continuous", new ConfigOptionBool(false));
    new_global_conf.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

	DynamicPrintConfig* global_config = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    auto global_applying_keys = global_config->diff(new_global_conf);
    for (auto opt_key : global_applying_keys) {
		global_config->set_key_value(opt_key, new_global_conf.option(opt_key)->clone());
	}

	auto object_applying_keys = global_config->diff(new_object_conf);
	for (ModelObject* object : obj_ptrs) {
		ModelConfigObject& config = object->config;

		for (auto opt_key : object_applying_keys) {
			config.set_key_value(opt_key, new_object_conf.option(opt_key)->clone());
		}

		object_applying_keys = config.get().diff(new_object_conf);
        for (auto opt_key : object_applying_keys) {
			config.set_key_value(opt_key, new_object_conf.option(opt_key)->clone());
		}
	}
	//wxGetApp().obj_list()->update_selections();
}

int PartPlate::printable_instance_size()
{
    int size = 0;
    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
        int obj_id      = it->first;
        int instance_id = it->second;

        if (obj_id >= m_model->objects.size())
			continue;

        ModelObject *  object   = m_model->objects[obj_id];
        ModelInstance *instance = object->instances[instance_id];

        if ((instance->printable) && (instance_outside_set.find(std::pair(obj_id, instance_id)) == instance_outside_set.end())) {
            size++;
        }
    }
    return size;
}

//whether it is has printable instances
bool PartPlate::has_printable_instances()
{
	bool result = false;

	for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
	{
		int obj_id = it->first;
		int instance_id = it->second;

		if (obj_id >= m_model->objects.size())
			continue;

		ModelObject* object = m_model->objects[obj_id];
		ModelInstance* instance = object->instances[instance_id];

		if ((instance->printable)&&(instance_outside_set.find(std::pair(obj_id, instance_id)) == instance_outside_set.end()))
		{
			result = true;
			break;
		}
	}

	return result;
}

bool PartPlate::is_all_instances_unprintable()
{
    bool result = true;

    for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
        int obj_id      = it->first;
        int instance_id = it->second;

        if (obj_id >= m_model->objects.size()) continue;

        ModelObject *  object   = m_model->objects[obj_id];
        ModelInstance *instance = object->instances[instance_id];

        if ((instance->printable)) {
            result = false;
            break;
        }
    }

    return result;
}

//move instances to left or right PartPlate
void PartPlate::move_instances_to(PartPlate& left_plate, PartPlate& right_plate, BoundingBoxf3* bounding_box)
{
	for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
	{
		int obj_id = it->first;
		int instance_id = it->second;

		if (left_plate.intersect_instance(obj_id, instance_id, bounding_box))
			left_plate.add_instance(obj_id, instance_id, false, bounding_box);
		else
			right_plate.add_instance(obj_id, instance_id, false, bounding_box);
	}

	return;
}

void PartPlate::generate_logo_polygon(ExPolygon &logo_polygon)
{
    auto &cur_shape = m_partplate_list->m_shape;
    if (cur_shape.size() == 4) { // rectangle case
		for (int i = 0; i < 4; i++){
            const Vec2d &p = cur_shape[i];
			if ((i  == 0) || (i  == 1)) {
				logo_polygon.contour.append({ scale_(p(0)), scale_(p(1) - 10.f) });
			}
			else {
				logo_polygon.contour.append({scale_(p(0)), scale_(p(1) + 10.f)});
			}
		}
	}
	else {
        for (const Vec2d &p : cur_shape) {
			logo_polygon.contour.append({ scale_(p(0)), scale_(p(1)) });
		}
	}
}

void PartPlate::generate_logo_polygon(ExPolygon &logo_polygon, const BoundingBoxf3 &box) {
    if (box.defined) {
		{
            Vec2d p(box.min.x(), box.min.y());
            logo_polygon.contour.append({scale_(p(0)), scale_(p(1))});
		}
        {
            Vec2d p(box.max.x(), box.min.y());
            logo_polygon.contour.append({scale_(p(0)), scale_(p(1))});
        }
        {
            Vec2d p(box.max.x(), box.max.y());
            logo_polygon.contour.append({scale_(p(0)), scale_(p(1))});
        }
        {
            Vec2d p(box.min.x(), box.max.y());
            logo_polygon.contour.append({scale_(p(0)), scale_(p(1))});
        }
	}
}

void PartPlate::set_logo_box_by_bed(const BoundingBoxf3& box)
{
    if (box.defined) {
        m_cur_bed_boundingbox = box;
        ExPolygon logo_poly;
        generate_logo_polygon(logo_poly, box);
        auto triangles = triangulate_expolygon_2f(logo_poly, NORMALS_UP);
        m_logo_triangles.reset();
        if (!m_logo_triangles.init_model_from_poly(triangles, GROUND_Z + 0.01f)) {
            BOOST_LOG_TRIVIAL(error) << "error :Unable to create logo triangles in set_logo_box_by_bed\n";
            return;
        }
	}
}

void PartPlate::generate_exclude_polygon(ExPolygon &exclude_polygon)
{
	auto compute_exclude_points = [&exclude_polygon](Vec2d& center, double radius, double start_angle, double stop_angle, int count)
	{
		double angle_steps = (stop_angle - start_angle) / (count - 1);
		for(int j = 0; j < count; j++ )
		{
			double angle = start_angle + j * angle_steps;
			double x = center(0) + ::cos(angle) * radius;
			double y = center(1) + ::sin(angle) * radius;
			exclude_polygon.contour.append({ scale_(x), scale_(y) });
		}
	};

	int points_count = 8;
	if (m_exclude_area.size() == 4)
	{
			//rectangle case
			for (int i = 0; i < 4; i++)
			{
				const Vec2d& p = m_exclude_area[i];
				Vec2d center;
				double start_angle, stop_angle, radius;
				switch (i) {
					case 0:
                        radius = 8.f;
						center(0) = p(0) + radius;
						center(1) = p(1) + radius;
						start_angle = PI;
						stop_angle = 1.5 * PI;
						compute_exclude_points(center, radius, start_angle, stop_angle, points_count);
						break;
					case 1:
						exclude_polygon.contour.append({ scale_(p(0)), scale_(p(1)) });
						break;
					case 2:
						radius = 3.f;
						center(0) = p(0) - radius;
						center(1) = p(1) - radius;
						start_angle = 0;
						stop_angle = 0.5 * PI;
						compute_exclude_points(center, radius, start_angle, stop_angle, points_count);
						break;
					case 3:
						exclude_polygon.contour.append({ scale_(p(0)), scale_(p(1)) });
						break;
				}
			}
	}
	else {
		for (const Vec2d& p : m_exclude_area) {
			exclude_polygon.contour.append({ scale_(p(0)), scale_(p(1)) });
		}
	}
}

bool PartPlate::set_shape(const Pointfs& shape, const Pointfs& exclude_areas, const std::vector<Pointfs>& extruder_areas, const std::vector<double>& extruder_heights, Vec2d position, float height_to_lid, float height_to_rod)
{
	Pointfs new_shape, new_exclude_areas;
	m_raw_shape = shape;
	m_extruder_heights = extruder_heights;
	for (const Vec2d& p : shape) {
		new_shape.push_back(Vec2d(p.x() + position.x(), p.y() + position.y()));
	}

	for (const Vec2d& p : exclude_areas) {
		new_exclude_areas.push_back(Vec2d(p.x() + position.x(), p.y() + position.y()));
	}

	std::vector<Pointfs> new_extruder_areas;
	for (const Pointfs& shape : extruder_areas) {
		Pointfs new_extruder_area;
		for (const Vec2d& p : shape) {
			Vec2d point(p(0) + position.x(), p(1) + position.y());
			new_extruder_area.push_back(point);
		}
		new_extruder_areas.push_back(new_extruder_area);
	}
	m_extruder_areas = std::move(new_extruder_areas);

	if ((m_shape == new_shape)&&(m_exclude_area == new_exclude_areas)
		&&(m_height_to_lid == height_to_lid)&&(m_height_to_rod == height_to_rod)) {
		BOOST_LOG_TRIVIAL(info) << "PartPlate same shape, skip directly";
		return false;
	}

	m_height_to_lid =  height_to_lid;
	m_height_to_rod =  height_to_rod;

	if ((m_shape != new_shape) || (m_exclude_area != new_exclude_areas))
	{
		/*m_shape.clear();
		for (const Vec2d& p : shape) {
			m_shape.push_back(Vec2d(p.x() + position.x(), p.y() + position.y()));
		}

		m_exclude_area.clear();
		for (const Vec2d& p : exclude_areas) {
			m_exclude_area.push_back(Vec2d(p.x() + position.x(), p.y() + position.y()));
		}*/
		m_shape = std::move(new_shape);
		m_exclude_area = std::move(new_exclude_areas);

		calc_bounding_boxes();

		if (m_plater != nullptr) { // render data, skip in CLI mode where m_plater is null
			ExPolygon logo_poly;
			generate_logo_polygon(logo_poly);
			auto triangles = triangulate_expolygon_2f(logo_poly, NORMALS_UP);
			m_logo_triangles.reset();
			if (!m_logo_triangles.init_model_from_poly(triangles, GROUND_Z + 0.01f))
				BOOST_LOG_TRIVIAL(error) << "Unable to create logo triangles\n";
			else {
				;
			}
			BoundingBoxf3 box_in_plate_origin;
			if (calc_bed_3d_boundingbox(box_in_plate_origin)) {
				if ((m_cur_bed_boundingbox.center() - box_in_plate_origin.center()).norm() > 1.0f) {
					set_logo_box_by_bed(box_in_plate_origin);
				}
			}

			calc_vertex_for_plate_name(m_name_texture, m_plate_name_icon);//if (generate_plate_name_texture())
			calc_vertex_for_plate_name_edit_icon(&m_name_texture, 0, m_plate_name_edit_icon);
		}
	}
	calc_height_limit();

	release_opengl_resource();

	return true;
}

void PartPlate::set_heat_soak_areas(const Pointfs &heat_soak_areas, Vec2d position)
{
	m_heat_soak_area.clear();
	m_heat_soak_toolpath_level = 0;
	m_heat_soak_area.reserve(heat_soak_areas.size());
	for (const Vec2d &p : heat_soak_areas)
		m_heat_soak_area.emplace_back(p.x() + position.x(), p.y() + position.y());
}

int PartPlate::get_heat_soak_level() const
{
	if (m_heat_soak_area.size() < HEAT_SOAK_TOTAL_POINTS)
		return 0;

	const std::array<Polygon, 2> rects = make_heat_soak_polygons(m_heat_soak_area);
	const Polygon &inner = rects[0];
	const Polygon &outer = rects[1];
	if (inner.size() < 3 || outer.size() < 3)
		return 0;

	// Level of a single footprint: outside the outer rect => 2, outside the inner
	// rect (but inside the outer) => 1, otherwise 0.
	auto check_level = [&](const Polygon &hull) -> int {
		if (hull.size() < 3)
			return 0;
		if (!diff(hull, outer).empty())
			return 2;
		if (!diff(hull, inner).empty())
			return 1;
		return 0;
	};

	// Seed from the sliced toolpaths (covers wipe tower / brim / skirt reach).
	int max_level = m_slice_result_valid ? m_heat_soak_toolpath_level : 0;
	if (max_level >= 2 || !m_model)
		return max_level;

	for (const auto &pair : obj_to_instance_set) {
		const int obj_id      = pair.first;
		const int instance_id = pair.second;
		if (!valid_instance(obj_id, instance_id))
			continue;

		ModelInstance *instance = m_model->objects[obj_id]->instances[instance_id];
		max_level = std::max(max_level, check_level(instance->convex_hull_2d()));
		if (max_level >= 2)
			return max_level;
	}

	if (m_plater != nullptr) {
		if (const GLCanvas3D *canvas = m_plater->get_view3D_canvas3D()) {
			for (GLVolume *vol : canvas->get_volumes().volumes) {
				if (vol == nullptr || !vol->is_wipe_tower || vol->composite_id.object_id - 1000 != m_plate_index)
					continue;

				max_level = std::max(max_level, check_level(vol->transformed_convex_hull_bounding_box().polygon(true)));
				break;
			}
		}
	}

	return max_level;
}

void PartPlate::update_toolpath_heat_soak_level(const GCodeProcessorResult &gcode_result)
{
	m_heat_soak_toolpath_level = 0;
	if (m_heat_soak_area.size() < HEAT_SOAK_TOTAL_POINTS)
		return;

	const std::array<Polygon, 2> rects = make_heat_soak_polygons(m_heat_soak_area);
	const Polygon &inner = rects[0];
	const Polygon &outer = rects[1];
	if (inner.size() < 3 || outer.size() < 3)
		return;

	if (toolpath_exceeds_boundary_2d(gcode_result, outer))
		m_heat_soak_toolpath_level = 2;
	else if (toolpath_exceeds_boundary_2d(gcode_result, inner))
		m_heat_soak_toolpath_level = 1;
}

const BoundingBox PartPlate::get_bounding_box_crd()
{
	const auto plate_shape = Slic3r::Polygon::new_scale(m_shape);

	return plate_shape.bounding_box();
}

BoundingBoxf3 PartPlate::get_build_volume(bool use_share) const
{
    const auto eps = Slic3r::BuildVolume::SceneEpsilon;
    Vec3d up_point(m_origin.x() + m_width + eps, m_origin.y() + m_depth + eps, m_origin.z() + m_height + eps);
    Vec3d low_point(m_origin.x() - eps, m_origin.y() - eps, m_origin.z() - eps);
    if (!m_raw_shape.empty()) {
        up_point.x() += m_raw_shape[0].x();
        up_point.y() += m_raw_shape[0].y();
        low_point.x() += m_raw_shape[0].x();
        low_point.y() += m_raw_shape[0].y();
    }

    if (use_share && !m_extruder_areas.empty()) {
        const BoundingBox bbox = get_shared_poly(m_extruder_areas).bounding_box();
        if (bbox.defined) {
            up_point.x() = unscale_(bbox.max.x()) + eps;
            up_point.y() = unscale_(bbox.max.y()) + eps;
            low_point.x() = unscale_(bbox.min.x()) - eps;
            low_point.y() = unscale_(bbox.min.y()) - eps;
        }
    }
    return BoundingBoxf3(low_point, up_point);
}

bool PartPlate::contains(const Vec3d& point) const
{
	return m_bounding_box.contains(point);
}

bool PartPlate::contains(const GLVolume& v) const
{
	return m_bounding_box.contains(v.bounding_box());
}

bool PartPlate::contains(const BoundingBoxf3& bb) const
{
	// Allow the objects to protrude below the print bed
	BoundingBoxf3 print_volume(Vec3d(m_bounding_box.min(0), m_bounding_box.min(1), 0.0), Vec3d(m_bounding_box.max(0), m_bounding_box.max(1), 1e3));
	print_volume.min(2) = -1e10;
	print_volume.min(0) -= Slic3r::BuildVolume::BedEpsilon;
	print_volume.min(1) -= Slic3r::BuildVolume::BedEpsilon;
	print_volume.max(0) += Slic3r::BuildVolume::BedEpsilon;
	print_volume.max(1) += Slic3r::BuildVolume::BedEpsilon;
	return print_volume.contains(bb);
}

bool PartPlate::intersects(const BoundingBoxf3& bb) const
{
	// Allow the objects to protrude below the print bed
	BoundingBoxf3 print_volume(Vec3d(m_bounding_box.min(0), m_bounding_box.min(1), 0.0), Vec3d(m_bounding_box.max(0), m_bounding_box.max(1), 1e3));
	print_volume.min(2) = -1e10;
	print_volume.min(0) -= Slic3r::BuildVolume::BedEpsilon;
	print_volume.min(1) -= Slic3r::BuildVolume::BedEpsilon;
	print_volume.max(0) += Slic3r::BuildVolume::BedEpsilon;
	print_volume.max(1) += Slic3r::BuildVolume::BedEpsilon;
	return print_volume.intersects(bb);
}

void PartPlate::render(bool bottom, bool only_body, bool force_background_color, HeightLimitMode mode, int hover_id, bool render_cali)
{
    const Camera &camera = wxGetApp().plater()->get_camera();
    auto          view_mat = camera.get_view_matrix();
    auto          proj_mat = camera.get_projection_matrix();
    {
        const auto& shader = wxGetApp().get_shader("flat");
        wxGetApp().bind_shader(shader);
        shader->set_uniform("view_model_matrix", view_mat);
        shader->set_uniform("projection_matrix", proj_mat);

        render_height_limit(mode);
        wxGetApp().unbind_shader();
    }
    {
        const auto& shader = wxGetApp().get_shader("printbed");
        wxGetApp().bind_shader(shader);
        auto cur_model_mat = m_partplate_list->m_plate_trans[m_plate_index];
        shader->set_uniform("view_model_matrix", view_mat * cur_model_mat.get_matrix());
        shader->set_uniform("projection_matrix", proj_mat);
        shader->set_uniform("svg_source", 0);
        shader->set_uniform("transparent_background", 0);
         if (!bottom && m_selected && !force_background_color) {//bed all icon
            if (m_partplate_list)
               render_logo(bottom, m_partplate_list->render_cali_logo && render_cali);
            else
               render_logo(bottom);
         }
         {
             shader->set_uniform("transparent_background", bottom);
             if (m_partplate_list->get_curr_plate_index() != m_plate_index) {
                 render_plate_name_icon_and_texture(only_body, hover_id);
                 cur_model_mat.set_offset(cur_model_mat.get_offset() + Vec3d(get_right_icon_offset_bed(1),0,0));
                 shader->set_uniform("view_model_matrix", view_mat * cur_model_mat.get_matrix());
                 render_icons(bottom, only_body, hover_id,false);
                 if (!force_background_color) {
                     render_numbers(bottom);
                 }
             } else {
                 render_icons(bottom, only_body, hover_id);
                 if (!force_background_color) {
                     render_numbers(bottom);
                 }
             }
         }
         wxGetApp().unbind_shader();
    }
}

void PartPlate::set_selected() {
	m_selected = true;
}

void PartPlate::set_unselected() {
	m_selected = false;
}


/*status related functions*/
//update status
void PartPlate::update_states()
{
	//currently let judge outside partplate when plate is empty
	/*if (obj_to_instance_set.size() == 0)
	{
		m_ready_for_slice = false;
		return;
	}*/
	m_ready_for_slice = true;
	for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
		int obj_id = it->first;
		int instance_id = it->second;

		//if (check_outside(obj_id, instance_id))
		if (instance_outside_set.find(std::pair(obj_id, instance_id)) != instance_outside_set.end())
		{
			m_ready_for_slice = false;
			//currently only check whether ready to slice
			break;
		}
	}

	BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% , m_ready_for_slice changes to %2%") % m_plate_index %m_ready_for_slice;
	return;
}

/*slice related functions*/
//invalid sliced result
void PartPlate::update_slice_result_valid_state(bool valid)
{
    BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% , update slice result from %2% to %3%") % m_plate_index %m_slice_result_valid %valid;
    if (!valid)
        ++m_slice_invalid_epoch;
    m_slice_result_valid = valid;
    if (valid)
        m_slice_percent = 100.0f;
    else {
        m_slice_percent = -1.0f;
        // helio results cleared in restart_background_process() when slicing actually starts,
        // not here, to preserve results on plates that are not being resliced.
    }
}

// Helio result per-plate storage
const HelioPlateResult* PartPlate::get_helio_result() const
{
    return m_helio_result.get();
}

void PartPlate::set_helio_result(const HelioPlateResult& result)
{
    if (!m_helio_result) {
        m_helio_result = std::make_unique<HelioPlateResult>();
    }
    *m_helio_result = result;
}

void PartPlate::clear_helio_result()
{
    if (m_helio_result) {
        m_helio_result->clear();
    }
}

bool PartPlate::has_helio_result() const
{
    return m_helio_result && m_helio_result->has_result();
}

//update current slice context into backgroud slicing process
void PartPlate::update_slice_context(BackgroundSlicingProcess & process)
{
	auto statuscb = [this](const Slic3r::PrintBase::SlicingStatus& status) {
		Slic3r::SlicingStatusEvent *event = new Slic3r::SlicingStatusEvent(EVT_SLICING_UPDATE, 0, status);
		//BBS: GUI refactor: add plate info befor message
		if (status.message_type == Slic3r::PrintStateBase::SlicingDefaultNotification) {
			auto temp = Slic3r::format(_u8L(" plate %1%: "), std::to_string(m_plate_index + 1));
			event->status.text = temp + event->status.text;
		}
		wxQueueEvent(m_plater, event);
	};

	process.set_fff_print(m_print);
	process.set_gcode_result(m_gcode_result);
	process.select_technology(this->printer_technology);
	process.set_current_plate(this);
	m_print->set_status_callback(statuscb);
	process.switch_print_preprocess();

	return;
}

// BBS: delay calc gcode path in backup dir
std::string PartPlate::get_tmp_gcode_path()
{
    if (m_tmp_gcode_path.empty()) {
        boost::filesystem::path temp_path(m_model->get_backup_path("Metadata"));
        temp_path /= (boost::format(".%1%.%2%.gcode") % get_current_pid() %
                      GLOBAL_PLATE_INDEX++).str();
        m_tmp_gcode_path = temp_path.string();
    }
    return m_tmp_gcode_path;
}

std::string PartPlate::get_temp_config_3mf_path()
{
	if (m_temp_config_3mf_path.empty()) {
		boost::filesystem::path temp_path(m_model->get_backup_path("Metadata"));
		temp_path /= (boost::format(".%1%.%2%_config.3mf") % get_current_pid() %
			GLOBAL_PLATE_INDEX++).str();
		m_temp_config_3mf_path = temp_path.string();

	}
	return m_temp_config_3mf_path;
}

// load gcode from file
int PartPlate::load_gcode_from_file(const std::string& filename)
{
	int ret = 0;

	auto& preset_bundle = wxGetApp().preset_bundle;
	// process gcode
	std::vector<int>   filament_maps = this->get_real_filament_maps(preset_bundle->project_config);
    std::vector<int> f_volume_maps = this->get_filament_volume_maps();
    if (f_volume_maps.empty()) {
        f_volume_maps = preset_bundle->get_default_nozzle_volume_types_for_filaments(filament_maps);
    }
	DynamicPrintConfig full_config   = preset_bundle->full_config(false, filament_maps, f_volume_maps);
	full_config.apply(m_config, true);
	m_print->apply(*m_model, full_config, false);
	//BBS: need to apply two times, for after the first apply, the m_print got its object,
	//which will affect the config when new_full_config.normalize_fdm(used_filaments);
	m_print->apply(*m_model, full_config, false);

	// BBS: use backup path to save temp gcode
    // auto path = get_tmp_gcode_path();
    // if (boost::filesystem::exists(boost::filesystem::path(path))) {
    //	BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": file %1% exists, delete it firstly") % filename.c_str();
    //	boost::nowide::remove(path.c_str());
    //}

    // std::error_code error = rename_file(filename, path);
    // if (error) {
    //	BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format("Failed to rename the output G-code file from %1% to %2%, error code %3%") % filename.c_str() % path.c_str() %
    //error.message(); 	return -1;
    //}
	if (boost::filesystem::exists(filename)) {
		assert(m_tmp_gcode_path.empty());
		m_tmp_gcode_path = filename;
		m_gcode_result->filename = filename;
		m_print->set_gcode_file_ready();

		update_slice_result_valid_state(true);

		BOOST_LOG_TRIVIAL(info) << boost::format("found valid gcode file %1%") % filename.c_str();
	}
	else {
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not find gcode file %1%") % filename.c_str();
		ret = -1;
	}

	m_ready_for_slice = true;
	return ret;
}

int PartPlate::load_thumbnail_data(std::string filename, ThumbnailData& thumb_data)
{
	bool result = true;
	wxImage img;
	if (boost::algorithm::iends_with(filename, ".png")) {
		result = img.LoadFile(wxString::FromUTF8(filename.c_str()), wxBITMAP_TYPE_PNG);
		img = img.Mirror(false);
	}
	if (result) {
		thumb_data.set(img.GetWidth(), img.GetHeight());
		for (int i = 0; i < img.GetWidth() * img.GetHeight(); i++) {
			memcpy(&thumb_data.pixels[4 * i], (unsigned char*)(img.GetData() + 3 * i), 3);
			if (img.HasAlpha()) {
				thumb_data.pixels[4 * i + 3] = *(unsigned char*)(img.GetAlpha() + i);
			}
		}
	} else {
		return -1;
	}
	return 0;
}

int PartPlate::load_pattern_thumbnail_data(std::string filename)
{
	/*bool result = true;
	wxImage img;
	result = load_image(filename, img);
	if (result) {
		cali_thumbnail_data.set(img.GetWidth(), img.GetHeight());
		for (int i = 0; i < img.GetWidth() * img.GetHeight(); i++) {
			memcpy(&cali_thumbnail_data.pixels[4 * i], (unsigned char*)(img.GetData() + 3 * i), 3);
			if (img.HasAlpha()) {
				cali_thumbnail_data.pixels[4 * i + 3] = *(unsigned char*)(img.GetAlpha() + i);
			}
		}
	}
	else {
		return -1;
	}*/
	return 0;
}

//load pattern box data from file
int PartPlate::load_pattern_box_data(std::string filename)
{
    try {
        nlohmann::json j;
        boost::nowide::ifstream ifs(filename);
        ifs >> j;

        PlateBBoxData bbox_data;
        bbox_data.from_json(j);
        cali_bboxes_data = bbox_data;
        return 0;
    }
    catch(std::exception &ex) {
        BOOST_LOG_TRIVIAL(trace) << boost::format("catch an exception %1%")%ex.what();
        return -1;
    }
}

std::vector<int> PartPlate::get_first_layer_print_sequence() const
{
    const ConfigOptionInts *op_print_sequence_1st = m_config.option<ConfigOptionInts>("first_layer_print_sequence");
    if (op_print_sequence_1st)
        return op_print_sequence_1st->values;
    else
        return std::vector<int>();
}

std::vector<LayerPrintSequence> PartPlate::get_other_layers_print_sequence() const
{
	const ConfigOptionInts* other_layers_print_sequence_op = m_config.option<ConfigOptionInts>("other_layers_print_sequence");
	const ConfigOptionInt* other_layers_print_sequence_nums_op = m_config.option<ConfigOptionInt>("other_layers_print_sequence_nums");
	if (other_layers_print_sequence_op && other_layers_print_sequence_nums_op) {
		const std::vector<int>& print_sequence = other_layers_print_sequence_op->values;
		int sequence_nums = other_layers_print_sequence_nums_op->value;
		auto other_layers_seqs = Slic3r::get_other_layers_print_sequence(sequence_nums, print_sequence);
		return other_layers_seqs;
	}
	else
		return {};
}

void PartPlate::set_first_layer_print_sequence(const std::vector<int>& sorted_filaments)
{
    if (sorted_filaments.size() > 0) {
		if (sorted_filaments.size() == 1 && sorted_filaments[0] == 0) {
            m_config.erase("first_layer_print_sequence");
        }
		else {
            ConfigOptionInts *op_print_sequence_1st = m_config.option<ConfigOptionInts>("first_layer_print_sequence");
            if (op_print_sequence_1st)
                op_print_sequence_1st->values = sorted_filaments;
            else
                m_config.set_key_value("first_layer_print_sequence", new ConfigOptionInts(sorted_filaments));
        }
    }
	else {
        m_config.erase("first_layer_print_sequence");
	}
}

void PartPlate::set_other_layers_print_sequence(const std::vector<LayerPrintSequence>& layer_seq_list)
{
	if (layer_seq_list.empty()) {
		m_config.erase("other_layers_print_sequence");
		m_config.erase("other_layers_print_sequence_nums");
		return;
	}

	int sequence_nums;
	std::vector<int> other_layers_seqs;
	Slic3r::get_other_layers_print_sequence(layer_seq_list, sequence_nums, other_layers_seqs);
	ConfigOptionInts* other_layers_print_sequence_op = m_config.option<ConfigOptionInts>("other_layers_print_sequence");
	ConfigOptionInt* other_layers_print_sequence_nums_op = m_config.option<ConfigOptionInt>("other_layers_print_sequence_nums");
	if (other_layers_print_sequence_op)
		other_layers_print_sequence_op->values = other_layers_seqs;
	else
		m_config.set_key_value("other_layers_print_sequence", new ConfigOptionInts(other_layers_seqs));
	if (other_layers_print_sequence_nums_op)
		other_layers_print_sequence_nums_op->value = sequence_nums;
	else
		m_config.set_key_value("other_layers_print_sequence_nums", new ConfigOptionInt(sequence_nums));
}

void PartPlate::update_first_layer_print_sequence(size_t filament_nums)
{
	auto other_layers_seqs = get_other_layers_print_sequence();
	if (!other_layers_seqs.empty()) {
		bool need_update_data = false;
		for (auto& other_layers_seq : other_layers_seqs) {
			std::vector<int>& orders = other_layers_seq.second;
			if (orders.size() > filament_nums) {
				orders.erase(std::remove_if(orders.begin(), orders.end(), [filament_nums](int n) { return n > filament_nums; }), orders.end());
				need_update_data = true;
			}
			if (orders.size() < filament_nums) {
				for (size_t extruder_id = orders.size(); extruder_id < filament_nums; ++extruder_id) {
					orders.push_back(extruder_id + 1);
					need_update_data = true;
				}
			}
		}
		if (need_update_data)
			set_other_layers_print_sequence(other_layers_seqs);
	}


    ConfigOptionInts * op_print_sequence_1st = m_config.option<ConfigOptionInts>("first_layer_print_sequence");
    if (!op_print_sequence_1st) {
		return;
	}

    std::vector<int> &print_sequence_1st = op_print_sequence_1st->values;
    if (print_sequence_1st.size() == 0 || print_sequence_1st[0] == 0)
		return;

	if (print_sequence_1st.size() > filament_nums) {
        print_sequence_1st.erase(std::remove_if(print_sequence_1st.begin(), print_sequence_1st.end(), [filament_nums](int n) { return n > filament_nums; }),
                                 print_sequence_1st.end());
    }
	else if (print_sequence_1st.size() < filament_nums) {
        for (size_t extruder_id = print_sequence_1st.size(); extruder_id < filament_nums; ++extruder_id) {
            print_sequence_1st.push_back(extruder_id + 1);
		}
    }
}

void PartPlate::update_first_layer_print_sequence_when_delete_filament(size_t filament_id)
{
    auto other_layers_seqs = get_other_layers_print_sequence();
    if (!other_layers_seqs.empty()) {
        bool need_update_data = false;
        for (auto &other_layers_seq : other_layers_seqs) {
            std::vector<int> &orders = other_layers_seq.second;
            orders.erase(std::remove_if(orders.begin(), orders.end(), [filament_id](int n) { return n == filament_id +1; }), orders.end());
            for (auto &order : orders) {
                order = order > filament_id ? order - 1 : order;
            }
            need_update_data = true;
        }
        if (need_update_data)
            set_other_layers_print_sequence(other_layers_seqs);
    }

    ConfigOptionInts *op_print_sequence_1st = m_config.option<ConfigOptionInts>("first_layer_print_sequence");
    if (!op_print_sequence_1st)
        return;

    std::vector<int> &print_sequence_1st = op_print_sequence_1st->values;
    if (print_sequence_1st.size() == 0 || print_sequence_1st[0] == 0)
        return;

    print_sequence_1st.erase(std::remove_if(print_sequence_1st.begin(), print_sequence_1st.end(), [filament_id](int n) { return n == filament_id + 1; }), print_sequence_1st.end());
    for (auto &order : print_sequence_1st) {
        order = order > filament_id ? order - 1 : order;
    }
}

void PartPlate::print() const
{
	unsigned int count=0;

	BOOST_LOG_TRIVIAL(trace) << boost::format("plate index %1%, pointer %2%, print_index %3% print pointer %4%") % m_plate_index % this % m_print_index % m_print;
	BOOST_LOG_TRIVIAL(trace) << boost::format("\t origin {%1%,%2%,%3%}, width %4%,  depth %5%, height %6%") % m_origin.x() % m_origin.y() % m_origin.z() % m_width % m_depth % m_height;
	BOOST_LOG_TRIVIAL(trace) << boost::format("\t m_printable %1%, m_locked %2%, m_ready_for_slice %3%, m_slice_result_valid %4%,  m_tmp_gcode_path %5%, set size %6%")\
		% m_printable % m_locked % m_ready_for_slice % m_slice_result_valid % PathSanitizer::sanitize(m_tmp_gcode_path) % obj_to_instance_set.size();
	/*for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it) {
		int obj_id = it->first;
		int instance_id = it->second;

		BOOST_LOG_TRIVIAL(trace) << boost::format("\t the %1%th instance, obj_id %2%, instance id %3%") % count++ % obj_id % instance_id;
	}*/
	BOOST_LOG_TRIVIAL(trace) << boost::format("excluded instance set size %1%")%instance_outside_set.size();
	/*for (std::set<std::pair<int, int>>::iterator it = instance_outside_set.begin(); it != instance_outside_set.end(); ++it) {
		int obj_id = it->first;
		int instance_id = it->second;

		BOOST_LOG_TRIVIAL(trace) << boost::format("\t obj_id %1%, instance id %2%") % obj_id % instance_id;
	}*/

	return;
}

std::map<std::string, std::string> PartPlate::get_diff_object_setting()
{
	std::map<std::string, std::string> out;
	for (auto it = obj_to_instance_set.cbegin(); it != obj_to_instance_set.cend(); ++it) {
		const ModelConfigObject& different_object_config = m_model->objects[it->first]->config;
		for (auto iter = different_object_config.cbegin(); iter != different_object_config.cend(); ++iter) {
			std::string config_name = iter->first;
			std::string config_value = iter->second->serialize();
			if (out.find(config_name) == out.end()) {
				out[config_name] = config_value;
			}
		}
	}
	return out;
}

std::map<std::string, std::string> PartPlate::get_diff_plate_setting()
{
	std::map<std::string, std::string> out;
	for (auto it = m_config.cbegin(); it != m_config.cend(); ++it) {
		std::string diff_config_name = it->first;
		std::string diff_config_value;
		if (diff_config_name == "first_layer_print_sequence") {
			diff_config_value = "cutomize";
		}
		else {
			diff_config_value = it->second->serialize();
		}
		out[diff_config_name] = diff_config_value;
	}
	return out;
}

bool PartPlate::has_different_extruder_types()
{
    const auto &preset_bundle = wxGetApp().preset_bundle;
    const auto &full_config = preset_bundle->full_config();
    auto extruder_type_opt = full_config.option<ConfigOptionEnumsGeneric>("extruder_type");

    if (!extruder_type_opt || extruder_type_opt->values.size() < 2)
        return false;

    // Check if all extruder types are the same
    int first_type = extruder_type_opt->values[0];
    for (size_t i = 1; i < extruder_type_opt->values.size(); ++i) {
        if (extruder_type_opt->values[i] != first_type)
            return true;
    }

    return false;
}

FilamentMapMode PartPlate::get_filament_map_mode() const
{
    std::string key = "filament_map_mode";
    if(m_config.has(key))
        return m_config.option<ConfigOptionEnum<FilamentMapMode>>(key)->value;
    return FilamentMapMode::fmmDefault;
}

void PartPlate::set_filament_map_mode(const FilamentMapMode& mode)
{
	const auto& proj_config = wxGetApp().preset_bundle->project_config;
	FilamentMapMode global_mode = proj_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode")->value;
	FilamentMapMode old_mode = get_filament_map_mode();
	FilamentMapMode old_real_mode = old_mode == fmmDefault ? global_mode : old_mode;
	FilamentMapMode new_real_mode = mode == fmmDefault ? global_mode : mode;

	if (old_real_mode != new_real_mode){
		clear_filament_map();
		clear_filament_nozzle_map();
		clear_filament_volume_map();
	}
	if (mode == fmmDefault)
		clear_filament_map_mode();
	else
		m_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = mode;
}

std::vector<int> PartPlate::get_filament_maps() const
{
    std::string key = "filament_map";
    if (m_config.has(key))
        return m_config.option<ConfigOptionInts>(key)->values;

    return {};
}

void PartPlate::set_filament_maps(const std::vector<int>& f_maps)
{
    m_config.option<ConfigOptionInts>("filament_map", true)->values = f_maps;
}

std::vector<int> PartPlate::get_filament_nozzle_maps() const
{
	if(m_config.has("filament_nozzle_map"))
		return m_config.option<ConfigOptionInts>("filament_nozzle_map")->values;
	return {};
}

void PartPlate::set_filament_nozzle_maps(const std::vector<int>& f_maps)
{
	m_config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = f_maps;
}

std::vector<int> PartPlate::get_filament_volume_maps() const
{
	if(m_config.has("filament_volume_map"))
		return m_config.option<ConfigOptionInts>("filament_volume_map")->values;
	return {};
}

void PartPlate::set_filament_volume_maps(const std::vector<int>& f_maps)
{
	m_config.option<ConfigOptionInts>("filament_volume_map", true)->values = f_maps;
}

void PartPlate::clear_filament_nozzle_map()
{
	if(m_config.has("filament_nozzle_map"))
		m_config.erase("filament_nozzle_map");
}

void PartPlate::clear_filament_volume_map()
{
	if(m_config.has("filament_volume_map"))
		m_config.erase("filament_volume_map");
}

void PartPlate::clear_filament_map()
{
    if (m_config.has("filament_map"))
        m_config.erase("filament_map");
}

void PartPlate::clear_filament_map_mode()
{
    if (m_config.has("filament_map_mode"))
        m_config.erase("filament_map_mode");
}

void PartPlate::reset_default_filament_map_mode(const ConfigBase* printer_config)
{
    // 单挤出机多喷嘴机型默认使用便捷分组模式，其余机型默认使用省料模式
    const FilamentMapMode default_mode =
        (printer_config && is_single_ext_multi_nozzle(*printer_config))
            ? FilamentMapMode::fmmAutoForMatch
            : FilamentMapMode::fmmAutoForFlush;
    m_config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = default_mode;
}

void PartPlate::on_extruder_count_changed(int extruder_count)
{
    if (extruder_count < 2) {
        std::vector<int> f_map = wxGetApp().plater()->get_global_filament_map();
        std::fill(f_map.begin(), f_map.end(), 1);
        wxGetApp().plater()->set_global_filament_map(f_map);
        // clear filament map and mode in single extruder mode
        clear_filament_map();
        clear_filament_nozzle_map();
        clear_filament_volume_map();
        PresetBundle* bundle = wxGetApp().preset_bundle;
        reset_default_filament_map_mode(bundle ? &bundle->printers.get_edited_preset().config : nullptr);
    }
}

void PartPlate::set_filament_count(int filament_count)
{
    if (m_config.has("filament_map")) {
        std::vector<int>& filament_maps = m_config.option<ConfigOptionInts>("filament_map")->values;
        filament_maps.resize(filament_count, 1);
    }

	if(m_config.has("filament_nozzle_map")){
		std::vector<int>& filament_nozzle_map = m_config.option<ConfigOptionInts>("filament_nozzle_map")->values;
		filament_nozzle_map.resize(filament_count, 0);
	}
	if (m_config.has("filament_volume_map")) {
		std::vector<int>& filament_volume_map = m_config.option<ConfigOptionInts>("filament_volume_map")->values;
		filament_volume_map.resize(filament_count, static_cast<int>(NozzleVolumeType::nvtStandard));
	}

}

void PartPlate::on_filament_added()
{
    if (m_config.has("filament_map")) {
        std::vector<int>& filament_maps = m_config.option<ConfigOptionInts>("filament_map")->values;
        filament_maps.push_back(1);
    }

	if(m_config.has("filament_nozzle_map")){
		std::vector<int>& filament_nozzle_map = m_config.option<ConfigOptionInts>("filament_nozzle_map")->values;
		filament_nozzle_map.push_back(0);
	}

	if(m_config.has("filament_volume_map")){
		std::vector<int>& filament_volume_map = m_config.option<ConfigOptionInts>("filament_volume_map")->values;
		int volume_type = 0;
		auto nozzle_volumes = wxGetApp().preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
        if (nozzle_volumes && !nozzle_volumes->values.empty())
			volume_type = nozzle_volumes->values[0];

		filament_volume_map.push_back(volume_type);
	}
}

void PartPlate::on_filament_deleted(int filament_count, int filament_id)
{
    if (m_config.has("filament_map")) {
        std::vector<int>& filament_maps = m_config.option<ConfigOptionInts>("filament_map")->values;
        filament_maps.erase(filament_maps.begin() + filament_id);
    }

	if(m_config.has("filament_nozzle_map")){
		std::vector<int>& filament_nozzle_map = m_config.option<ConfigOptionInts>("filament_nozzle_map")->values;
		filament_nozzle_map.erase(filament_nozzle_map.begin() + filament_id);
	}

	if(m_config.has("filament_volume_map")){
		std::vector<int>& filament_volume_map = m_config.option<ConfigOptionInts>("filament_volume_map")->values;
		filament_volume_map.erase(filament_volume_map.begin() + filament_id);
	}

    update_first_layer_print_sequence_when_delete_filament(filament_id);
}

/* PartPlate List related functions*/
PartPlateList::PartPlateList(int width, int depth, int height, Plater* platerObj, Model* modelObj, PrinterTechnology tech)
	:m_plate_width(width), m_plate_depth(depth), m_plate_height(height), m_plater(platerObj), m_model(modelObj), printer_technology(tech),
	unprintable_plate(this, Vec3d(0.0 + width * (1. + LOGICAL_PART_PLATE_GAP), 0.0, 0.0), width, depth, height, platerObj, modelObj, false, tech)
{
	BOOST_LOG_TRIVIAL(info) << boost::format("plate_width %1%, plate_depth %2%, plate_height %3%") % width % depth % height;

	init();
}
PartPlateList::PartPlateList(Plater* platerObj, Model* modelObj, PrinterTechnology tech)
	:m_plate_width(0), m_plate_depth(0), m_plate_height(0), m_plater(platerObj), m_model(modelObj), printer_technology(tech),
	unprintable_plate(this, Vec3d(0.0, 0.0, 0.0), m_plate_width, m_plate_depth, m_plate_height, platerObj, modelObj, false, tech)
{
	init();
}

PartPlateList::~PartPlateList()
{
	clear(true, true);
	release_icon_textures();
}

void PartPlateList::init()
{
	m_intialized = false;
	// a fresh list has a single printer group: the active one
	m_groups.erase(std::remove_if(m_groups.begin(), m_groups.end(),
		[this](const std::unique_ptr<PlateGroup> &g) { return g->id != m_active_group; }), m_groups.end());
	PartPlate* first_plate = NULL;
	first_plate = new PartPlate(this, Vec3d(0.0, 0.0, 0.0), m_plate_width, m_plate_depth, m_plate_height, m_plater, m_model, true, printer_technology);
	assert(first_plate != NULL);
	first_plate->set_group_id(m_active_group);
	m_plate_list.push_back(first_plate);
    update_plate_trans(1);

	m_print_index = 0;
	if (printer_technology == ptFFF)
	{
		Print* print = new Print();
		GCodeResult* gcode = new GCodeResult();
		m_print_list.emplace(m_print_index, print);
		m_gcode_result_list.emplace(m_print_index, gcode);
		first_plate->set_print(print, gcode, m_print_index);
		m_print_index++;
	}
	first_plate->set_index(0);

	m_plate_count = 1;
	m_plate_cols = 1;
	m_current_plate = 0;

	select_plate(0);
	unprintable_plate.set_index(1);

	m_intialized = true;
}

void PartPlateList::update_plate_trans(int count)
{
    m_update_plate_mats_vbo = true;
    m_plate_trans.resize(count);
    int cols     = compute_colum_count(count);
    for (size_t i = 0; i < count; i++) {
        Vec2d pos          = compute_shape_position(i, cols);
        Vec3d plate_origin= Vec3d(pos.x(), pos.y(), 0);
        m_plate_trans[i].set_offset(plate_origin);
	}
    update_unselected_plate_trans(count);
}

void PartPlateList::update_unselected_plate_trans(int count) {
    if (count == 1) {
        m_unselected_plate_trans.clear();
        return;
	}
    m_update_unselected_plate_mats_vbo = true;
    m_unselected_plate_trans.resize(count - 1);
    int cols = compute_colum_count(count);
    int index = 0;
    for (size_t i = 0; i < count; i++) {
        if (i == m_current_plate) { continue; }
        Vec2d pos          = compute_shape_position(i, cols);
        Vec3d plate_origin = Vec3d(pos.x(), pos.y(), 0);
        m_unselected_plate_trans[index].set_offset(plate_origin);
        index++;
    }
}

void PartPlateList::generate_print_polygon(ExPolygon &print_polygon)
{
    auto compute_points = [&print_polygon](Vec2d &center, double radius, double start_angle, double stop_angle, int count) {
        double angle_steps;
        angle_steps = (stop_angle - start_angle) / (count - 1);
        for (int j = 0; j < count; j++) {
            double angle = start_angle + j * angle_steps;
            double x     = center(0) + ::cos(angle) * radius;
            double y     = center(1) + ::sin(angle) * radius;
            print_polygon.contour.append({scale_(x), scale_(y)});
        }
    };
    bool use_rect_grid = false;
    if (&wxGetApp() && wxGetApp().plater()) {
        auto pm       = wxGetApp().plater()->get_curr_printer_model();
        use_rect_grid = (pm && pm->use_rect_grid == "true") ? true : false;
    }
    int points_count = 8;
    if (m_shape.size() == 4 && !use_rect_grid) {
        // rectangle case
        for (int i = 0; i < 4; i++) {
            const Vec2d &p = m_shape[i];
            Vec2d        center;
            double       start_angle, stop_angle, radius_x, radius_y, radius;
            switch (i) {
            case 0:
                radius      = 8.f;
                center(0)   = p(0) + radius;
                center(1)   = p(1) + radius;
                start_angle = PI;
                stop_angle  = 1.5 * PI;
                compute_points(center, radius, start_angle, stop_angle, points_count);
                break;
            case 1: print_polygon.contour.append({scale_(p(0)), scale_(p(1))}); break;
            case 2:
                radius_x = (int) (p(0)) % 10;
                radius_y = (int) (p(1)) % 10;
                radius   = (radius_x > radius_y) ? radius_y : radius_x;
                if (radius < 5.0) radius = 5.f;
                center(0)   = p(0) - radius;
                center(1)   = p(1) - radius;
                start_angle = 0;
                stop_angle  = 0.5 * PI;
                compute_points(center, radius, start_angle, stop_angle, points_count);
                break;
            case 3:
                radius_x = (int) (p(0)) % 10;
                radius_y = (int) (p(1)) % 10;
                radius   = (radius_x > radius_y) ? radius_y : radius_x;
                if (radius < 5.0) radius = 5.f;
                center(0)   = p(0) + radius;
                center(1)   = p(1) - radius;
                start_angle = 0.5 * PI;
                stop_angle  = PI;
                compute_points(center, radius, start_angle, stop_angle, points_count);
                break;
            }
        }
    } else {
        for (const Vec2d &p : m_shape) {
			print_polygon.contour.append({scale_(p(0)), scale_(p(1))});
		}
    }
}

void PartPlateList::generate_exclude_polygon(ExPolygon &exclude_polygon)
{
    auto compute_exclude_points = [&exclude_polygon](Vec2d &center, double radius, double start_angle, double stop_angle, int count) {
        double angle_steps;
        angle_steps = (stop_angle - start_angle) / (count - 1);
        for (int j = 0; j < count; j++) {
            double angle = start_angle + j * angle_steps;
            double x     = center(0) + ::cos(angle) * radius;
            double y     = center(1) + ::sin(angle) * radius;
            exclude_polygon.contour.append({scale_(x), scale_(y)});
        }
    };

    int points_count = 8;
    if (m_exclude_areas.size() == 4) {
        // rectangle case
        for (int i = 0; i < 4; i++) {
            const Vec2d &p = m_exclude_areas[i];
            Vec2d        center;
            double       start_angle, stop_angle, radius;
            switch (i) {
            case 0:
                radius      = 8.f;
                center(0)   = p(0) + radius;
                center(1)   = p(1) + radius;
                start_angle = PI;
                stop_angle  = 1.5 * PI;
                compute_exclude_points(center, radius, start_angle, stop_angle, points_count);
                break;
            case 1: exclude_polygon.contour.append({scale_(p(0)), scale_(p(1))}); break;
            case 2:
                radius      = 3.f;
                center(0)   = p(0) - radius;
                center(1)   = p(1) - radius;
                start_angle = 0;
                stop_angle  = 0.5 * PI;
                compute_exclude_points(center, radius, start_angle, stop_angle, points_count);
                break;
            case 3: exclude_polygon.contour.append({scale_(p(0)), scale_(p(1))}); break;
            }
        }
    } else {
        for (const Vec2d &p : m_exclude_areas) {
			exclude_polygon.contour.append({scale_(p(0)), scale_(p(1))});
		}
    }
}

void PartPlateList::calc_triangles(const ExPolygon &poly)
{
    auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    m_triangles.reset();
    if (!m_triangles.init_model_from_poly(triangles, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to create plate triangles\n";
}

void PartPlateList::calc_exclude_triangles(const ExPolygon &poly)
{
    if (poly.empty()) {
        m_exclude_triangles.reset();
        return;
    }
    auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    m_exclude_triangles.reset();
    if (!m_exclude_triangles.init_model_from_poly(triangles, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to create plate triangles\n";
}

void PartPlateList::calc_heat_soak_lines()
{
    m_heat_soak_inner_lines.reset();
    m_heat_soak_outer_lines.reset();
    if (m_heat_soak_areas.size() < HEAT_SOAK_TOTAL_POINTS)
        return;

    const std::array<Polygon, 2> rects = make_heat_soak_polygons(m_heat_soak_areas);
    const Polygon &inner = rects[0];
    const Polygon &outer = rects[1];

    if (!inner.empty() && !m_heat_soak_inner_lines.init_model_from_lines(to_lines(inner), GROUND_Z))
        BOOST_LOG_TRIVIAL(error) << "Unable to create heat soak inner lines\n";
    if (!outer.empty() && !m_heat_soak_outer_lines.init_model_from_lines(to_lines(outer), GROUND_Z))
        BOOST_LOG_TRIVIAL(error) << "Unable to create heat soak outer lines\n";
}

void PartPlateList::apply_heat_soak_to_plates()
{
    for (unsigned int i = 0; i < (unsigned int) m_plate_list.size(); ++i) {
        PartPlate *plate = m_plate_list[i];
        if (!plate)
            continue;

        Vec2d pos = compute_shape_position(i, m_plate_cols);
        plate->set_heat_soak_areas(group(plate->get_group_id()).heat_soak_areas, pos);
    }
}

void PartPlateList::set_heat_soak_areas(const Pointfs &heat_soak_areas)
{
    if (!heat_soak_areas.empty() &&
        (heat_soak_areas.size() < HEAT_SOAK_TOTAL_POINTS || heat_soak_areas.size() % HEAT_SOAK_POINTS_PER_RECT != 0))
        BOOST_LOG_TRIVIAL(warning) << "ignoring malformed bed_heat_soak_area with "
                                   << heat_soak_areas.size() << " points (expected a multiple of "
                                   << HEAT_SOAK_POINTS_PER_RECT << ", at least " << HEAT_SOAK_TOTAL_POINTS << ")";

    m_heat_soak_areas = heat_soak_areas;
    apply_heat_soak_to_plates();
    if (m_plater != nullptr)
        calc_heat_soak_lines();
}

int PartPlateList::get_cur_plate_soak_level() const
{
    if (m_plate_list.empty() || m_current_plate < 0 || m_current_plate >= (int) m_plate_list.size())
        return 0;

    return m_plate_list[m_current_plate]->get_heat_soak_level();
}

void PartPlateList::set_heat_soak_visible(bool visible)
{
    m_heat_soak_visible = visible;
}

bool PartPlateList::is_heat_soak_visible() const
{
    return m_heat_soak_visible;
}

void PartPlateList::calc_triangles_from_polygon(const ExPolygon &poly, GLModel &render_model){
    if (poly.empty()) {
        render_model.reset();
        return;
    }
    auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    render_model.reset();
    if (!render_model.init_model_from_poly(triangles, GROUND_Z)) {
        BOOST_LOG_TRIVIAL(error) << "fail";
    }
}

void PartPlateList::calc_gridlines(const ExPolygon &poly, const BoundingBox &pp_bbox)
{
    Polylines axes_lines, axes_lines_bolder;
    int       count = 0;
    for (coord_t x = pp_bbox.min(0); x <= pp_bbox.max(0); x += scale_(10.0)) {
        Polyline line;
        line.append(Point(x, pp_bbox.min(1)));
        line.append(Point(x, pp_bbox.max(1)));

        if ((count % 5) == 0)
            axes_lines_bolder.push_back(line);
        else
            axes_lines.push_back(line);
        count++;
    }
    count = 0;
    for (coord_t y = pp_bbox.min(1); y <= pp_bbox.max(1); y += scale_(10.0)) {
        Polyline line;
        line.append(Point(pp_bbox.min(0), y));
        line.append(Point(pp_bbox.max(0), y));
        axes_lines.push_back(line);

        if ((count % 5) == 0)
            axes_lines_bolder.push_back(line);
        else
            axes_lines.push_back(line);
        count++;
    }

    // clip with a slightly grown expolygon because our lines lay on the contours and may get erroneously clipped
    Lines gridlines        = to_lines(intersection_pl(axes_lines, offset(poly, (float) SCALED_EPSILON)));
    Lines gridlines_bolder = to_lines(intersection_pl(axes_lines_bolder, offset(poly, (float) SCALED_EPSILON)));

    // append bed contours
    Lines contour_lines = to_lines(poly);
    std::copy(contour_lines.begin(), contour_lines.end(), std::back_inserter(gridlines));

    m_gridlines.reset();
    if (!m_gridlines.init_model_from_lines(gridlines, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to create bed grid lines\n";
    m_gridlines_bolder.reset();
    if (!m_gridlines_bolder.init_model_from_lines(gridlines_bolder, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to create bed grid lines\n";
}

void PartPlateList::calc_vertex_for_number(int index, bool one_number, GLModel &gl_model)
{
    ExPolygon poly;
#if 0 // in the up area
	Vec2d& p = m_shape[2];
	float offset_x = one_number?PARTPLATE_TEXT_OFFSET_X1: PARTPLATE_TEXT_OFFSET_X2;

	poly.contour.append({ scale_(p(0) + PARTPLATE_ICON_GAP + offset_x), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP) - PARTPLATE_ICON_GAP - PARTPLATE_ICON_SIZE + PARTPLATE_TEXT_OFFSET_Y) });
	poly.contour.append({ scale_(p(0) + PARTPLATE_ICON_GAP + PARTPLATE_ICON_SIZE - offset_x), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP)- PARTPLATE_ICON_GAP - PARTPLATE_ICON_SIZE + PARTPLATE_TEXT_OFFSET_Y) });
	poly.contour.append({ scale_(p(0) + PARTPLATE_ICON_GAP + PARTPLATE_ICON_SIZE - offset_x), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP)- PARTPLATE_ICON_GAP - PARTPLATE_TEXT_OFFSET_Y)});
	poly.contour.append({ scale_(p(0) + PARTPLATE_ICON_GAP + offset_x), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP)- PARTPLATE_ICON_GAP - PARTPLATE_TEXT_OFFSET_Y) });
#else // in the bottom
    Vec2d &p        = m_shape[1];
    float  offset_x = one_number ? PARTPLATE_TEXT_OFFSET_X1 : PARTPLATE_TEXT_OFFSET_X2;
    auto   right_icon_offset_bed = m_plate_list.size() > 0 ? m_plate_list[0]->get_right_icon_offset_bed() : PARTPLATE_ICON_GAP_LEFT;
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + offset_x), scale_(p(1) + PARTPLATE_TEXT_OFFSET_Y)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + PARTPLATE_ICON_SIZE - offset_x), scale_(p(1) + PARTPLATE_TEXT_OFFSET_Y)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + PARTPLATE_ICON_SIZE - offset_x), scale_(p(1) + PARTPLATE_ICON_SIZE - PARTPLATE_TEXT_OFFSET_Y)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + offset_x), scale_(p(1) + PARTPLATE_ICON_SIZE - PARTPLATE_TEXT_OFFSET_Y)});
#endif
    auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    gl_model.reset();
    if (!gl_model.init_model_from_poly(triangles, GROUND_Z)) BOOST_LOG_TRIVIAL(error) << "Unable to create plate triangles\n";
}

void PartPlateList::calc_vertex_for_icons(int index, GLModel &gl_model)
{
    ExPolygon poly;
    Vec2d &   p = m_shape[2];
    auto      right_icon_offset_bed = m_plate_list.size() > 0 ? m_plate_list[0]->get_right_icon_offset_bed() : PARTPLATE_ICON_GAP_LEFT;
    poly.contour.append({scale_(p(0) + right_icon_offset_bed), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP_Y) - PARTPLATE_ICON_GAP_TOP - PARTPLATE_ICON_SIZE)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + PARTPLATE_ICON_SIZE), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP_Y) - PARTPLATE_ICON_GAP_TOP - PARTPLATE_ICON_SIZE)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed + PARTPLATE_ICON_SIZE), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP_Y) - PARTPLATE_ICON_GAP_TOP)});
    poly.contour.append({scale_(p(0) + right_icon_offset_bed), scale_(p(1) - index * (PARTPLATE_ICON_SIZE + PARTPLATE_ICON_GAP_Y) - PARTPLATE_ICON_GAP_TOP)});

    auto triangles = triangulate_expolygon_2f(poly, NORMALS_UP);
    gl_model.reset();
    if (!gl_model.init_model_from_poly(triangles, GROUND_Z))
		BOOST_LOG_TRIVIAL(error) << "Unable to generate geometry buffers for icons\n";
}

//compute the origin for printable plate with index i
Vec3d PartPlateList::compute_origin(int i, int cols)
{
	Vec3d origin;
	Vec2d pos = compute_shape_position(i, cols);
	origin    = Vec3d(pos.x(), pos.y(), 0);

	return origin;
}

//compute the origin for printable plate with index i using new width
Vec3d PartPlateList::compute_origin_using_new_size(int i, int new_width, int new_depth)
{
	Vec3d origin;
	int row, col;

	row = i / m_plate_cols;
	col = i % m_plate_cols;

	origin(0) = col * (new_width * (1. + LOGICAL_PART_PLATE_GAP));
	origin(1) = -row * (new_depth * (1. + LOGICAL_PART_PLATE_GAP));
	origin(2) = 0;

	return origin;
}


//compute the origin for printable plate with index i
Vec3d PartPlateList::compute_origin_for_unprintable()
{
	int max_count = m_plate_cols * m_plate_cols;
	if (m_plate_count == max_count)
		return compute_origin(max_count + m_plate_cols - 1, m_plate_cols + 1);
	else
		return compute_origin(m_plate_count, m_plate_cols);
}

//compute shape position
Vec2d PartPlateList::compute_shape_position(int index, int cols)
{
	if (has_mixed_groups())
		return compute_group_row_position(index);

	Vec2d pos;
	int row, col;

	row = index / cols;
	col = index % cols;

	pos(0) = col * plate_stride_x();
	pos(1) = -row * plate_stride_y();

	return pos;
}

//generate icon textures
void PartPlateList::generate_icon_textures()
{
	// use higher resolution images if graphic card and opengl version allow
	GLint max_tex_size = OpenGLManager::get_gl_info().get_max_tex_size(), icon_size = max_tex_size / 8;
	std::string path = resources_dir() + "/images/";
	std::string file_name;

	if (icon_size > 256)
		icon_size = 256;
	//if (m_del_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_close_dark.svg" : "plate_close.svg");
		if (!m_del_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_del_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_close_hover_dark.svg" : "plate_close_hover.svg");
		if (!m_del_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_del_ban_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_close_ban_dark.svg" : "plate_close_ban.svg");
		if (!m_del_ban_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_arrange_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_arrange_dark.svg" : "plate_arrange.svg");
		if (!m_arrange_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_arrange_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_arrange_hover_dark.svg" : "plate_arrange_hover.svg");
		if (!m_arrange_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_orient_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_orient_dark.svg" : "plate_orient.svg");
		if (!m_orient_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_orient_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_orient_hover_dark.svg" : "plate_orient_hover.svg");
		if (!m_orient_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_locked_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_locked_dark.svg" : "plate_locked.svg");
		if (!m_locked_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_locked_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_locked_hover_dark.svg" : "plate_locked_hover.svg");
		if (!m_locked_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_lockopen_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_unlocked_dark.svg" : "plate_unlocked.svg");
		if (!m_lockopen_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_lockopen_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_unlocked_hover_dark.svg" : "plate_unlocked_hover.svg");
		if (!m_lockopen_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_bedtype_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_settings_dark.svg" : "plate_settings.svg");
		if (!m_plate_settings_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	{
        file_name = path + (m_is_dark ? "plate_set_filament_map_dark.svg" : "plate_set_filament_map.svg");
        if (!m_plate_set_filament_map_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
            BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
        }
    }

	{
        file_name = path + (m_is_dark ? "plate_set_filament_map_hover_dark.svg" : "plate_set_filament_map_hover.svg");
        if (!m_plate_set_filament_map_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
            BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
        }
    }

	//if (m_bedtype_changed_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_settings_changed_dark.svg" : "plate_settings_changed.svg");
		if (!m_plate_settings_changed_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_bedtype_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_settings_hover_dark.svg" : "plate_settings_hover.svg");
		if (!m_plate_settings_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	//if (m_bedtype_changed_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_settings_changed_hover_dark.svg" : "plate_settings_changed_hover.svg");
		if (!m_plate_settings_changed_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	// if (m_plate_name_edit_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_name_edit_dark.svg" : "plate_name_edit.svg");
		if (!m_plate_name_edit_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
			BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		 }
	}
    // if (m_plate_name_edit_hovered_texture.get_id() == 0)
	{
		file_name = path + (m_is_dark ? "plate_name_edit_hover_dark.svg" : "plate_name_edit_hover.svg");
		if (!m_plate_name_edit_hovered_texture.load_from_svg_file(file_name, true, false, false, icon_size)) {
		BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
		}
	}

	auto is_font_suitable = [](std::string text_str, wxFont& font, int max_size) {
		wxMemoryDC memDC;
		wxCoord w, h;
		wxString msg(text_str);
		memDC.SetFont(font);
		memDC.GetMultiLineTextExtent(msg, &w, &h);
		if (w <= max_size)
			return true;
		else
			return false;;
	};
	wxFont* font = nullptr;
	std::string text_str = "01";
	int max_size = 32;
	if (is_font_suitable(text_str, Label::Head_24, max_size))
		font = &Label::Head_24;
	else if (is_font_suitable(text_str, Label::Head_20, max_size))
		font = &Label::Head_20;
	else if (is_font_suitable(text_str, Label::Head_18, max_size))
		font = &Label::Head_18;
	else if (is_font_suitable(text_str, Label::Head_16, max_size))
		font = &Label::Head_16;
	else if (is_font_suitable(text_str, Label::Head_14, max_size))
		font = &Label::Head_14;
	else
		font = &Label::Head_12;

	for (int i = 0; i < MAX_PLATE_COUNT; i++) {
		if (m_idx_textures[i].get_id() == 0) {
			//file_name = path + (boost::format("plate_%1%.svg") % (i + 1)).str();
			if ( i < 9 )
				file_name = std::string("0") + std::to_string(i+1);
			else
				file_name = std::to_string(i+1);
            wxColour NumberForeground(PlateTextureForeground[0], PlateTextureForeground[1], PlateTextureForeground[2], PlateTextureForeground[3]);
			if (!m_idx_textures[i].generate_from_text_string(file_name, *font, *wxBLACK, NumberForeground)) {
				BOOST_LOG_TRIVIAL(error) << boost::format("load file %1% failed") % file_name;
			}
		}
	}
}

void PartPlateList::release_icon_textures()
{
	m_logo_texture.reset();
	m_del_texture.reset();
	m_del_hovered_texture.reset();
	m_del_ban_texture.reset();
	m_arrange_texture.reset();
	m_arrange_hovered_texture.reset();
	m_orient_texture.reset();
	m_orient_hovered_texture.reset();
	m_locked_texture.reset();
	m_locked_hovered_texture.reset();
	m_lockopen_texture.reset();
	m_lockopen_hovered_texture.reset();
	m_plate_settings_texture.reset();
	m_plate_settings_hovered_texture.reset();
    m_plate_set_filament_map_texture.reset();
    m_plate_set_filament_map_hovered_texture.reset();
	m_plate_name_edit_texture.reset();
	m_plate_name_edit_hovered_texture.reset();
	for (int i = 0;i < MAX_PLATE_COUNT; i++) {
		m_idx_textures[i].reset();
	}
	//reset
	PartPlateList::is_load_bedtype_textures = false;
    PartPlateList::is_load_extruder_only_area_textures = false;
	PartPlateList::is_load_cali_texture = false;
	for (int i = 0; i < btCount; i++) {
		for (auto& part: bed_texture_info[i].parts) {
			if (part.texture) {
				part.texture->reset();
				delete part.texture;
			}
			if (part.vbo_id != 0) {
				glsafe(::glDeleteBuffers(1, &part.vbo_id));
				part.vbo_id = 0;
			}
			if (part.buffer) {
				delete part.buffer;
			}
		}
	}
    for (int i = 0; i < (unsigned char)ExtruderOnlyAreaType::btAreaCount; i++) {
        for (auto &part : extruder_only_area_info[i].parts) {
            if (part.texture) {
                part.texture->reset();
                delete part.texture;
            }
            if (part.vbo_id != 0) {
                glsafe(::glDeleteBuffers(1, &part.vbo_id));
                part.vbo_id = 0;
            }
            if (part.buffer) { delete part.buffer; }
        }
    }
}

Vec2d PartPlateList::get_machine_default_wipe_tower_pos() const
{
    // Per-printer normalized default (default_wipe_tower_pos), scaled to this plate's size.
    const DynamicPrintConfig &printer_cfg = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto [x, y] = get_wipe_tower_default_pos(printer_cfg, m_plate_width, m_plate_depth);
    return Vec2d((double) x, (double) y);
}

void PartPlateList::set_default_wipe_tower_pos_for_plate(int plate_idx, bool init_pos)
{
    DynamicConfig &     proj_cfg     = wxGetApp().preset_bundle->project_config;
    ConfigOptionFloats *wipe_tower_x = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_x");
    ConfigOptionFloats *wipe_tower_y = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_y");
    // Guard against UB when values is empty: front() on an empty vector is undefined.
    wipe_tower_x->values.resize(m_plate_list.size(), wipe_tower_x->values.empty() ? 0.0 : wipe_tower_x->values.front());
    wipe_tower_y->values.resize(m_plate_list.size(), wipe_tower_y->values.empty() ? 0.0 : wipe_tower_y->values.front());

    const Vec2d def = get_machine_default_wipe_tower_pos();
    float       x   = (float) def.x();
    float       y   = (float) def.y();

    PartPlate* part_plate = get_plate(plate_idx);
    Vec3d plate_origin = part_plate->get_origin();

    std::vector<int>   filament_maps = part_plate->get_real_filament_maps(proj_cfg);
    std::vector<int> f_volume_maps = part_plate->get_filament_volume_maps();
    if (f_volume_maps.empty()) {
        f_volume_maps = wxGetApp().preset_bundle->get_default_nozzle_volume_types_for_filaments(filament_maps);
    }
    DynamicPrintConfig full_config   = wxGetApp().preset_bundle->full_config(false, filament_maps, f_volume_maps);
    const DynamicPrintConfig &print_cfg = wxGetApp().preset_bundle->prints.get_edited_preset().config;

    float w = dynamic_cast<const ConfigOptionFloat*>(print_cfg.option("prime_tower_width"))->value;
    std::vector<double> v = dynamic_cast<const ConfigOptionFloats*>(full_config.option("filament_prime_volume"))->values;
	if (full_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value == pvmSaving) {
		for (auto& val : v)
			val = 15.f;
	}
    bool enable_wrapping = dynamic_cast<const ConfigOptionBool*>(full_config.option("enable_wrapping_detection"))->value;
    int nozzle_nums = wxGetApp().preset_bundle->get_printer_extruder_count();
    double wipe_vol = get_max_element(v);
    Vec3d wipe_tower_size = part_plate->estimate_wipe_tower_size(full_config, w, wipe_vol, nozzle_nums, init_pos ? 2 : 0, false, enable_wrapping);

    if (!init_pos && (is_approx(wipe_tower_size(0), 0.0) || is_approx(wipe_tower_size(1), 0.0))) {
        wipe_tower_size = part_plate->estimate_wipe_tower_size(full_config, w, wipe_vol, nozzle_nums, 2, false, enable_wrapping);
    }

    // Pull back into the same legal range dragging allows, then avoid forbidden regions.
    if (!is_approx(wipe_tower_size(0), 0.0) && !is_approx(wipe_tower_size(1), 0.0)) {
        std::vector<ForbiddenRect2d> forbidden;
        for (const BoundingBoxf3 &b : part_plate->get_exclude_areas())
            forbidden.push_back({b.min.x(), b.min.y(), b.max.x(), b.max.y()});
        if (enable_wrapping) {
            const Pointfs wrap_pts = get_wrapping_exclude_area();
            if (!wrap_pts.empty()) {
                BoundingBoxf wrap_bb(wrap_pts);
                forbidden.push_back({wrap_bb.min.x() + plate_origin(0), wrap_bb.min.y() + plate_origin(1),
                                     wrap_bb.max.x() + plate_origin(0), wrap_bb.max.y() + plate_origin(1)});
            }
        }
        float world_x = x + (float) plate_origin(0);
        float world_y = y + (float) plate_origin(1);
        wipe_tower_pullback_then_avoid(world_x, world_y, Vec2d(wipe_tower_size(0), wipe_tower_size(1)),
                                       part_plate->get_build_volume(true),
                                       wipe_tower_brim_width(print_cfg, wipe_tower_size.z()),
                                       wipe_tower_line_width(print_cfg), forbidden);
        x = world_x - (float) plate_origin(0);
        y = world_y - (float) plate_origin(1);
    }

    ConfigOptionFloat wt_x_opt(x);
    ConfigOptionFloat wt_y_opt(y);

    dynamic_cast<ConfigOptionFloats *>(proj_cfg.option("wipe_tower_x"))->set_at(&wt_x_opt, plate_idx, 0);
    dynamic_cast<ConfigOptionFloats *>(proj_cfg.option("wipe_tower_y"))->set_at(&wt_y_opt, plate_idx, 0);
}

//this may be happened after machine changed
void PartPlateList::reset_size(int width, int depth, int height, bool reload_objects, bool update_shapes)
{
	Vec3d origin1, origin2;

	BOOST_LOG_TRIVIAL(info) << boost::format("before size: plate_width %1%, plate_depth %2%, plate_height %3%") % m_plate_width % m_plate_depth % m_plate_height;
	BOOST_LOG_TRIVIAL(info) << boost::format("after size: plate_width %1%, plate_depth %2%, plate_height %3%") % width % depth % height;
	if ((m_plate_width != width) || (m_plate_depth != depth) || (m_plate_height != height))
	{
		m_plate_width = width;
		m_plate_depth = depth;
		m_plate_height = height;
		update_all_plates_pos_and_size(false, false, true);
		if (update_shapes) {
			set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
		}
		if (reload_objects)
			reload_all_objects();
		else
			clear(false, false, false, -1);
	}

	return;
}

//clear all the instances in the plate, but keep the plates
void PartPlateList::clear(bool delete_plates, bool release_print_list, bool except_locked, int plate_index)
{
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		if (except_locked && plate->is_locked())
			plate->clear(false);
		else if ((plate_index != -1) && (plate_index != i))
			plate->clear(false);
		else
			plate->clear();
		if (delete_plates)
			delete plate;
	}

	if (delete_plates)
	{
		//also delete print related to the plate
		m_plate_list.clear();
		m_current_plate = 0;
	}

	if (release_print_list)
	{
		for (std::map<int, PrintBase*>::iterator it = m_print_list.begin(); it != m_print_list.end(); ++it)
		{
			PrintBase* print = it->second;
			assert(print != NULL);

			delete print;
		}
		m_print_list.clear();
		for (std::map<int, GCodeResult*>::iterator it = m_gcode_result_list.begin(); it != m_gcode_result_list.end(); ++it)
		{
			GCodeResult* gcode = it->second;
			assert(gcode != NULL);

			delete gcode;
		}
		m_gcode_result_list.clear();
	}

	// Preserve virtual plate snapshot on in-place rebuilds; only wipe on full delete.
	if (delete_plates)
		unprintable_plate.clear();
}

//clear all the instances in the plate, and delete the plates, only keep the first default plate
void PartPlateList::reset(bool do_init)
{
	clear(true, false);

	//m_plate_list.clear();

	if (do_init) {
		init();
		m_plate_list[0]->set_filament_count(m_filament_count);
	}

	return;
}

//reset partplate to init states
void PartPlateList::reinit()
{
	clear(true, true);

	init();

	m_plate_list[0]->set_filament_count(m_filament_count);

	//reset plate 0's position
	Vec2d pos = compute_shape_position(0, m_plate_cols);
	m_plate_list[0]->set_shape(m_shape, m_exclude_areas, m_extruder_areas, m_extruder_heights, pos, m_height_to_lid, m_height_to_rod);
	m_plate_list[0]->set_heat_soak_areas(m_heat_soak_areas, pos);
	//reset unprintable plate's position
	Vec3d origin2 = compute_origin_for_unprintable();
	unprintable_plate.set_pos_and_size(origin2, m_plate_width, m_plate_depth, m_plate_height, false);
	//re-calc the bounding boxes
	calc_bounding_boxes();

    if (m_plater) {
        // In GUI mode
        set_default_wipe_tower_pos_for_plate(0, true);
    }

	return;
}

void PartPlateList::set_bed3d(Bed3D *_bed3d) {
	m_bed3d = _bed3d;
}

void PartPlateList::update_plates()
{
    update_all_plates_pos_and_size(true, false);
    //set_shapes(m_shape, m_exclude_areas, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
    set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
}

/*basic plate operations*/
//create an empty plate, and return its index
//these model instances which are not in any plates should not be affected also
int PartPlateList::create_plate(bool adjust_position)
{
	PartPlate* plate = NULL;
	Vec3d origin;
	int new_index;

	new_index = m_plate_list.size();
	if (new_index >= MAX_PLATES_COUNT)
		return -1;
	int cols = compute_colum_count(new_index + 1);
	int old_cols = compute_colum_count(new_index);

	origin = compute_origin(new_index, cols);
	plate = new PartPlate(this, origin, m_plate_width, m_plate_depth, m_plate_height, m_plater, m_model, true, printer_technology);
	assert(plate != NULL);
	plate->set_group_id(m_active_group);

	if (printer_technology == ptFFF)
	{
		Print* print = new Print();
		GCodeResult* gcode = new GCodeResult();
		m_print_list.emplace(m_print_index, print);
		m_gcode_result_list.emplace(m_print_index, gcode);
		plate->set_print(print, gcode, m_print_index);
		m_print_index++;
	}

	plate->set_filament_count(m_filament_count);

	plate->set_index(new_index);
	Vec2d pos = compute_shape_position(new_index, cols);
	plate->set_shape(m_shape, m_exclude_areas, m_extruder_areas, m_extruder_heights, pos, m_height_to_lid, m_height_to_rod);
	plate->set_heat_soak_areas(m_heat_soak_areas, pos);
	m_plate_list.emplace_back(plate);
	update_plate_cols();
	if (old_cols != cols)
	{
		BOOST_LOG_TRIVIAL(debug) << boost::format("old_cols %1% -> new_cols %2%") % old_cols % cols;
		//update the origin of each plate
		update_all_plates_pos_and_size(adjust_position, false);
		set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);

		if (m_plater) {
			Vec2d pos = compute_shape_position(m_current_plate, cols);
			m_plater->set_bed_position(pos);
		}
	}
	else
	{
		BOOST_LOG_TRIVIAL(debug) << boost::format("the same cols %1%") % old_cols;
		Vec3d origin2 = compute_origin_for_unprintable();
		// do_clear=false: relocating must not wipe inst_set used by reload_all_objects.
		unprintable_plate.set_pos_and_size(origin2, m_plate_width, m_plate_depth, m_plate_height, false, false);

		//update bounding_boxes
		calc_bounding_boxes();
	}

	// A plate that starts a new line in its printer group pushes the groups below it down.
	if (has_mixed_groups()) {
		bool moved = false;
		for (int i = 0; i < (int) m_plate_list.size() && !moved; ++i) {
			const Vec2d expected = compute_shape_position(i, m_plate_cols);
			const Vec3d current  = m_plate_list[i]->get_origin();
			moved = std::abs(expected.x() - current.x()) > EPSILON || std::abs(expected.y() - current.y()) > EPSILON;
		}
		if (moved)
			relayout_plates();
	}

	// update wipe tower config
	if (m_plater) {
		// In GUI mode
        set_default_wipe_tower_pos_for_plate(new_index, true);
	}

	unprintable_plate.set_index(new_index+1);

	//reload all objects here
	if (adjust_position)
		construct_objects_list_for_new_plate(new_index);

	if (m_plater) {
		// In GUI mode
		wxGetApp().obj_list()->on_plate_added(plate);
	}

	BOOST_LOG_TRIVIAL(debug) << boost::format("created a new plate %1%") % new_index;
	return new_index;
}

//destroy print's objects and results
int PartPlateList::destroy_print(int print_index)
{
	int result = 0;

	if (print_index >= 0)
	{
		std::map<int, PrintBase*>::iterator it = m_print_list.find(print_index);
		if (it != m_print_list.end())
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("delete Print %1% for print_index %2%") % it->second % print_index;
			delete it->second;
			m_print_list.erase(it);
		}
		else
		{
			BOOST_LOG_TRIVIAL(warning) << boost::format("can not find Print for print_index %1%") % print_index;
			result = -1;
		}
		std::map<int, GCodeResult*>::iterator it2 = m_gcode_result_list.find(print_index);
		if (it2 != m_gcode_result_list.end())
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("delete GCodeResult %1% for print_index %2%") % it2->second % print_index;
			delete it2->second;
			m_gcode_result_list.erase(it2);
		}
		else
		{
			BOOST_LOG_TRIVIAL(warning) << boost::format("can not find GCodeResult for print_index %1%") % print_index;
			result = -1;
		}
	}

	return result;
}

void PartPlateList::add_plate() {
    if (m_plater) m_plater->take_snapshot("add partplate");
    create_plate();
    int new_plate = get_plate_count() - 1;
    select_plate(new_plate);
    update_plate_trans(get_plate_count());
}

//delete a plate by index
//keep its instance at origin position and add them into next plate if have
//update the plate index and position after it
int PartPlateList::delete_plate(int index)
{
	int ret = 0;
	PartPlate* plate = NULL;

	BOOST_LOG_TRIVIAL(debug) << boost::format("delete plate %1%, count %2%") % index % m_plate_list.size();
	if (index >= m_plate_list.size())
	{
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not find plate");
		return -1;
	}
	if (m_plate_list.size() <= 1)
	{
		BOOST_LOG_TRIVIAL(warning) << boost::format("only one plate left, can not delete");
		return -1;
	}

	plate = m_plate_list[index];
	if (index != plate->get_index())
	{
		BOOST_LOG_TRIVIAL(warning) << boost::format("plate %1%, has an invalid index %2%") % index % plate->get_index();
		return -1;
	}

	if (m_plater) {
		// In GUI mode
		// BBS: add wipe tower logic
		DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
		ConfigOptionFloats* wipe_tower_x = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_x");
		ConfigOptionFloats* wipe_tower_y = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_y");
		// wipe_tower_x and wip_tower_y may be less than plate count in the following case:
		// 1. wipe_tower is enabled after creating new plates
		// 2. wipe tower is not enabled
		if (index < wipe_tower_x->values.size())
			wipe_tower_x->values.erase(wipe_tower_x->values.begin() + index);
		if (index < wipe_tower_y->values.size())
			wipe_tower_y->values.erase(wipe_tower_y->values.begin() + index);
	}

	int cols = compute_colum_count(m_plate_list.size() - 1);
	int old_cols = compute_colum_count(m_plate_list.size());

	m_plate_list.erase(m_plate_list.begin() + index);
	update_plate_cols();
	//update this plate
	//move this plate's instance to the end
	Vec3d current_origin;
	current_origin = compute_origin_for_unprintable();
	place_plate(plate, current_origin, true);

	//update the plates after it
	for (unsigned int i = index; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		plate->set_index(i);
		Vec3d origin = compute_origin(i, m_plate_cols);
		place_plate(plate, origin, true);

		//update render shapes
		Vec2d pos = compute_shape_position(i, m_plate_cols);
		shape_plate(plate, pos);
	}

	//update current_plate if delete current
	if (m_current_plate == index && index == 0) {
		select_plate(0);
	}
	else if (m_current_plate >= index) {
		select_plate(m_current_plate - 1);
	}
	else {
		//delete the plate behind current, just need to update the position of Bed3D
		Vec2d pos = compute_shape_position(m_current_plate, m_plate_cols);
		if (m_plater)
			m_plater->set_bed_position(pos);
	}

	unprintable_plate.set_index(m_plate_list.size());

	if (old_cols != cols)
	{
		//update the origin of each plate
		update_all_plates_pos_and_size();
		set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
	}
	else
	{
		//update the position of the unprintable plate
		Vec3d origin2 = compute_origin_for_unprintable();
		unprintable_plate.set_pos_and_size(origin2, m_plate_width, m_plate_depth, m_plate_height, true);

		//update bounding_boxes
		calc_bounding_boxes();
	}

	plate->move_instances_to(*(m_plate_list[m_plate_list.size()-1]), unprintable_plate);
	//destroy the print object
	int print_index;
	plate->get_print(nullptr, nullptr, &print_index);
	destroy_print(print_index);

	delete plate;
    update_plate_trans(get_plate_count());
    update_group_layout();
    // FIX: context of BackgroundSliceProcess and gcode preview need to be updated before ObjectList::reload_all_plates().
#if 0
	if (m_plater != nullptr) {
		// In GUI mode
		wxGetApp().obj_list()->reload_all_plates();
	}
#endif
	return ret;
}

void PartPlateList::delete_selected_plate()
{
	delete_plate(m_current_plate);
}

bool PartPlateList::check_all_plate_local_bed_type(const std::vector<BedType> &cur_bed_types)
{
    std::string bed_type_key = "curr_bed_type";
    bool        is_ok        = true;
    for (int i = 0; i < m_plate_list.size(); i++) {
        PartPlate *plate = m_plate_list[i];
        if (plate->config()  && plate->config()->has(bed_type_key)) {
            BedType bed_type = plate->config()->opt_enum<BedType>(bed_type_key);
            if (bed_type == BedType::btDefault)
                continue;
            bool    find     = false;
            for (auto tmp_type : cur_bed_types) {
                if (bed_type == tmp_type) {
                    find = true;
                    break;
                }
            }
            if (!find) {
                plate->set_bed_type(BedType::btDefault);
                is_ok = false;
            }
        }
    }
    return is_ok;
}

//get a plate pointer by index
PartPlate* PartPlateList::get_plate(int index)
{
	PartPlate* plate = NULL;

	if (index >= m_plate_list.size() || index < 0)
	{
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not find index %1%, size %2%") % index % m_plate_list.size();
		return NULL;
	}

	plate = m_plate_list[index];
	assert(plate != NULL);

	return plate;
}

PartPlate* PartPlateList::get_selected_plate()
{
	if (m_current_plate < 0 || m_current_plate >= m_plate_list.size()) {
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not find m_current_plate  %1%, size %2%") % m_current_plate % m_plate_list.size();
		return NULL;
	}
	return m_plate_list[m_current_plate];
}

std::vector<PartPlate*> PartPlateList::get_nonempty_plate_list()
{
	std::vector<PartPlate*> nonempty_plate_list;
	for (auto plate : m_plate_list){
		if (plate->get_extruders().size() != 0) {
			nonempty_plate_list.push_back(plate);
		}
	}
	return nonempty_plate_list;
}

std::vector<const GCodeProcessorResult*> PartPlateList::get_nonempty_plates_slice_results() {
	std::vector<const GCodeProcessorResult*> nonempty_plates_slice_result;
	for (auto plate : get_nonempty_plate_list()) {
		nonempty_plates_slice_result.push_back(plate->get_slice_result());
	}
	return nonempty_plates_slice_result;
}

std::set<int> PartPlateList::get_extruders(bool conside_custom_gcode) const
{
    int plate_count = get_plate_count();
    std::set<int> extruder_ids;

    for (size_t i = 0; i < plate_count; i++) {
        auto plate_extruders = m_plate_list[i]->get_extruders(conside_custom_gcode);
        extruder_ids.insert(plate_extruders.begin(), plate_extruders.end());
    }

    return extruder_ids;
}


//select plate
int PartPlateList::select_plate(int index)
{
	const std::lock_guard<std::mutex> local_lock(m_plates_mutex);
	if (m_plate_list.empty() || index >= m_plate_list.size()) {
		return -1;
	}

	// BBS: erase unnecessary snapshot
	if (get_curr_plate_index() != index && m_intialized) {
		if (m_plater)
			m_plater->take_snapshot("select partplate!");
	}

	std::vector<PartPlate *>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		(*it)->set_unselected();
	}

	m_current_plate = index;
	m_plate_list[m_current_plate]->set_selected();
	activate_current_plate_group();

    update_plate_trans(get_plate_count());
	//BBS
	if(m_model)
		m_model->curr_plate_index = index;

	//BBS update bed origin
	if (m_intialized && m_plater) {
		Vec2d pos = compute_shape_position(index, m_plate_cols);
        m_plater->set_bed_position(pos);
		m_plater->on_plate_layout_changed();
		//wxQueueEvent(m_plater, new SimpleEvent(EVT_GLCANVAS_PLATE_SELECT));
	}

	return 0;
}

void PartPlateList::set_hover_id(int id)
{
	int index = id / PartPlate::GRABBER_COUNT;
	int sub_hover_id = id % PartPlate::GRABBER_COUNT;
	m_plate_list[index]->set_hover_id(sub_hover_id);
}

void PartPlateList::reset_hover_id()
{
	const std::lock_guard<std::mutex> local_lock(m_plates_mutex);
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		(*it)->set_hover_id(-1);
	}
}

bool PartPlateList::intersects(const BoundingBoxf3& bb)
{
	bool result = false;
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		if ((*it)->intersects(bb)) {
			result = true;
		}
	}
	return result;
}

bool PartPlateList::contains(const BoundingBoxf3& bb)
{
	bool result = false;
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		if ((*it)->contains(bb)) {
			result = true;
		}
	}
	return result;
}

double PartPlateList::plate_stride_x()
{
	//const auto plate_shape = Slic3r::Polygon::new_scale(m_shape);
	//double plate_width = plate_shape.bounding_box().size().x();
	//return unscaled<double>((1. + LOGICAL_PART_PLATE_GAP) * plate_width);
	// one grid for all printer groups: a cell fits the largest bed that is in use
	int width = m_plate_width;
	for (const auto &g : m_groups)
		if (g->id != m_active_group && get_group_plate_count(g->id) > 0)
			width = std::max(width, g->width);
	return width * (1. + LOGICAL_PART_PLATE_GAP);
}

double PartPlateList::plate_stride_y()
{
	//const auto plate_shape = Slic3r::Polygon::new_scale(m_shape);
	//double plate_depth = plate_shape.bounding_box().size().y();
	//return unscaled<double>((1. + LOGICAL_PART_PLATE_GAP) * plate_depth);
	int depth = m_plate_depth;
	for (const auto &g : m_groups)
		if (g->id != m_active_group && get_group_plate_count(g->id) > 0)
			depth = std::max(depth, g->depth);
	return depth * (1. + LOGICAL_PART_PLATE_GAP);
}

//get the plate counts, not including the invalid plate
int PartPlateList::get_plate_count() const
{
	int ret = 0;

	ret = m_plate_list.size();

	return ret;
}

/* printer groups */

// Makes a group the active one for the list members while it is alive, e.g. to draw a plate
// of that group. Plates are not touched.
struct PartPlateList::GroupScope
{
    PartPlateList *list;
    int            previous;
    GroupScope(PartPlateList *l, int group_id) : list(l), previous(l->m_active_group) { list->switch_group_members(group_id); }
    ~GroupScope() { list->switch_group_members(previous); }
};

PlateGroup *PartPlateList::find_group(int group_id)
{
    for (auto &g : m_groups)
        if (g->id == group_id)
            return g.get();
    return nullptr;
}

std::vector<int> PartPlateList::get_group_ids() const
{
    std::vector<int> ids;
    for (const auto &g : m_groups)
        ids.push_back(g->id);
    if (std::find(ids.begin(), ids.end(), m_active_group) == ids.end())
        ids.push_back(m_active_group);
    std::sort(ids.begin(), ids.end());
    return ids;
}

int PartPlateList::get_group_plate_count(int group_id) const
{
    int count = 0;
    for (const PartPlate *plate : m_plate_list)
        if (plate->get_group_id() == group_id)
            ++count;
    return count;
}

bool PartPlateList::has_mixed_groups()
{
    if (m_groups.size() < 2)
        return false;
    for (const PartPlate *plate : m_plate_list)
        if (plate->get_group_id() != m_active_group && find_group(plate->get_group_id()) != nullptr)
            return true;
    return false;
}

void PartPlateList::store_active_group()
{
    PlateGroup *g = find_group(m_active_group);
    if (g == nullptr) {
        m_groups.emplace_back(new PlateGroup());
        g     = m_groups.back().get();
        g->id = m_active_group;
    }
    g->width                  = m_plate_width;
    g->depth                  = m_plate_depth;
    g->height                 = m_plate_height;
    g->height_to_lid          = m_height_to_lid;
    g->height_to_rod          = m_height_to_rod;
    g->shape                  = m_shape;
    g->exclude_areas          = m_exclude_areas;
    g->wrapping_exclude_areas = m_wrapping_exclude_areas;
    g->heat_soak_areas        = m_heat_soak_areas;
    g->extruder_areas         = m_extruder_areas;
    g->extruder_heights       = m_extruder_heights;
    g->logo_texture_filename  = m_logo_texture_filename;
}

const PlateGroup &PartPlateList::group(int group_id)
{
    store_active_group();
    PlateGroup *g = find_group(group_id);
    return g != nullptr ? *g : *find_group(m_active_group);
}

void PartPlateList::swap_group_models(PlateGroup &g)
{
    std::swap(m_print_polygon, g.print_polygon);
    m_triangles.swap(g.triangles);
    m_exclude_triangles.swap(g.exclude_triangles);
    m_wrapping_detection_triangles.swap(g.wrapping_detection_triangles);
    m_heat_soak_inner_lines.swap(g.heat_soak_inner_lines);
    m_heat_soak_outer_lines.swap(g.heat_soak_outer_lines);
    m_gridlines.swap(g.gridlines);
    m_gridlines_bolder.swap(g.gridlines_bolder);
    m_del_icon.swap(g.del_icon);
    m_arrange_icon.swap(g.arrange_icon);
    m_orient_icon.swap(g.orient_icon);
    m_lock_icon.swap(g.lock_icon);
    m_plate_settings_icon.swap(g.plate_settings_icon);
    m_plate_filament_map_icon.swap(g.plate_filament_map_icon);
    m_plate_idx_icon.swap(g.plate_idx_icon);
}

void PartPlateList::switch_group_members(int group_id)
{
    if (group_id == m_active_group)
        return;
    PlateGroup *next = find_group(group_id);
    if (next == nullptr)
        return;

    store_active_group();
    swap_group_models(*find_group(m_active_group)); // the models of the list go to the group that was active
    m_active_group = group_id;
    swap_group_models(*next);                       // and the stored ones of the next group take their place

    m_plate_width            = next->width;
    m_plate_depth            = next->depth;
    m_plate_height           = next->height;
    m_height_to_lid          = next->height_to_lid;
    m_height_to_rod          = next->height_to_rod;
    m_shape                  = next->shape;
    m_exclude_areas          = next->exclude_areas;
    m_wrapping_exclude_areas = next->wrapping_exclude_areas;
    m_heat_soak_areas        = next->heat_soak_areas;
    m_extruder_areas         = next->extruder_areas;
    m_extruder_heights       = next->extruder_heights;
    m_logo_texture_filename  = next->logo_texture_filename;
}

void PartPlateList::place_plate(PartPlate *plate, const Vec3d &origin, bool with_instance_move, bool do_clear)
{
    const PlateGroup &g = group(plate->get_group_id());
    Vec3d             plate_origin = origin;
    plate->set_pos_and_size(plate_origin, g.width, g.depth, g.height, with_instance_move, do_clear);
}

void PartPlateList::shape_plate(PartPlate *plate, const Vec2d &pos)
{
    // the plate reads list members while it builds its shape, so they have to be the ones of its group
    GroupScope group_scope(this, plate->get_group_id());
    plate->set_shape(m_shape, m_exclude_areas, m_extruder_areas, m_extruder_heights, pos, m_height_to_lid, m_height_to_rod);
    plate->set_heat_soak_areas(m_heat_soak_areas, pos);
}

void PartPlateList::relayout_plates()
{
    m_layout_stride = Vec2d(plate_stride_x(), plate_stride_y());
    update_all_plates_pos_and_size(true, false);
    set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
    if (m_plater) {
        Vec2d pos = compute_shape_position(m_current_plate, m_plate_cols);
        m_plater->set_bed_position(pos);
    }
}

int PartPlateList::create_group()
{
    store_active_group();
    const PlateGroup &active = *find_group(m_active_group);

    int id = 0;
    for (const auto &g : m_groups)
        id = std::max(id, g->id + 1);

    // the render models are not copied, they are built when the group gets its first plate
    auto g                    = std::make_unique<PlateGroup>();
    g->id                     = id;
    g->width                  = active.width;
    g->depth                  = active.depth;
    g->height                 = active.height;
    g->height_to_lid          = active.height_to_lid;
    g->height_to_rod          = active.height_to_rod;
    g->shape                  = active.shape;
    g->exclude_areas          = active.exclude_areas;
    g->wrapping_exclude_areas = active.wrapping_exclude_areas;
    g->heat_soak_areas        = active.heat_soak_areas;
    g->extruder_areas         = active.extruder_areas;
    g->extruder_heights       = active.extruder_heights;
    g->logo_texture_filename  = active.logo_texture_filename;
    g->name                   = active.name;
    g->bed_overhang_min       = active.bed_overhang_min;
    g->bed_overhang_max       = active.bed_overhang_max;
    m_groups.emplace_back(std::move(g));
    return id;
}

void PartPlateList::set_plate_group(int plate_index, int group_id)
{
    if (plate_index < 0 || plate_index >= (int) m_plate_list.size() || find_group(group_id) == nullptr)
        return;
    PartPlate *plate = m_plate_list[plate_index];
    if (plate->get_group_id() == group_id)
        return;

    plate->set_group_id(group_id);
    plate->update_slice_result_valid_state(false);
    if (plate_index == m_current_plate)
        activate_current_plate_group();
    else if (m_plater) {
        GroupScope group_scope(this, group_id);
        if (!m_triangles.is_initialized())
            build_shape_models();
    }
    // every group has a block of its own, so this moves plates. Their objects move with them.
    relayout_plates();
}

bool PartPlateList::activate_current_plate_group()
{
    if (m_current_plate < 0 || m_current_plate >= (int) m_plate_list.size())
        return false;
    PartPlate *plate = m_plate_list[m_current_plate];
    if (find_group(plate->get_group_id()) == nullptr) {
        // e.g. the group was removed and an undo brought the plate back
        plate->set_group_id(m_active_group);
        return false;
    }
    if (plate->get_group_id() == m_active_group)
        return false;

    switch_group_members(plate->get_group_id());
    // the bed type textures belong to the printer model
    is_load_bedtype_textures            = false;
    is_load_extruder_only_area_textures = false;
    Vec3d origin = compute_origin_for_unprintable();
    unprintable_plate.set_pos_and_size(origin, m_plate_width, m_plate_depth, m_plate_height, false, false);
    return true;
}

int PartPlateList::plate_group_id(const PartPlate *plate)
{
    return find_group(plate->get_group_id()) != nullptr ? plate->get_group_id() : m_active_group;
}

void PartPlateList::set_group_name(int group_id, const std::string &name)
{
    store_active_group();
    if (PlateGroup *g = find_group(group_id))
        g->name = name;
}

// The plates of a group fill lines of up to PRINTER_GROUP_MAX_COLS plates. Larger groups grow like the
// stock grid (as many columns as lines), so a group never gets much taller than it is wide.
static int printer_group_cols(int plate_count)
{
    return std::max(compute_colum_count(plate_count), std::min(plate_count, PRINTER_GROUP_MAX_COLS));
}

Vec2d PartPlateList::compute_group_row_position(int index)
{
    // the blocks follow the order in which the groups appear in the plate list
    std::vector<int> blocks;
    std::vector<int> counts;
    for (const PartPlate *plate : m_plate_list) {
        const int  id = plate_group_id(plate);
        const auto it = std::find(blocks.begin(), blocks.end(), id);
        if (it == blocks.end()) {
            blocks.push_back(id);
            counts.push_back(1);
        } else
            ++counts[it - blocks.begin()];
    }

    int group_id = m_active_group;
    int slot     = 0; // position of the plate among the plates of its group
    if (index >= 0 && index < (int) m_plate_list.size()) {
        group_id = plate_group_id(m_plate_list[index]);
        for (int i = 0; i < index; ++i)
            if (plate_group_id(m_plate_list[i]) == group_id)
                ++slot;
    } else {
        // a plate that does not exist yet (or the unprintable one) comes after the plates of the active group
        for (const PartPlate *plate : m_plate_list)
            if (plate_group_id(plate) == group_id)
                ++slot;
        slot += std::max(0, index - (int) m_plate_list.size());
    }

    double y = 0.;
    for (size_t block = 0; block < blocks.size(); ++block) {
        const PlateGroup &g        = group(blocks[block]);
        const double      stride_x = g.width * (1. + LOGICAL_PART_PLATE_GAP);
        const double      stride_y = g.depth * (1. + LOGICAL_PART_PLATE_GAP);
        if (block > 0)
            y -= stride_y + PRINTER_GROUP_ROW_GAP;
        if (blocks[block] == group_id) {
            const int cols = printer_group_cols(std::max(counts[block], slot + 1));
            return Vec2d((slot % cols) * stride_x, y - (slot / cols) * stride_y);
        }
        const int cols = printer_group_cols(counts[block]);
        y -= ((counts[block] - 1) / cols) * stride_y;
    }
    return Vec2d(slot * m_plate_width * (1. + LOGICAL_PART_PLATE_GAP), y);
}

// A frame around the plates of every printer group and the name of its printer above it.
void PartPlateList::render_group_frames()
{
    if (!has_mixed_groups())
        return;
    store_active_group();

    // The bed model is larger than the printable area. It is only known for the printer that is
    // loaded, so the active group remembers by how much.
    if (PlateGroup *active_group = find_group(m_active_group)) {
        BoundingBoxf3 bed_box;
        if (m_current_plate >= 0 && m_current_plate < (int) m_plate_list.size() && m_plate_list[m_current_plate]->calc_bed_3d_boundingbox(bed_box)) {
            const Vec2d overhang_min(-bed_box.min.x(), -bed_box.min.y());
            const Vec2d overhang_max(bed_box.max.x() - m_plate_width, bed_box.max.y() - m_plate_depth);
            // While the presets of a group are being loaded the bed model can still be the one of the
            // previous printer. A model that is smaller than the plate or much larger is not this printer's.
            const double limit = 60.;
            if (overhang_min.minCoeff() > -1. && overhang_max.minCoeff() > -1. && overhang_min.maxCoeff() < limit && overhang_max.maxCoeff() < limit) {
                active_group->bed_overhang_min = overhang_min.cwiseMax(Vec2d::Zero());
                active_group->bed_overhang_max = overhang_max.cwiseMax(Vec2d::Zero());
            }
        }
    }

    const Camera     &camera   = wxGetApp().plater()->get_camera();
    const Transform3d view_mat = camera.get_view_matrix();
    const Transform3d proj_mat = camera.get_projection_matrix();
    const auto       &ogl      = wxGetApp().get_opengl_manager();

    for (const auto &g : m_groups) {
        BoundingBoxf box;
        for (PartPlate *plate : m_plate_list)
            if (plate_group_id(plate) == g->id) {
                const BoundingBoxf3 plate_box = plate->get_plate_box();
                box.merge(Vec2d(plate_box.min.x(), plate_box.min.y()));
                box.merge(Vec2d(plate_box.max.x(), plate_box.max.y()));
            }
        if (!box.defined)
            continue;
        box.min -= Vec2d(PRINTER_GROUP_FRAME_LEFT, PRINTER_GROUP_FRAME_BOTTOM) + g->bed_overhang_min;
        box.max += Vec2d(PRINTER_GROUP_FRAME_RIGHT, PRINTER_GROUP_FRAME_TOP) + g->bed_overhang_max;
        const bool active = g->id == m_active_group;

        // frame: a rectangle with rounded corners
        const std::string frame_key = (boost::format("%1% %2% %3% %4%") % box.min.x() % box.min.y() % box.max.x() % box.max.y()).str();
        if (frame_key != g->frame_key || !g->frame.is_initialized()) {
            const double r = PRINTER_GROUP_FRAME_RADIUS;
            const Vec2d  centers[4] = {{box.max.x() - r, box.max.y() - r}, {box.min.x() + r, box.max.y() - r},
                                       {box.min.x() + r, box.min.y() + r}, {box.max.x() - r, box.min.y() + r}};
            Polygon      outline;
            for (int corner = 0; corner < 4; ++corner)
                for (int step = 0; step <= 8; ++step) {
                    const double angle = (corner + step / 8.) * M_PI / 2.;
                    outline.points.emplace_back(scale_(centers[corner].x() + r * std::cos(angle)), scale_(centers[corner].y() + r * std::sin(angle)));
                }
            g->frame.reset();
            g->frame.init_model_from_lines(to_lines(outline), GROUND_Z);
            g->frame_key = frame_key;
        }
        {
            const auto &shader = wxGetApp().get_shader("flat");
            wxGetApp().bind_shader(shader);
            shader->set_uniform("view_model_matrix", view_mat);
            shader->set_uniform("projection_matrix", proj_mat);
            ogl->set_line_width((active ? 3.0f : 1.5f) * m_scale_factor);
            g->frame.set_color(active ? ColorRGBA{0.0f, 0.68f, 0.26f, 1.0f} : ColorRGBA{0.55f, 0.55f, 0.55f, 0.8f});
            g->frame.render_geometry();
            wxGetApp().unbind_shader();
        }

        // label: the printer of the group, above the left end of the frame
        const std::string text      = g->name.empty() ? (boost::format("Printer %1%") % (g->id + 1)).str() : g->name;
        const std::string label_key = text + (active ? "|1|" : "|0|") + frame_key;
        if (label_key != g->label_key || !g->label.is_initialized()) {
            g->label_key = label_key;
            g->label.reset();
            g->label_texture.reset();
            const wxColour foreground = active ? wxColour(0x00, 0xae, 0x42) : wxColour(0xa0, 0xa0, 0xa0);
            if (g->label_texture.generate_from_text_string(text, Label::Head_32, *wxBLACK, foreground) && g->label_texture.get_height() > 0) {
                const double h = PRINTER_GROUP_LABEL_HEIGHT;
                const double w = h * g->label_texture.get_width() / g->label_texture.get_height();
                const Vec2d  p(box.min.x() + PRINTER_GROUP_FRAME_RADIUS, box.max.y() + 3.);
                ExPolygon    poly;
                poly.contour.append({scale_(p.x()), scale_(p.y())});
                poly.contour.append({scale_(p.x() + w), scale_(p.y())});
                poly.contour.append({scale_(p.x() + w), scale_(p.y() + h)});
                poly.contour.append({scale_(p.x()), scale_(p.y() + h)});
                g->label.init_model_from_poly(triangulate_expolygon_2f(poly, NORMALS_UP), GROUND_Z);
            }
        }
        if (g->label.is_initialized()) {
            const auto &shader = wxGetApp().get_shader("printbed");
            wxGetApp().bind_shader(shader);
            shader->set_uniform("view_model_matrix", view_mat);
            shader->set_uniform("projection_matrix", proj_mat);
            shader->set_uniform("svg_source", 0);
            shader->set_uniform("transparent_background", 0);
            glsafe(::glActiveTexture(GL_TEXTURE0 + 0));
            glsafe(::glBindTexture(GL_TEXTURE_2D, (GLuint) g->label_texture.get_id()));
            g->label.render_geometry();
            glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            wxGetApp().unbind_shader();
        }
    }
}

void PartPlateList::update_group_layout()
{
    // A group that lost its last plate stays (an undo can bring the plate back), it only loses its place in the layout.
    const Vec2d stride(plate_stride_x(), plate_stride_y());
    if (m_groups.size() > 1 || stride != m_layout_stride)
        relayout_plates();
}


//update the plate cols due to plate count change
void PartPlateList::update_plate_cols()
{
	m_plate_count = m_plate_list.size();

	m_plate_cols = compute_colum_count(m_plate_count);
	BOOST_LOG_TRIVIAL(info) << boost::format("m_plate_count %1%, m_plate_cols change to %2%") % m_plate_count % m_plate_cols;
	return;
}

void PartPlateList::update_all_plates_pos_and_size(bool adjust_position, bool with_unprintable_move, bool switch_plate_type, bool do_clear)
{
	Vec3d origin1, origin2;
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		//compute origin1 for PartPlate
		origin1 = compute_origin(i, m_plate_cols);
		place_plate(plate, origin1, adjust_position, do_clear);
	}

	origin2 = compute_origin_for_unprintable();
	// do_clear=false: only reload_all_objects is allowed to rebuild inst_set.
	unprintable_plate.set_pos_and_size(origin2, m_plate_width, m_plate_depth, m_plate_height, with_unprintable_move, false);
}

//move the plate to position index
int PartPlateList::move_plate_to_index(int old_index, int new_index)
{
	int ret = 0, delta;
	Vec3d origin;


	if (old_index == new_index)
	{
		BOOST_LOG_TRIVIAL(warning) << boost::format("should not happen, the same index %1%") % old_index;
		return -1;
	}

	if (old_index < new_index)
	{
		delta = 1;
	}
	else
	{
		delta = -1;
	}

	PartPlate* plate = m_plate_list[old_index];
	//update the plates between old_index and new_index
	for (unsigned int i = (unsigned int)old_index; i != (unsigned int)new_index; i = i + delta)
	{
		m_plate_list[i] = m_plate_list[i + delta];
		m_plate_list[i]->set_index(i);

		origin = compute_origin(i, m_plate_cols);
		m_plate_list[i]->set_pos_and_size(origin, m_plate_width, m_plate_depth, m_plate_height, true);
	}
	origin = compute_origin(new_index, m_plate_cols);
	m_plate_list[new_index] = plate;
	plate->set_index(new_index);
	plate->set_pos_and_size(origin, m_plate_width, m_plate_depth, m_plate_height, true);

	//update the new plate index
	m_current_plate = new_index;

	return ret;
}

//lock plate
int PartPlateList::lock_plate(int index, bool state)
{
	int ret = 0;
	PartPlate* plate = NULL;

	plate = get_plate(index);
	if (!plate)
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("can not get plate for index %1%, size %2%") % index % m_plate_list.size();
		return -1;
	}
	BOOST_LOG_TRIVIAL(info) << boost::format("lock plate %1%, to state %2%") % index % state;

	plate->lock(state);

	return ret;
}

//find plate by print index, return -1 if not found
int PartPlateList::find_plate_by_print_index(int print_index)
{
	int plate_index = -1;

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];

		if (plate->m_print_index == print_index)
		{
			plate_index = i;
			break;
		}
	}

	return plate_index;
}

/*instance related operations*/
//find instance in which plate, return -1 when not found
//this function only judges whether it is intersect with plate
int PartPlateList::find_instance(int obj_id, int instance_id)
{
	int ret = -1;

	//update the plates after it
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		if (plate->contain_instance(obj_id, instance_id))
			return i;
	}

	//return -1 for not found
	return ret;
}

/*instance related operations*/
//find instance in which plate, return -1 when not found
//this function only judges whether it is intersect with plate
int PartPlateList::find_instance(BoundingBoxf3& bounding_box)
{
	int ret = -1;

	//update the plates after it
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		if (plate->intersects(bounding_box))
			return i;
	}

	//return -1 for not found
	return ret;
}

//this function not only judges whether it is intersect with plate, but also judges whether it is fully included in plate
//returns -1 when can not find any plate
int PartPlateList::find_instance_belongs(int obj_id, int instance_id)
{
	int ret = -1;

	//update the plates after it
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		if (plate->contain_instance_totally(obj_id, instance_id))
			return i;
	}

	//return -1 for not found
	return ret;
}

//notify instance's update, need to refresh the instance in plates
//newly added or modified
int PartPlateList::notify_instance_update(int obj_id, int instance_id, bool is_new)
{
	int ret = 0, index;
	PartPlate* plate = NULL;
	ModelObject* object = NULL;

	struct HeatSoakNotifyGuard
	{
		PartPlateList *self;
		~HeatSoakNotifyGuard()
		{
			if (self && self->m_plater)
				self->m_plater->on_plate_layout_changed();
		}
	} heat_soak_guard{this};

	if ((obj_id >= 0) && (obj_id < m_model->objects.size()))
	{
		object = m_model->objects[obj_id];
	}
	else if (obj_id >= 1000 && obj_id < 1000 + m_plate_count) {
		//wipe tower updates
		PartPlate* plate = m_plate_list[obj_id - 1000];
		plate->update_slice_result_valid_state( false );
		plate->thumbnail_data.reset();
        //m_thumbnail_assembly_view_data.reset();
        plate->no_light_thumbnail_data.reset();
		plate->top_thumbnail_data.reset();
		plate->pick_thumbnail_data.reset();

		return 0;
	}
    else
		return -1;

	BoundingBoxf3 boundingbox = object->instance_convex_hull_bounding_box(instance_id);

	BOOST_LOG_TRIVIAL(debug) << boost::format("obj_id %1%, instance_id %2%") % obj_id % instance_id;
	index = find_instance(obj_id, instance_id);
	if (index != -1)
	{
		//found it added before
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in previous plate %1%") % index;
		plate = m_plate_list[index];
		if (!plate->intersect_instance(obj_id, instance_id, &boundingbox))
		{
			//not include anymore, remove it from original plate
			BOOST_LOG_TRIVIAL(debug) << boost::format("not in plate %1% anymore, remove it") % index;
			plate->remove_instance(obj_id, instance_id);
		}
		else
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("still in original plate %1%, no need to be updated") % index;
			plate->update_instance_exclude_status(obj_id, instance_id, &boundingbox);
			plate->update_states();
			plate->update_slice_result_valid_state();
			plate->thumbnail_data.reset();
            m_thumbnail_assembly_view_data.reset();//when modify volume 's position
            plate->no_light_thumbnail_data.reset();
			plate->top_thumbnail_data.reset();
			plate->pick_thumbnail_data.reset();
			return 0;
		}
		plate->update_slice_result_valid_state();
		plate->thumbnail_data.reset();
        //m_thumbnail_assembly_view_data.reset();
        plate->no_light_thumbnail_data.reset();
		plate->top_thumbnail_data.reset();
		plate->pick_thumbnail_data.reset();
	}
	else if (unprintable_plate.contain_instance(obj_id, instance_id))
	{
		//found it in the unprintable plate
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in unprintable plate");
		if (!unprintable_plate.intersect_instance(obj_id, instance_id, &boundingbox))
		{
			//not include anymore, remove it from original plate
			BOOST_LOG_TRIVIAL(debug) << boost::format("not in unprintable plate anymore, remove it");
			unprintable_plate.remove_instance(obj_id, instance_id);
		}
		else
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("still in unprintable plate, no need to be updated");
			return 0;
		}
	}

	auto is_object_config_compatible_with_spiral_vase = [](ModelObject* object) {
		const DynamicPrintConfig& config = object->config.get();
		if (config.has("wall_loops") && config.opt_int("wall_loops") == 1 &&
			config.has("top_shell_layers") && config.opt_int("top_shell_layers") == 0 &&
			config.has("sparse_infill_density") && config.option<ConfigOptionPercent>("sparse_infill_density")->value == 0 &&
			config.has("enable_support") && !config.opt_bool("enable_support") &&
			config.has("enforce_support_layers") && config.opt_int("enforce_support_layers") == 0 &&
			config.has("ensure_vertical_shell_thickness") && config.opt_enum<EnsureVerticalThicknessLevel>("ensure_vertical_shell_thickness") == EnsureVerticalThicknessLevel::evtEnabled &&
			config.has("detect_thin_wall") && !config.opt_bool("detect_thin_wall") &&
			config.has("timelapse_type") && config.opt_enum<TimelapseType>("timelapse_type") == TimelapseType::tlTraditional)
			return true;
		else
			return false;
	};

	//try to find a new plate
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		if (plate->intersect_instance(obj_id, instance_id, &boundingbox))
		{
			//found a new plate, add it to plate
			plate->add_instance(obj_id, instance_id, false, &boundingbox);

			// spiral mode, update object setting
			if (plate->config()->has("spiral_mode") && plate->config()->opt_bool("spiral_mode") && !is_object_config_compatible_with_spiral_vase(object)) {
				if (!is_new) {
					auto answer = static_cast<TabPrintPlate*>(wxGetApp().plate_tab)->show_spiral_mode_settings_dialog(true);
					if (answer == wxID_YES) {
						plate->set_vase_mode_related_object_config(obj_id);
					}
				}
				else {
					plate->set_vase_mode_related_object_config(obj_id);
				}
			}

			plate->update_slice_result_valid_state();
			plate->thumbnail_data.reset();
            m_thumbnail_assembly_view_data.reset();//when change project //when add obj
            plate->no_light_thumbnail_data.reset();
			plate->top_thumbnail_data.reset();
			plate->pick_thumbnail_data.reset();
			BOOST_LOG_TRIVIAL(debug) << boost::format("add it to new plate %1%") % i;
			return 0;
		}
	}

	if (unprintable_plate.intersect_instance(obj_id, instance_id, &boundingbox))
	{
		//found in unprintable plate, add it to plate
		unprintable_plate.add_instance(obj_id, instance_id, false, &boundingbox);
		BOOST_LOG_TRIVIAL(debug) << boost::format("add it to unprintable plate");
		return 0;
	}

	return 0;
}

//notify instance is removed
int PartPlateList::notify_instance_removed(int obj_id, int instance_id)
{
	int ret = 0, index, instance_to_delete = instance_id;
	PartPlate* plate = NULL;

	BOOST_LOG_TRIVIAL(debug) << boost::format("obj_id %1%, instance_id %2%") % obj_id % instance_id;
	if (instance_id == -1) {
		instance_to_delete = 0;
	}
	index = find_instance(obj_id, instance_to_delete);
	if (index != -1)
	{
		//found it added before
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in plate %1%, remove it") % index;
		plate = m_plate_list[index];
		plate->remove_instance(obj_id, instance_to_delete);
		plate->update_slice_result_valid_state();
		plate->thumbnail_data.reset();
        m_thumbnail_assembly_view_data.reset();//when delete all obj//when delete one obj
        plate->no_light_thumbnail_data.reset();
		plate->top_thumbnail_data.reset();
		plate->pick_thumbnail_data.reset();
	}

	if (unprintable_plate.contain_instance(obj_id, instance_to_delete))
	{
		//found in unprintable plate, add it to plate
		unprintable_plate.remove_instance(obj_id, instance_to_delete);
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in unprintable plate, remove it");
	}

	if (instance_id == -1) {
		//update all the obj_ids which is bigger
		for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
		{
			PartPlate* plate = m_plate_list[i];
			assert(plate != NULL);

			plate->update_object_index(obj_id, m_model->objects.size());
		}
		unprintable_plate.update_object_index(obj_id, m_model->objects.size());
	}

	if (m_plater)
		m_plater->mark_plate_toolbar_image_dirty();

	if (m_plater)
		m_plater->on_plate_layout_changed();

	return 0;
}

//add instance to special plate, need to remove from the original plate
//called from the right-mouse menu when a instance selected
int PartPlateList::add_to_plate(int obj_id, int instance_id, int plate_id)
{
	int ret = 0, index;
	PartPlate* plate = NULL;

	BOOST_LOG_TRIVIAL(debug) << boost::format("plate_id %1%, found obj_id %2%, instance_id %3%") % plate_id % obj_id % instance_id;
	index = find_instance(obj_id, instance_id);
	if (index != -1)
	{
		//found it added before
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in previous plate %1%") % index;
		if (index != plate_id)
		{
			//remove it from original plate first
			plate = m_plate_list[index];
			plate->remove_instance(obj_id, instance_id);
		}
		else
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("already in this plate, no need to be added");
			return 0;
		}
	}
	else
	{
		BOOST_LOG_TRIVIAL(debug) << boost::format("not added to plate before, add it to center");
	}
	plate = get_plate(plate_id);
	if (!plate)
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("can not get plate for index %1%, size %2%") % index % m_plate_list.size();
		return -1;
	}
	ret = plate->add_instance(obj_id, instance_id, true);

	return ret;
}

//reload all objects
int PartPlateList::reload_all_objects(bool except_locked, int plate_index)
{
	int ret = 0;
	unsigned int i, j, k;

	// Snapshot virtual-plate ownership before clear(); otherwise real plates
	// overlapping the old virtual area could steal the parked instances.
	std::set<std::pair<int, int>> sticky_virtual = unprintable_plate.get_obj_and_inst_set();

	clear(false, false, except_locked, plate_index);

	BOOST_LOG_TRIVIAL(debug) << boost::format("m_model->objects.size() is %1%") % m_model->objects.size();
	//try to find a new plate
	for (i = 0; i < (unsigned int)m_model->objects.size(); ++i)
	{
		ModelObject* object = m_model->objects[i];
		for (j = 0; j < (unsigned int)object->instances.size(); ++j)
		{
			ModelInstance* instance = object->instances[j];
			BoundingBoxf3 boundingbox = object->instance_convex_hull_bounding_box(j);

			// Re-park sticky-virtual instances first; re-snap geometry to the
			// current virtual centre so a shifted origin can't push them into
			// a brand-new real plate's bbox.
			if (sticky_virtual.count(std::make_pair((int)i, (int)j)))
			{
				const Vec3d topleft = unprintable_plate.get_topleft_origin();
				BoundingBoxf3 cur_hull = object->instance_convex_hull_bounding_box(j);
				const Vec3d cur_off = instance->get_offset();
				instance->set_offset(Vec3d(cur_off.x() + (topleft.x() - cur_hull.min(0)),
					cur_off.y() + (topleft.y() - cur_hull.max(1)),
					cur_off.z()));
				object->invalidate_bounding_box();
				BoundingBoxf3 new_bbox = object->instance_convex_hull_bounding_box(j);
				unprintable_plate.add_instance(i, j, false, &new_bbox);
				continue;
			}

			for (k = 0; k < (unsigned int)m_plate_list.size(); ++k)
			{
				PartPlate* plate = m_plate_list[k];
				assert(plate != NULL);

				if (plate->intersect_instance(i, j, &boundingbox))
				{
					//found a new plate, add it to plate
					plate->add_instance(i, j, false, &boundingbox);
					BOOST_LOG_TRIVIAL(debug) << boost::format("found plate_id %1%, for obj_id %2%, instance_id %3%") % k % i % j;

					//need to judge whether this instance has an outer part
					/*if (plate->check_outside(i, j))
					{
						plate->m_ready_for_slice = false;
					}*/
					break;
				}
			}

			if ((k == m_plate_list.size()) && (unprintable_plate.intersect_instance(i, j, &boundingbox)))
			{
				//found in unprintable plate, add it to plate
				unprintable_plate.add_instance(i, j, false, &boundingbox);
				BOOST_LOG_TRIVIAL(debug) << boost::format("found in unprintable plate, obj_id %1%, instance_id %2%") % i % j;
			}
		}

	}

	return ret;
}

//reload objects for newly created plate
int PartPlateList::construct_objects_list_for_new_plate(int plate_index)
{
	int ret = 0;
	unsigned int i, j, k;
	PartPlate* new_plate = m_plate_list[plate_index];
	bool already_included;

	BOOST_LOG_TRIVIAL(debug) << boost::format("m_model->objects.size() is %1%") % m_model->objects.size();
	// Snapshot virtual-plate ownership before clear(); see reload_all_objects.
	std::set<std::pair<int, int>> sticky_virtual = unprintable_plate.get_obj_and_inst_set();
	unprintable_plate.clear();
	//try to find a new plate
	for (i = 0; i < (unsigned int)m_model->objects.size(); ++i)
	{
		ModelObject* object = m_model->objects[i];
		for (j = 0; j < (unsigned int)object->instances.size(); ++j)
		{
			ModelInstance* instance = object->instances[j];
			already_included = false;

			for (k = 0; k < (unsigned int)plate_index; ++k)
			{
				PartPlate* plate = m_plate_list[k];
				if (plate->contain_instance(i, j))
				{
					already_included = true;
					break;
				}
			}

			if (already_included)
				continue;

			BoundingBoxf3 boundingbox = object->instance_convex_hull_bounding_box(j);

			// Re-park sticky-virtual instances first; re-snap to the virtual centre.
			if (sticky_virtual.count(std::make_pair((int)i, (int)j)))
			{
				const Vec3d topleft = unprintable_plate.get_topleft_origin();
				BoundingBoxf3 cur_hull = object->instance_convex_hull_bounding_box(j);
				const Vec3d cur_off = instance->get_offset();
				instance->set_offset(Vec3d(cur_off.x() + (topleft.x() - cur_hull.min(0)),
					cur_off.y() + (topleft.y() - cur_hull.max(1)),
					cur_off.z()));
				object->invalidate_bounding_box();
				BoundingBoxf3 new_bbox = object->instance_convex_hull_bounding_box(j);
				unprintable_plate.add_instance(i, j, false, &new_bbox);
				continue;
			}

			if (new_plate->intersect_instance(i, j, &boundingbox))
			{
				//found a new plate, add it to plate
				ret |= new_plate->add_instance(i, j, false, &boundingbox);
				BOOST_LOG_TRIVIAL(debug) << boost::format("added to plate_id %1%, for obj_id %2%, instance_id %3%") % plate_index % i % j;

				continue;
			}

			if ( (unprintable_plate.intersect_instance(i, j, &boundingbox)))
			{
				//found in unprintable plate, add it to plate
				unprintable_plate.add_instance(i, j, false, &boundingbox);
				BOOST_LOG_TRIVIAL(debug) << boost::format("found in unprintable plate, obj_id %1%, instance_id %2%") % i % j;
			}
		}
	}

	return ret;
}

std::vector<Vec2d> PartPlateList::get_plate_wrapping_detection_area()
{
    DynamicPrintConfig  gconfig                  = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    ConfigOptionPoints *wrapping_exclude_area_opt = gconfig.option<ConfigOptionPoints>("wrapping_exclude_area");
    if (wrapping_exclude_area_opt) {
        return wrapping_exclude_area_opt->values;
    }

    return std::vector<Vec2d>();
}

//compute the plate index
int PartPlateList::compute_plate_index(arrangement::ArrangePolygon& arrange_polygon)
{
	int row, col;

	float col_value = (unscale<double>(arrange_polygon.translation(X))) / plate_stride_x();
	float row_value = (plate_stride_y() - unscale<double>(arrange_polygon.translation(Y))) / plate_stride_y();

	row = round(row_value);
	col = round(col_value);

	return row * m_plate_cols + col;
}

//preprocess a arrangement::ArrangePolygon, return true if it is in a locked plate
bool PartPlateList::preprocess_arrange_polygon(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected)
{
	bool locked = false;
	int lockplate_cnt = 0;

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (m_plate_list[i]->contain_instance(obj_index, instance_index))
		{
			if (m_plate_list[i]->is_locked())
			{
				locked = true;
				arrange_polygon.bed_idx = i;
				arrange_polygon.row = i / m_plate_cols;
				arrange_polygon.col = i % m_plate_cols;
				{
					const Vec2d plate_pos = compute_shape_position(arrange_polygon.row * m_plate_cols + arrange_polygon.col, m_plate_cols);
					arrange_polygon.translation(X) -= scaled<double>(plate_pos.x());
					arrange_polygon.translation(Y) -= scaled<double>(plate_pos.y());
				}
			}
			else
			{
				if (!selected)
				{
					//will be treated as fixeditem later
					arrange_polygon.bed_idx = i - lockplate_cnt;
					arrange_polygon.row = i / m_plate_cols;
					arrange_polygon.col = i % m_plate_cols;
					{
						const Vec2d plate_pos = compute_shape_position(arrange_polygon.row * m_plate_cols + arrange_polygon.col, m_plate_cols);
						arrange_polygon.translation(X) -= scaled<double>(plate_pos.x());
						arrange_polygon.translation(Y) -= scaled<double>(plate_pos.y());
					}
				}
			}
			BOOST_LOG_TRIVIAL(debug) << boost::format("obj_id %1% name %7% instance_id %2% already in plate %3%, locked %4%, row %5%, col %6%\n") % obj_index % instance_index % i % locked % arrange_polygon.row % arrange_polygon.col % arrange_polygon.name;
			return locked;
		}
		if (m_plate_list[i]->is_locked())
			lockplate_cnt++;
	}
	//not be contained by any plates
	if (!selected)
		arrange_polygon.bed_idx = PartPlateList::MAX_PLATES_COUNT;

	BOOST_LOG_TRIVIAL(debug) << boost::format("not in any plates, bed_idx %1%, translation(x) %2%, (y) %3%") % arrange_polygon.bed_idx % unscale<double>(arrange_polygon.translation(X)) % unscale<double>(arrange_polygon.translation(Y));

	return locked;
}

//preprocess a arrangement::ArrangePolygon, return true if it is not in current plate
bool PartPlateList::preprocess_arrange_polygon_other_locked(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected)
{
	bool locked = false;

	if (selected)
	{
		//arrange_polygon.translation(X) -= scaled<double>(plate_stride_x() * m_current_plate);
	}
	else
	{
		locked = true;
		for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
		{
			if (m_plate_list[i]->contain_instance(obj_index, instance_index))
			{
				arrange_polygon.bed_idx = i;
				arrange_polygon.row = i / m_plate_cols;
				arrange_polygon.col = i % m_plate_cols;
				{
					const Vec2d plate_pos = compute_shape_position(arrange_polygon.row * m_plate_cols + arrange_polygon.col, m_plate_cols);
					arrange_polygon.translation(X) -= scaled<double>(plate_pos.x());
					arrange_polygon.translation(Y) -= scaled<double>(plate_pos.y());
				}
				//BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(": obj_id %1% instance_id %2% in plate %3%, locked %4%, row %5%, col %6%\n") % obj_index % instance_index % i % locked % arrange_polygon.row % arrange_polygon.col;
				return locked;
			}
		}
		arrange_polygon.bed_idx = PartPlateList::MAX_PLATES_COUNT;
	}
	return locked;
}

bool PartPlateList::preprocess_exclude_areas(arrangement::ArrangePolygons &unselected, bool enable_wrapping_detect, int num_plates, float inflation)
{
	bool added = false;

	// wrapping detection area
    if (enable_wrapping_detect)
	{
        if (!m_wrapping_exclude_areas.empty())
		{
			Polygon ap{};
            for (const Vec2d &p : m_wrapping_exclude_areas)
			{
                ap.append({scale_(p(0)), scale_(p(1))});
            }

			for(int j = 0; j < num_plates; j++)
			{
				arrangement::ArrangePolygon ret;
				ret.poly.contour = ap;
				ret.translation  = Vec2crd(0, 0);
				ret.rotation     = 0.0f;
				ret.is_virt_object = true;
				ret.bed_idx      = j;
				ret.height      = 1;
				ret.name = "WrappingRegion";
				ret.inflation = inflation;

				unselected.emplace_back(std::move(ret));
			}
		}
		added = true;
	}

	// excluded area
	if (m_exclude_areas.size() > 0)
	{
		//has exclude areas
		PartPlate *plate = m_plate_list[0];

		for (int index = 0; index < plate->m_exclude_bounding_box.size(); index ++)
		{
			Polygon ap({
				{scaled(plate->m_exclude_bounding_box[index].min.x()), scaled(plate->m_exclude_bounding_box[index].min.y())},
				{scaled(plate->m_exclude_bounding_box[index].max.x()), scaled(plate->m_exclude_bounding_box[index].min.y())},
				{scaled(plate->m_exclude_bounding_box[index].max.x()), scaled(plate->m_exclude_bounding_box[index].max.y())},
				{scaled(plate->m_exclude_bounding_box[index].min.x()), scaled(plate->m_exclude_bounding_box[index].max.y())}
				});

			for (int j = 0; j < num_plates; j++)
			{
				arrangement::ArrangePolygon ret;
				ret.poly.contour = ap;
				ret.translation  = Vec2crd(0, 0);
				ret.rotation     = 0.0f;
				ret.is_virt_object = true;
				ret.bed_idx      = j;
				ret.height      = 1;
				ret.name = "ExcludedRegion" + std::to_string(index);
				ret.inflation = inflation;

				unselected.emplace_back(std::move(ret));
			}
			added = true;
		}
	}

	return added;
}

bool PartPlateList::preprocess_nonprefered_areas(arrangement::ArrangePolygons& regions, int num_plates, float inflation)
{
	bool added = false;

	std::vector<BoundingBoxf> nonprefered_regions;
	nonprefered_regions.emplace_back(Vec2d{ 18,0 }, Vec2d{ 240,15 }); // new extrusion & hand-eye calibration region

	//has exclude areas
	PartPlate* plate = m_plate_list[0];
	for (int index = 0; index < nonprefered_regions.size(); index++)
	{
		Polygon ap = scaled(nonprefered_regions[index]).polygon();
		for (int j = 0; j < num_plates; j++)
		{
			arrangement::ArrangePolygon ret;
			ret.poly.contour = ap;
			ret.translation = Vec2crd(0, 0);
			ret.rotation = 0.0f;
			ret.is_virt_object = true;
            ret.is_extrusion_cali_object = true;
			ret.bed_idx = j;
			ret.height = 1;
			ret.name = "NonpreferedRegion" + std::to_string(index);
			ret.inflation = inflation;

			regions.emplace_back(std::move(ret));
		}
		added = true;
	}
	return added;
}


//postprocess an arrangement::ArrangePolygon's bed index
void PartPlateList::postprocess_bed_index_for_selected(arrangement::ArrangePolygon& arrange_polygon)
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("bed_idx %1%, locked_plate %2%, translation(x) %3%, (y) %4%") % arrange_polygon.bed_idx % arrange_polygon.locked_plate % unscale<double>(arrange_polygon.translation(X)) % unscale<double>(arrange_polygon.translation(Y));

	if (arrange_polygon.bed_idx == -1)
	{
		//outarea for large object, can not process here for the plate number maybe increased later
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not be arranged inside plate!");
		return;
	}

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (m_plate_list[i]->is_locked())
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("found locked_plate %1%, increate index by 1") % i;
			//arrange_polygon.translation(X) += scaled<double>(plate_stride_x());
			arrange_polygon.bed_idx += 1;
			//offset_x += scaled<double>(plate_stride_x());
		}
		else
		{
			//judge whether it is at the left side of the plate border
			if (arrange_polygon.bed_idx <= (int)i)
			{
				BOOST_LOG_TRIVIAL(debug) << boost::format("found in plate_index %1%, bed_idx %2%") % i % arrange_polygon.bed_idx;
				return;
			}
		}
	}

	//create a new plate which can hold this arrange_polygon
	int plate_index = create_plate(false);

	while (plate_index != -1)
	{
		if (arrange_polygon.bed_idx <= plate_index)
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("new plate_index %1%, matches bed_idx %2%") % plate_index % arrange_polygon.bed_idx;
			break;
		}

		plate_index = create_plate(false);
	}

	return;
}

//postprocess an arrangement::ArrangePolygon's bed index
void PartPlateList::postprocess_bed_index_for_unselected(arrangement::ArrangePolygon& arrange_polygon)
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("bed_idx %1%, locked_plate %2%, translation(x) %3%, (y) %4%") % arrange_polygon.bed_idx % arrange_polygon.locked_plate % unscale<double>(arrange_polygon.translation(X)) % unscale<double>(arrange_polygon.translation(Y));

	if (arrange_polygon.bed_idx == PartPlateList::MAX_PLATES_COUNT)
		return;

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (m_plate_list[i]->is_locked())
		{
			BOOST_LOG_TRIVIAL(debug) << boost::format("found locked_plate %1%, increate index by 1") % i;
			//arrange_polygon.translation(X) += scaled<double>(plate_stride_x());
			arrange_polygon.bed_idx += 1;
			//offset_x += scaled<double>(plate_stride_x());
		}
		else
		{
			//judge whether it is at the left side of the plate border
			if (arrange_polygon.bed_idx <= (int)i)
			{
				BOOST_LOG_TRIVIAL(debug) << boost::format("found in plate_index %1%, bed_idx %2%") % i % arrange_polygon.bed_idx;
				return;
			}
		}
	}

	return;
}

//postprocess an arrangement::ArrangePolygon, other instances are under locked states
void PartPlateList::postprocess_bed_index_for_current_plate(arrangement::ArrangePolygon& arrange_polygon)
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("bed_idx %1%, locked_plate %2%, translation(x) %3%, (y) %4%") % arrange_polygon.bed_idx % arrange_polygon.locked_plate % unscale<double>(arrange_polygon.translation(X)) % unscale<double>(arrange_polygon.translation(Y));

	if (arrange_polygon.bed_idx == -1)
	{
		//outarea for large object
		BOOST_LOG_TRIVIAL(warning) << boost::format("can not be arranged inside plate!");
	}
	else if (arrange_polygon.bed_idx == 0)
		arrange_polygon.bed_idx += m_current_plate;
	else
		arrange_polygon.bed_idx = m_plate_list.size();

	return;
}

//postprocess an arrangement::ArrangePolygon
void PartPlateList::postprocess_arrange_polygon(arrangement::ArrangePolygon& arrange_polygon, bool selected)
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("bed_idx %1%, selected %2%, translation(x) %3%, (y) %4%") % arrange_polygon.bed_idx % selected % unscale<double>(arrange_polygon.translation(X)) % unscale<double>(arrange_polygon.translation(Y));

	if ((selected) || (arrange_polygon.bed_idx != PartPlateList::MAX_PLATES_COUNT))
	{
		if (arrange_polygon.bed_idx == -1)
		{
			// outarea for large object: reset to the bin-local top-left corner,
			// then fall through to the normal row/col stride offset below.
			arrange_polygon.bed_idx = m_plate_list.size();
			BoundingBox apbox = get_extents(arrange_polygon.transformed_poly());  // the item may have been rotated
			auto        apbox_size = apbox.size();

			arrange_polygon.translation(X) = 0.5 * apbox_size[0];
			arrange_polygon.translation(Y) = scaled<double>(static_cast<double>(m_plate_depth)) - 0.5 * apbox_size[1];
		}

		arrange_polygon.row = arrange_polygon.bed_idx / m_plate_cols;
		arrange_polygon.col = arrange_polygon.bed_idx % m_plate_cols;
		{
			const Vec2d plate_pos = compute_shape_position(arrange_polygon.bed_idx, m_plate_cols);
			arrange_polygon.translation(X) += scaled<double>(plate_pos.x());
			arrange_polygon.translation(Y) += scaled<double>(plate_pos.y());
		}
	}

	return;
}

/*rendering related functions*/
void PartPlateList::render_instance(bool bottom, bool only_current, bool only_body, bool force_background_color, int hover_id, bool show_grid, bool enable_multi_instance)
{
    // plates of other printer groups have their own geometry, so they cannot share one instanced draw
    const bool use_instances = enable_multi_instance && !has_mixed_groups();
    if (use_instances) {
        if (!only_current) {
            if (m_update_plate_mats_vbo) {
                m_update_plate_mats_vbo = false;
                GLModel::create_or_update_mats_vbo(m_plate_mats_vbo, m_plate_trans);
            }
            if (m_update_unselected_plate_mats_vbo) {
                m_update_unselected_plate_mats_vbo = false;
                GLModel::create_or_update_mats_vbo(m_unselected_plate_mats_vbo, m_unselected_plate_trans);
            }
        }
    }

    const Camera &camera   = wxGetApp().plater()->get_camera();
    auto          view_mat = camera.get_view_matrix();
    auto          proj_mat = camera.get_projection_matrix();
    {
       const auto cur_shader = wxGetApp().get_current_shader();
       if (cur_shader) {
           wxGetApp().unbind_shader();
       }
       const auto& shader = wxGetApp().get_shader("flat");
       {//for selected
           wxGetApp().bind_shader(shader);
            shader->set_uniform("view_model_matrix", view_mat * m_plate_trans[m_current_plate].get_matrix());
            shader->set_uniform("projection_matrix", proj_mat);
            if (!bottom) { // draw background
                render_exclude_area(force_background_color); // for selected_plate
                render_heat_soak_area(force_background_color);
                if(wxGetApp().plater()->get_enable_wrapping_detection()){
                    if(!m_wrapping_detection_triangles.is_initialized()){
                        auto points = get_plate_wrapping_detection_area();
                        if (points.size() > 0) {//wrapping_detection_area
                            ExPolygon temp_poly;
                            for (const Vec2d &p : points) {
                                temp_poly.contour.append({scale_(p(0)), scale_(p(1))});
                            }
                            auto      result = intersection(m_print_polygon, temp_poly);
                            if (result.size() > 0) {
                                ExPolygon wrapp_poly(result[0]);
                                calc_triangles_from_polygon(wrapp_poly, m_wrapping_detection_triangles);
                            }
                        }
                    }
                    render_wrapping_detection_area(force_background_color);
                }
            }
            if (show_grid)
                render_grid(bottom); // for selected_plate
        }
       if (use_instances) {
           wxGetApp().unbind_shader();
       }
       if (!only_current) {
           if (use_instances) {
                const auto& shader = wxGetApp().get_shader("flat_instance");
                wxGetApp().bind_shader(shader);
                auto res = shader->set_uniform("view_matrix", view_mat);
                res      = shader->set_uniform("projection_matrix", proj_mat);
                if (!bottom) {                                            // draw background
                    render_instance_background(force_background_color);   // for unselected_plate
                    render_instance_exclude_area(force_background_color); // for unselected_plate
                }
                render_instance_grid(bottom); // for unselected_plate

                wxGetApp().unbind_shader();
            }
            else {
                for (size_t i = 0; i < m_unselected_plate_trans.size(); i++) {
                    // m_unselected_plate_trans holds the plates in list order without the current one
                    const size_t plate_idx = (int) i < m_current_plate ? i : i + 1;
                    GroupScope group_scope(this, plate_idx < m_plate_list.size() ? m_plate_list[plate_idx]->get_group_id() : m_active_group);
                    shader->set_uniform("view_model_matrix", view_mat * m_unselected_plate_trans[i].get_matrix());
                    if (!bottom) {                                            // draw background
                        render_unselected_background(force_background_color);   // for unselected_plate
                        render_unselected_exclude_area(force_background_color); // for unselected_plate
                    }
                    render_unselected_grid(bottom); // for unselected_plate
                }
            }
       }
       if (!use_instances) {
           wxGetApp().unbind_shader();
       }

       if (cur_shader) {
           wxGetApp().bind_shader(cur_shader);
       }
    }
}

void PartPlateList::render_grid(bool bottom)
{
	const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    // glsafe(::glEnable(GL_MULTISAMPLE));
    // draw grid
	p_ogl_manager->set_line_width(1.0f * m_scale_factor);
    ColorRGBA color;
    if (bottom)
        color = PartPlate::LINE_BOTTOM_COLOR;
    else {
        color = m_is_dark ? PartPlate::LINE_TOP_SEL_DARK_COLOR : PartPlate::LINE_TOP_SEL_COLOR;
    }
    m_gridlines.set_color(color);
    m_gridlines.render_geometry();

    p_ogl_manager->set_line_width(2.0f * m_scale_factor);
    m_gridlines_bolder.set_color(color);
    m_gridlines_bolder.render_geometry();
}

void PartPlateList::render_instance_grid(bool bottom)
{
    // draw grid
    if (m_unselected_plate_trans.size() == 0) { return; }
	const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
	p_ogl_manager->set_line_width(1.0f * m_scale_factor);
    ColorRGBA color;
    if (bottom)
        color = PartPlate::LINE_BOTTOM_COLOR;
    else {
        color = m_is_dark ? PartPlate::LINE_TOP_DARK_COLOR : PartPlate::LINE_TOP_COLOR;
    }
    m_gridlines.set_color(color);
    m_gridlines.render_geometry_instance(m_unselected_plate_mats_vbo, m_unselected_plate_trans.size());
	p_ogl_manager->set_line_width(2.0f * m_scale_factor);
    m_gridlines_bolder.set_color(color);
    m_gridlines_bolder.render_geometry_instance(m_unselected_plate_mats_vbo, m_unselected_plate_trans.size());
}

void PartPlateList::render_unselected_grid(bool bottom)
{
	const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
	p_ogl_manager->set_line_width(1.0f * m_scale_factor);
    ColorRGBA color;
    if (bottom)
        color = PartPlate::LINE_BOTTOM_COLOR;
    else {
        color = m_is_dark ? PartPlate::LINE_TOP_DARK_COLOR : PartPlate::LINE_TOP_COLOR;
    }
    m_gridlines.set_color(color);
    m_gridlines.render_geometry();
	p_ogl_manager->set_line_width(2.0f * m_scale_factor);
    m_gridlines_bolder.set_color(color);
    m_gridlines_bolder.render_geometry();
}

void PartPlateList::render_instance_background(bool force_default_color)
{
    if (m_unselected_plate_trans.size() == 0) { return; }
    // draw background
    ColorRGBA color;
    if (!force_default_color) {
        color = m_is_dark ? PartPlate::UNSELECT_DARK_COLOR : PartPlate::UNSELECT_COLOR;
    } else {
        color = PartPlate::DEFAULT_COLOR;
    }
    m_triangles.set_color(color);
    m_triangles.render_geometry_instance(m_unselected_plate_mats_vbo, m_unselected_plate_trans.size());
}

void PartPlateList::render_unselected_background(bool force_default_color)
{
    // draw background
    ColorRGBA color;
    if (!force_default_color) {
        color = m_is_dark ? PartPlate::UNSELECT_DARK_COLOR : PartPlate::UNSELECT_COLOR;
    } else {
        color = PartPlate::DEFAULT_COLOR;
    }
    m_triangles.set_color(color);
    m_triangles.render_geometry();
}

void PartPlateList::render_wrapping_detection_area(bool force_default_color)
{
    if (force_default_color || !m_wrapping_detection_triangles.is_initialized())
        return;
    ColorRGBA select_color{0.765f, 0.7686f, 0.7686f, 1.0f};
    m_wrapping_detection_triangles.set_color(select_color);
    m_wrapping_detection_triangles.render_geometry();
}

void PartPlateList::render_exclude_area(bool force_default_color)
{
    if (force_default_color || !m_exclude_triangles.is_initialized()) // for thumbnail case
        return;
    ColorRGBA select_color{0.765f, 0.7686f, 0.7686f, 1.0f};
    // draw exclude area
    m_exclude_triangles.set_color(select_color);
    m_exclude_triangles.render_geometry();
}

void PartPlateList::render_heat_soak_area(bool force_default_color)
{
    if (force_default_color || !m_heat_soak_visible)
        return;

    // Draw the heat-soak zone boundaries as thick, bright outlines so they stand
    // out against the dark bed and the lighter grid lines.
    const ColorRGBA line_color{0.95f, 0.95f, 0.95f, 0.35f};
    const auto &p_ogl_manager = wxGetApp().get_opengl_manager();
    p_ogl_manager->set_line_width(4.0f * m_scale_factor);

    auto draw = [&](GLModel &model) {
        if (!model.is_initialized())
            return;

        model.set_color(line_color);
        model.render_geometry();
    };

    draw(m_heat_soak_outer_lines);
    draw(m_heat_soak_inner_lines);
}

void PartPlateList::render_instance_exclude_area(bool force_default_color)
{
    if (force_default_color || !m_exclude_triangles.is_initialized()) // for thumbnail case
        return;
    if (m_unselected_plate_trans.size() == 0) { return; }
    ColorRGBA unselect_color{0.9f, 0.9f, 0.9f, 1.0f};
    // draw exclude area
    m_exclude_triangles.set_color(unselect_color);
    m_exclude_triangles.render_geometry_instance(m_unselected_plate_mats_vbo, m_unselected_plate_trans.size());
}

void PartPlateList::render_unselected_exclude_area(bool force_default_color)
{
    if (force_default_color || !m_exclude_triangles.is_initialized()) // for thumbnail case
        return;
    ColorRGBA unselect_color{0.9f, 0.9f, 0.9f, 1.0f};
    // draw exclude area
    m_exclude_triangles.set_color(unselect_color);
    m_exclude_triangles.render_geometry();
}

//render
void PartPlateList::render(bool bottom, bool only_current, bool only_body, int hover_id, bool render_cali, bool show_grid, bool enable_multi_instance)
{
	const std::lock_guard<std::mutex> local_lock(m_plates_mutex);
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();

    m_plate_hover_index  = -1;
    m_plate_hover_action = -1;
    if (hover_id != -1) {
        m_plate_hover_index = hover_id / PartPlate::GRABBER_COUNT;
        m_plate_hover_action = hover_id % PartPlate::GRABBER_COUNT;
    }

	static bool last_dark_mode_status = m_is_dark;
	if (m_is_dark != last_dark_mode_status) {
		last_dark_mode_status = m_is_dark;
		generate_icon_textures();
	}else if(m_del_texture.get_id() == 0)
		generate_icon_textures();

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    glsafe(::glDepthMask(GL_FALSE));

	render_instance(bottom, only_current, only_body, false, m_plate_hover_action, show_grid, enable_multi_instance);

	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		int current_index = (*it)->get_index();
		GroupScope group_scope(this, (*it)->get_group_id());
		if (only_current && (current_index != m_current_plate))
			continue;
		if (current_index == m_current_plate) {
			PartPlate::HeightLimitMode height_mode = (only_current)?PartPlate::HEIGHT_LIMIT_NONE:m_height_limit_mode;
			if (m_plate_hover_index == current_index)
				(*it)->render(bottom, only_body, false, height_mode, m_plate_hover_action, render_cali);
			else
				(*it)->render(bottom, only_body, false, height_mode, -1, render_cali);
		}
		else {
			if (m_plate_hover_index == current_index)
				(*it)->render(bottom, only_body, false, PartPlate::HEIGHT_LIMIT_NONE, m_plate_hover_action, render_cali);
			else
				(*it)->render(bottom, only_body, false, PartPlate::HEIGHT_LIMIT_NONE, -1, render_cali);
		}
	}
    if (!bottom && !only_current && !only_body)
        render_group_frames();
    glsafe(::glDepthMask(GL_TRUE));
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glDisable(GL_DEPTH_TEST));
}

void PartPlateList::render_for_picking_pass()
{
	const std::lock_guard<std::mutex> local_lock(m_plates_mutex);
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		GroupScope group_scope(this, (*it)->get_group_id());
		(*it)->on_render_for_picking();
	}
}

/*int PartPlateList::select_plate_by_hover_id(int hover_id)
{
	int index = hover_id / PartPlate::GRABBER_COUNT;
	int sub_hover_id = hover_id % PartPlate::GRABBER_COUNT;
	if (sub_hover_id == 0) {
		select_plate(index);
	}
	else if (sub_hover_id == 1) {
		if (m_current_plate == 0) {
			select_plate(0);
		}
		else {
			select_plate(index - 1);
		}
	}
	else if (sub_hover_id == 2) {
		if (m_current_plate == (get_plate_count() - 1)) {
			select_plate(m_current_plate);
		}
		else {
			select_plate(index + 1);
		}
	}
	else {
		return -1;
	}
	return 0;
}*/

void PartPlateList::set_render_option(bool bedtype_texture, bool plate_settings)
{
    render_bedtype_logo = bedtype_texture;
    render_plate_settings = plate_settings;
}

int PartPlateList::select_plate_by_obj(int obj_index, int instance_index)
{
	int ret = 0, index;
	PartPlate* plate = NULL;

	BOOST_LOG_TRIVIAL(debug) << boost::format("obj_id %1%, instance_id %2%") % obj_index % instance_index;
	index = find_instance(obj_index, instance_index);
	if (index != -1)
	{
		//found it in plate
		BOOST_LOG_TRIVIAL(debug) << boost::format("found it in plate %1%") % index;
		select_plate(index);
		return 0;
	}
	return -1;
}

void PartPlateList::calc_bounding_boxes()
{
	m_bounding_box.reset();
	std::vector<PartPlate*>::iterator it = m_plate_list.begin();
	for (it = m_plate_list.begin(); it != m_plate_list.end(); it++) {
		m_bounding_box.merge((*it)->get_bounding_box(true));
	}
	// the frames around the printer groups and the printer names above them
	if (has_mixed_groups() && m_bounding_box.defined) {
		m_bounding_box.min -= Vec3d(PRINTER_GROUP_FRAME_LEFT + 30., PRINTER_GROUP_FRAME_BOTTOM + 30., 0.);
		m_bounding_box.max += Vec3d(PRINTER_GROUP_FRAME_RIGHT + 30., PRINTER_GROUP_FRAME_TOP + PRINTER_GROUP_LABEL_HEIGHT + 30., 0.);
	}
}

void PartPlateList::select_plate_view()
{
	if (m_current_plate < 0 || m_current_plate >= m_plate_list.size()) return;

	Vec3d target = m_plate_list[m_current_plate]->get_bounding_box(false).center();
	Vec3d position(target.x(), target.y(), m_plater->get_camera().get_distance());
	m_plater->get_camera().look_at(position, target, Vec3d::UnitY());
	m_plater->get_camera().select_view("topfront");
}

bool PartPlateList::set_shapes(const Pointfs              &shape,
                               const Pointfs              &exclude_areas,
                               const Pointfs              &wrapping_exclude_areas,
                               const std::vector<Pointfs> &extruder_areas,
                               const std::vector<double>  &extruder_heights,
                               const std::string          &texture_filename,
                               float                       height_to_lid,
                               float                       height_to_rod)
{
	const std::lock_guard<std::mutex> local_lock(m_plates_mutex);
	m_shape = shape;
	m_exclude_areas = exclude_areas;
    m_wrapping_exclude_areas = wrapping_exclude_areas;
	m_extruder_areas = extruder_areas;
	m_extruder_heights = extruder_heights;
	m_height_to_lid = height_to_lid;
	m_height_to_rod = height_to_rod;

	double stride_x = plate_stride_x();
	double stride_y = plate_stride_y();
	m_layout_stride = Vec2d(stride_x, stride_y);
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PartPlate* plate = m_plate_list[i];
		assert(plate != NULL);

		Vec2d pos;

		pos = compute_shape_position(i, m_plate_cols);
		// a plate of another printer group keeps the bed of its own group
		if (plate->get_group_id() == m_active_group || find_group(plate->get_group_id()) == nullptr)
			plate->set_shape(shape, exclude_areas, extruder_areas, extruder_heights, pos, height_to_lid, height_to_rod);
		else
			shape_plate(plate, pos);
	}
	is_load_bedtype_textures = false; //reload textures
    is_load_extruder_only_area_textures = false; // reload textures
	calc_bounding_boxes();

	update_logo_texture_filename(texture_filename);
    update_plate_trans(get_plate_count());

    if (m_plater != nullptr) { // prepare render data, skip in CLI mode where m_plater is null
        apply_heat_soak_to_plates();
        build_shape_models();
    }
	return true;
}

// Builds the render models of the active printer group from its bed shape.
void PartPlateList::build_shape_models()
{
    ExPolygon poly;
    generate_print_polygon(poly);
    calc_triangles(poly);

    // reset m_wrapping_detection_triangles when change printer
    m_print_polygon = poly;
    m_wrapping_detection_triangles.reset();

    ExPolygon exclude_poly;
    generate_exclude_polygon(exclude_poly);
    calc_exclude_triangles(exclude_poly);
    calc_heat_soak_lines();

    const BoundingBox &pp_bbox = poly.contour.bounding_box();
    calc_gridlines(poly, pp_bbox);

    // calc_vertex_for_icons(4, m_del_icon);
    calc_vertex_for_icons(0, m_del_icon);
    calc_vertex_for_icons(1, m_orient_icon);
    calc_vertex_for_icons(2, m_arrange_icon);
    calc_vertex_for_icons(3, m_lock_icon);
    calc_vertex_for_icons(4, m_plate_settings_icon);
    calc_vertex_for_icons(5, m_plate_filament_map_icon);
    calc_vertex_for_number(0, false, m_plate_idx_icon);
}

void PartPlateList::update_logo_texture_filename(const std::string &texture_filename)
{
    auto check_texture = [](const std::string &texture) {
        boost::system::error_code ec; // so the exists call does not throw (e.g. after a permission problem)
        return !texture.empty() && (boost::algorithm::iends_with(texture, ".png") || boost::algorithm::iends_with(texture, ".svg")) && boost::filesystem::exists(texture, ec);
    };
    if (!texture_filename.empty() && !check_texture(texture_filename)) {
        BOOST_LOG_TRIVIAL(error) << "Unable to load bed texture: " << texture_filename;
    } else {
        m_logo_texture_filename = texture_filename;
        std::replace(m_logo_texture_filename.begin(), m_logo_texture_filename.end(), '\\', '/');
    }
}

/*slice related functions*/
//update current slice context into backgroud slicing process
void PartPlateList::update_slice_context_to_current_plate(BackgroundSlicingProcess& process)
{
	PartPlate* current_plate;

	current_plate = m_plate_list[m_current_plate];
	assert(current_plate != NULL);

	current_plate->update_slice_context(process);

	return;
}

//return the current fff print object
Print& PartPlateList::get_current_fff_print() const
{
	PartPlate* current_plate;
	Print* print;

	current_plate = m_plate_list[m_current_plate];
	//BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(":m_current_plate %1%, current_plate %2%") % m_current_plate % current_plate;
	assert(current_plate != NULL);

	current_plate->get_print((PrintBase **)&print, nullptr, nullptr);

	return *print;
}

//return the slice result
GCodeProcessorResult* PartPlateList::get_current_slice_result() const
{
	PartPlate* current_plate;

	current_plate = m_plate_list[m_current_plate];
	BOOST_LOG_TRIVIAL(info) << boost::format("m_current_plate %1%, current_plate %2%") % m_current_plate % current_plate;
	assert(current_plate != NULL);

	return current_plate->get_slice_result();
}

//invalid all the plater's slice result
void PartPlateList::invalid_all_slice_result()
{
	BOOST_LOG_TRIVIAL(debug) << boost::format("plates count %1%") % m_plate_list.size();
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		m_plate_list[i]->update_slice_result_valid_state(false);
	}

	return;
}

//check whether all plates's slice result valid
bool PartPlateList::is_all_slice_results_valid() const
{
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (!m_plate_list[i]->is_slice_result_valid())
			return false;
	}
	return true;
}

//check whether all plates's slice result valid for print
bool PartPlateList::is_all_slice_results_ready_for_print() const
{
    bool res = false;

    for (unsigned int i = 0; i < (unsigned int) m_plate_list.size(); ++i) {
        if (!m_plate_list[i]->empty()) {
            if (m_plate_list[i]->is_all_instances_unprintable()) {
				continue;
			}
            if (!m_plate_list[i]->is_slice_result_ready_for_print()) {
				return false;
			}
        }
        if (m_plate_list[i]->is_slice_result_ready_for_print()) {
			res = true;
		}
    }

    return res;
}

//check whether all plates' slice result valid for export to file
bool PartPlateList::is_all_slice_result_ready_for_export() const
{
	bool res = false;

    for (unsigned int i = 0; i < (unsigned int) m_plate_list.size(); ++i) {
        if (!m_plate_list[i]->empty()) {
            if (m_plate_list[i]->is_all_instances_unprintable()) {
				continue;
			}
            if (!m_plate_list[i]->is_slice_result_ready_for_print()) {
				return false;
			}
        }
        if (m_plate_list[i]->is_slice_result_ready_for_print()) {
			if (!m_plate_list[i]->has_printable_instances()) {
				return false;
			}
			res = true;
		}
    }

    return res;
}

//check whether all plates ready for slice
bool PartPlateList::is_all_plates_ready_for_slice() const
{
    for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (m_plate_list[i]->can_slice())
			return true;
	}
	return false;
}

//will create a plate and load gcode, return the plate index
int PartPlateList::create_plate_from_gcode_file(const std::string& filename)
{
	int ret = 0;

	return ret;
}

void PartPlateList::get_sliced_result(std::vector<bool>& sliced_result, std::vector<std::string>& gcode_paths)
{
	sliced_result.resize(m_plate_list.size());
	gcode_paths.resize(m_plate_list.size());

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		sliced_result[i] = m_plate_list[i]->m_slice_result_valid;
		gcode_paths[i] = m_plate_list[i]->m_tmp_gcode_path;
	}
}
//rebuild data which are not serialized after de-serialize
int PartPlateList::rebuild_plates_after_deserialize(std::vector<bool>& previous_sliced_result, std::vector<std::string>& previous_gcode_paths)
{
	int ret = 0;

	BOOST_LOG_TRIVIAL(debug) << boost::format("plates count %1%") % m_plate_list.size();
	update_plate_cols();
	activate_current_plate_group();
	update_all_plates_pos_and_size(false, false, false, false);
    for (unsigned int i = 0; i < (unsigned int) m_plate_list.size(); ++i) {
        m_plate_list[i]->m_partplate_list = this;
    }//set_shapes api: every plate use m_partplate_list
	set_shapes(m_shape, m_exclude_areas, m_wrapping_exclude_areas, m_extruder_areas, m_extruder_heights, m_logo_texture_filename, m_height_to_lid, m_height_to_rod);
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i){
		bool need_reset_print = false;
		m_plate_list[i]->m_plater = this->m_plater;
		m_plate_list[i]->m_model = this->m_model;
		m_plate_list[i]->printer_technology = this->printer_technology;
		//check the previous sliced result
		if (m_plate_list[i]->m_slice_result_valid) {
			if ((i >= previous_sliced_result.size()) || !previous_sliced_result[i])
				m_plate_list[i]->update_slice_result_valid_state(false);
		}
		if ((i < previous_gcode_paths.size())
			&& !previous_gcode_paths[i].empty()
			&& (m_plate_list[i]->m_tmp_gcode_path != previous_gcode_paths[i])) {
			if (boost::filesystem::exists(previous_gcode_paths[i])) {
				boost::nowide::remove(previous_gcode_paths[i].c_str());
				need_reset_print = true;
			}
		}

		std::map<int, PrintBase*>::iterator it = m_print_list.find(m_plate_list[i]->m_print_index);
		std::map<int, GCodeResult*>::iterator it2 = m_gcode_result_list.find(m_plate_list[i]->m_print_index);
		if (it != m_print_list.end())
		{
			//find it
			if (it2 == m_gcode_result_list.end())
			{
				//should not happen
				assert(0);
				BOOST_LOG_TRIVIAL(error) << boost::format("can not find gcode result for plate %1%, print index %2%") % i % m_plate_list[i]->m_print_index;
				delete it->second;
				m_print_list.erase(it);
			}
			else
			{
				m_plate_list[i]->set_print(it->second, it2->second, m_plate_list[i]->m_print_index);
				it->second->set_plate_index(i);
				if (need_reset_print) {
					Print *print = dynamic_cast<Print*>(it->second);
					it2->second->reset();
					print->set_gcode_file_invalidated();
					if ((i == m_current_plate)&&m_plater)
						m_plater->reset_gcode_toolpaths();
				}
				continue;
			}
		}

		//can not find, create a new one
		Print* print = new Print();
		GCodeResult* gcode = new GCodeResult();
		m_print_list.emplace(m_print_index, print);
		m_gcode_result_list.emplace(m_print_index, gcode);
		m_plate_list[i]->set_print(print, gcode, m_print_index);
		print->set_plate_index(i);
		m_print_index++;
	}

	//go through the print list, and delete the one not used by plate
	std::map<int, PrintBase*>::iterator it = m_print_list.begin();
	int print_index;
	std::vector<int> delete_list;
	while (it != m_print_list.end())
	{
		print_index = it->first;

		int plate_index = find_plate_by_print_index(print_index);
		if (plate_index < 0)
		{
			delete_list.push_back(print_index);
		}
		it++;
	}

	for (unsigned int index = 0; index < delete_list.size(); index++)
	{
		destroy_print(delete_list[index]);
	}

	//update the bed's position
	Vec2d pos = compute_shape_position(m_current_plate, m_plate_cols);
	m_plater->set_bed_position(pos);

	//not used
	/*if (m_plate_width == 0)
	{
		BOOST_LOG_TRIVIAL(info) << boost::format("jump to the first init state, need to re-set size!");
		Vec3d max = m_plater->get_bed().get_bounding_box(false).max;
		Vec3d min = m_plater->get_bed().get_bounding_box(false).min;
		double z = m_plater->config()->opt_float("printable_height");
		reset_size(max.x() - min.x(), max.y() - min.y(), z);
	}*/
	return ret;
}

//retruct plates structures after auto-arrangement
int PartPlateList::rebuild_plates_after_arrangement(bool recycle_plates, bool except_locked, int plate_index)
{
	int ret = 0;

	BOOST_LOG_TRIVIAL(info) << boost::format("before rebuild, plates count %1%, recycle_plates %2%") % m_plate_list.size() % recycle_plates;

	// Capture virtual-plate ownership BEFORE std::sort scrambles obj_id, keyed
	// by ModelObject* (stable across sort). Drop entries whose current bbox no
	// longer overlaps the virtual plate -- ArrangeJob may have just moved them
	// onto a real plate, and we must not re-snap them back.
	std::set<ModelObject*> sticky_virtual_objs;
	if (m_model) {
		BoundingBoxf3 virtual_bbox = unprintable_plate.get_plate_box();
		for (const auto& pr : unprintable_plate.get_obj_and_inst_set()) {
			if (pr.first < 0 || pr.first >= (int)m_model->objects.size())
				continue;
			ModelObject *obj = m_model->objects[pr.first];
			if (!obj || pr.second < 0 || pr.second >= (int)obj->instances.size())
				continue;
			BoundingBoxf3 inst_bbox = obj->instance_convex_hull_bounding_box((size_t)pr.second);
			if (virtual_bbox.intersects(inst_bbox))
				sticky_virtual_objs.insert(obj);
		}
	}

	// sort by arrange_order
	std::sort(m_model->objects.begin(), m_model->objects.end(), [](auto a, auto b) {return a->instances[0]->arrange_order < b->instances[0]->arrange_order; });
	//for (auto object : m_model->objects)
	//	std::sort(object->instances.begin(), object->instances.end(), [](auto a, auto b) {return a->arrange_order < b->arrange_order; });

	// Rewrite inst_set with post-sort obj_id. Run on ANY pre-filter entries
	// (even if all got dropped) -- otherwise stale (obj_id, inst_id) pairs
	// survive and reload_all_objects's sticky_virtual loop re-snaps the
	// just-arranged objects back to the virtual centre.
	if (m_model && !unprintable_plate.get_obj_and_inst_set().empty()) {
		unprintable_plate.clear();
		for (size_t i = 0; i < m_model->objects.size(); ++i) {
			if (!sticky_virtual_objs.count(m_model->objects[i])) continue;
			ModelObject* obj = m_model->objects[i];
			for (size_t j = 0; j < obj->instances.size(); ++j) {
				BoundingBoxf3 bbox = obj->instance_convex_hull_bounding_box(j);
				unprintable_plate.add_instance((int)i, (int)j, false, &bbox);
			}
		}
	}

	ret = reload_all_objects(except_locked, plate_index);

	if (recycle_plates)
	{
		// Sweep all empty non-locked plates (incl. middle ones); plate 0 stays via `i > 0`.
		for (unsigned int i = (unsigned int)m_plate_list.size() - 1; i > 0; --i)
		{
			if (m_plate_list[i]->empty()
				|| !m_plate_list[i]->has_printable_instances())
			{
				//delete it
				BOOST_LOG_TRIVIAL(info) << boost::format("delete plate %1% for empty") % i;
				delete_plate(i);
			}
			else if (m_plate_list[i]->is_locked()) {
				continue;
			}
			else
			{
				continue;
			}
		}
	}

#if 0
	if (m_plater != nullptr) {
		// In GUI mode
		wxGetApp().obj_list()->reload_all_plates();
	}
#endif

	if (m_plater)
		m_plater->mark_plate_toolbar_image_dirty();

	BOOST_LOG_TRIVIAL(info) << boost::format("after rebuild, plates count %1%") % m_plate_list.size();
	return ret;
}

int PartPlateList::store_to_3mf_structure(PlateDataPtrs& plate_data_list, bool with_slice_info, int plate_idx)
{
	int ret = 0;

	plate_data_list.clear();
	plate_data_list.reserve(m_plate_list.size());
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		PlateData* plate_data_item = new PlateData();
		// TODO: write if needed
		plate_data_item->filament_maps = m_plate_list[i]->get_filament_maps();
		plate_data_item->locked = m_plate_list[i]->m_locked;
		plate_data_item->plate_index = m_plate_list[i]->m_plate_index;
		plate_data_item->plate_name  = m_plate_list[i]->get_plate_name();
		BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% before load, width %2%, height %3%, size %4%!")
			%(i+1) %m_plate_list[i]->thumbnail_data.width %m_plate_list[i]->thumbnail_data.height %m_plate_list[i]->thumbnail_data.pixels.size();
		plate_data_item->plate_thumbnail.load_from(m_plate_list[i]->thumbnail_data);
		BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% after load, width %2%, height %3%, size %4%!")
			%(i+1) %plate_data_item->plate_thumbnail.width %plate_data_item->plate_thumbnail.height %plate_data_item->plate_thumbnail.pixels.size();
		plate_data_item->config.apply(*m_plate_list[i]->config());

		if (m_plate_list[i]->no_light_thumbnail_data.is_valid())
			plate_data_item->no_light_thumbnail_file = "valid_no_light";
		if (m_plate_list[i]->top_thumbnail_data.is_valid())
			plate_data_item->top_file = "valid_top";
		if (m_plate_list[i]->pick_thumbnail_data.is_valid())
			plate_data_item->pick_file = "valid_pick";

		if (m_plate_list[i]->obj_to_instance_set.size() > 0)
		{
			for (std::set<std::pair<int, int>>::iterator it = m_plate_list[i]->obj_to_instance_set.begin(); it != m_plate_list[i]->obj_to_instance_set.end(); ++it)
				plate_data_item->objects_and_instances.emplace_back(it->first, it->second);
		}

		BOOST_LOG_TRIVIAL(info) <<boost::format("plate %1%, gcode_filename=%2%, with_slice_info=%3%, slice_valid %4%, object item count %5%.") % i %
                                       PathSanitizer::sanitize(m_plate_list[i]->m_gcode_result->filename) % with_slice_info % m_plate_list[i]->is_slice_result_valid() %
                                       plate_data_item->objects_and_instances.size();

		if (with_slice_info) {
			if (m_plate_list[i]->get_slice_result() && m_plate_list[i]->is_slice_result_valid()) {
				// BBS only include current palte_idx
				if (plate_idx == i || plate_idx == PLATE_CURRENT_IDX || plate_idx == PLATE_ALL_IDX) {
					//load calibration thumbnail
					//if (m_plate_list[i]->cali_thumbnail_data.is_valid())
					//	plate_data_item->pattern_file = "valid_pattern";
					if (m_plate_list[i]->cali_bboxes_data.is_valid())
						plate_data_item->pattern_bbox_file = "valid_pattern_bbox";
					plate_data_item->gcode_file       = m_plate_list[i]->m_gcode_result->filename;
					plate_data_item->is_sliced_valid  = true;
					plate_data_item->gcode_prediction = std::to_string(
						(int) m_plate_list[i]->get_slice_result()->print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time);
					plate_data_item->toolpath_outside = m_plate_list[i]->m_gcode_result->toolpath_outside;
                    plate_data_item->timelapse_warning_code = m_plate_list[i]->m_gcode_result->timelapse_warning_code;
                    m_plate_list[i]->set_timelapse_warning_code(plate_data_item->timelapse_warning_code);
					plate_data_item->is_label_object_enabled = m_plate_list[i]->m_gcode_result->label_object_enabled;
                    plate_data_item->limit_filament_maps = m_plate_list[i]->m_gcode_result->limit_filament_maps;
                    plate_data_item->layer_filaments  = m_plate_list[i]->m_gcode_result->layer_filaments;
 					plate_data_item->filament_change_sequence = m_plate_list[i]->m_gcode_result->filament_change_sequence;
                    plate_data_item->nozzle_change_sequence = m_plate_list[i]->m_gcode_result->nozzle_change_sequence;
                    plate_data_item->optimal_assignment = m_plate_list[i]->m_gcode_result->optimal_assignment;
                    plate_data_item->pause_printing = m_plate_list[i]->m_gcode_result->pause_printing;
                    plate_data_item->first_layer_time = std::to_string(m_plate_list[i]->cali_bboxes_data.first_layer_time);
					Print *print                      = nullptr;
					m_plate_list[i]->get_print((PrintBase **) &print, nullptr, nullptr);
					if (print) {
						const PrintStatistics &ps = print->print_statistics();
						if (ps.total_weight != 0.0) {
							CNumericLocalesSetter locales_setter;
							plate_data_item->gcode_weight =wxString::Format("%.2f", ps.total_weight).ToStdString();
						}
						plate_data_item->is_support_used = print->is_support_used();
						plate_data_item->support_material_on_wipe_tower = print->support_material_on_wipe_tower();
					} else {
						BOOST_LOG_TRIVIAL(info) << boost::format("print is null!");
					}
					//parse filament info
					plate_data_item->parse_filament_info(m_plate_list[i]->get_slice_result());

					// Record mixed (virtual) filaments actually used on this plate.
					// Source is ToolOrdering::used_mixed_filaments (slots that appeared in
					// layer tools before resolve), persisted on GCodeProcessorResult / Print —
					// not print->extruders() which only reflects assignment.
					{
						std::vector<unsigned int> used_mixed;
						if (auto *slice_result = m_plate_list[i]->get_slice_result())
							used_mixed = slice_result->used_mixed_filaments;
						if (used_mixed.empty() && print)
							used_mixed = print->get_slice_used_mixed_filaments();
						if (!used_mixed.empty() && print) {
							const auto &fila_types  = print->config().filament_type.values;
							const auto &fila_colors = print->config().filament_colour.values;
							const auto &fila_comps  = print->config().filament_mixed_components.values;
							for (unsigned int fid : used_mixed) {
								PlateMixedFilamentInfo mixed_info;
								mixed_info.id = (int) fid + 1;
								if (fid < fila_types.size())  mixed_info.type       = fila_types[fid];
								if (fid < fila_colors.size()) mixed_info.color      = fila_colors[fid];
								if (fid < fila_comps.size())  mixed_info.components = fila_comps[fid];
								plate_data_item->mixed_filaments_info.push_back(mixed_info);
							}
						}
					}
				} else {
					BOOST_LOG_TRIVIAL(info) << "slice result = " << m_plate_list[i]->get_slice_result()
										<< ", result valid = " << m_plate_list[i]->is_slice_result_valid();
				}
			}
		}

		plate_data_list.push_back(plate_data_item);
	}
	BOOST_LOG_TRIVIAL(info) << boost::format("stored %1% plates!") % m_plate_list.size();

	return ret;
}

int PartPlateList::load_from_3mf_structure(PlateDataPtrs& plate_data_list, int filament_count)
{
	auto parse_values = [](const std::string& value, const char* seps, auto to_value) {
		using T = decltype(to_value(std::string()));
		std::vector<T> result;
		if (value.empty()) {
			return result;
		}
		std::vector<std::string> tokens;
		boost::split(tokens, value, boost::is_any_of(seps), boost::token_compress_on);
		for (const auto& token : tokens) {
			if (token.empty()) {
				continue;
			}
			try {
				result.emplace_back(to_value(token));
			} catch (...) {
			}
		}
		return result;
	};

	int ret = 0;

	if (plate_data_list.size() <= 0)
	{
		BOOST_LOG_TRIVIAL(error) << boost::format("no plates, should not happen!");
		return -1;
	}
	clear(true, true);
	set_filament_count(filament_count);
	for (unsigned int i = 0; i < (unsigned int)plate_data_list.size(); ++i)
	{
		int index = create_plate(false);
		m_plate_list[index]->m_locked = plate_data_list[i]->locked;
		m_plate_list[index]->config()->apply(plate_data_list[i]->config);
        m_plate_list[index]->set_plate_name(plate_data_list[i]->plate_name);

        // Check filament_map_mode compatibility
        // If quality mode or convenience mode is not supported (all extruders have same type),
        // automatically switch to flush mode
#if 0
        if (!has_different_extruder_types()) {
            FilamentMapMode current_mode = m_plate_list[index]->get_filament_map_mode();
            if (current_mode == FilamentMapMode::fmmAutoForQuality ||
                current_mode == FilamentMapMode::fmmAutoForMatch) {
                m_plate_list[index]->set_filament_map_mode(FilamentMapMode::fmmAutoForFlush);
                BOOST_LOG_TRIVIAL(info) << boost::format("plate %1% switched to flush mode (quality/convenience mode not supported)") % index;
            }
        }
#endif
		if (plate_data_list[i]->plate_index != index)
		{
			BOOST_LOG_TRIVIAL(warning) << boost::format("plate index %1% seems invalid, skip it")% plate_data_list[i]->plate_index;
		}
		BOOST_LOG_TRIVIAL(info) << boost::format("plate %1%, gcode_file %2%, is_sliced_valid %3%, toolpath_outside %4%, is_support_used %5% is_label_object_enabled %6%") % i %
                                       PathSanitizer::sanitize(plate_data_list[i]->gcode_file) % plate_data_list[i]->is_sliced_valid % plate_data_list[i]->toolpath_outside %
                                       plate_data_list[i]->is_support_used % plate_data_list[i]->is_label_object_enabled;
		//load object and instance from 3mf
		//just test for file correct or not, we will rebuild later
		/*for (std::vector<std::pair<int, int>>::iterator it = plate_data_list[i]->objects_and_instances.begin(); it != plate_data_list[i]->objects_and_instances.end(); ++it)
			m_plate_list[index]->obj_to_instance_set.insert(std::pair(it->first, it->second));*/
		if (!plate_data_list[i]->gcode_file.empty()) {
			m_plate_list[index]->m_gcode_path_from_3mf = plate_data_list[i]->gcode_file;
		}
		GCodeResult* gcode_result = nullptr;
		PrintBase* fff_print = nullptr;
		m_plate_list[index]->get_print(&fff_print, &gcode_result, nullptr);
		PrintStatistics& ps = (dynamic_cast<Print*>(fff_print))->print_statistics();
		gcode_result->print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time = atoi(plate_data_list[i]->gcode_prediction.c_str());
		ps.total_weight = atof(plate_data_list[i]->gcode_weight.c_str());
		ps.total_used_filament = 0.f;
		for (auto filament_item: plate_data_list[i]->slice_filaments_info)
		{
			ps.total_used_filament += filament_item.used_m;
		}
		ps.total_used_filament *= 1000; //koef
		gcode_result->toolpath_outside = plate_data_list[i]->toolpath_outside;
		gcode_result->label_object_enabled = plate_data_list[i]->is_label_object_enabled;
        gcode_result->support_material_on_wipe_tower = plate_data_list[i]->support_material_on_wipe_tower;
        gcode_result->timelapse_warning_code = plate_data_list[i]->timelapse_warning_code;
		gcode_result->filament_change_sequence = plate_data_list[i]->filament_change_sequence;
		gcode_result->nozzle_change_sequence   = plate_data_list[i]->nozzle_change_sequence;
		gcode_result->pause_printing            = plate_data_list[i]->pause_printing;
        m_plate_list[index]->set_timelapse_warning_code(plate_data_list[i]->timelapse_warning_code);
		m_plate_list[index]->slice_filaments_info = plate_data_list[i]->slice_filaments_info;
		gcode_result->warnings = plate_data_list[i]->warnings;
        gcode_result->filament_maps = plate_data_list[i]->filament_maps;
		gcode_result->used_mixed_filaments.clear();
		for (const auto &mixed_info : plate_data_list[i]->mixed_filaments_info) {
			if (mixed_info.id > 0)
				gcode_result->used_mixed_filaments.push_back(static_cast<unsigned int>(mixed_info.id - 1));
		}
        gcode_result->directly_used_filaments.clear();
        for (const auto &filament_info : plate_data_list[i]->slice_filaments_info) {
            if (filament_info.directly_used)
				gcode_result->directly_used_filaments.push_back(static_cast<unsigned int>(filament_info.id));
        }

		if (Print *print = dynamic_cast<Print *>(fff_print)) {
            print->set_slice_used_mixed_filaments(gcode_result->used_mixed_filaments);
            print->set_slice_directly_used_filaments(gcode_result->directly_used_filaments);
        }

		std::vector<int> nozzle_volume_type_values = parse_values(
			plate_data_list[i]->nozzle_volume_types,
			" ",
			[](const std::string& token) { return std::stoi(token); }
		);

		std::vector<double> nozzle_diameter_values = parse_values(
			plate_data_list[i]->nozzle_diameters,
			" ,",
			[](const std::string& token) { return std::stod(token); }
		);

		std::vector<NozzleVolumeType> extruder_volume_types(nozzle_volume_type_values.size(), NozzleVolumeType::nvtStandard);
		std::vector<double> nozzle_diameters(nozzle_diameter_values.size(), 0.0);

		if (!nozzle_volume_type_values.empty()) {
			for (size_t idx = 0; idx < nozzle_volume_type_values.size(); ++idx) {
				if (nozzle_volume_type_values[idx] >= 0) {
					extruder_volume_types[idx] = static_cast<NozzleVolumeType>(nozzle_volume_type_values[idx]);
				}
			}
		}
		if (!nozzle_diameter_values.empty()) {
			for (size_t idx = 0; idx < nozzle_diameter_values.size(); ++idx) {
				if (nozzle_diameter_values[idx] > 0) {
					nozzle_diameters[idx] = nozzle_diameter_values[idx];
				}
			}
		}

		auto nozzle_infos = MultiNozzleUtils::load_nozzle_infos_with_compatibility(
			plate_data_list[i]->nozzles_info,
			plate_data_list[i]->slice_filaments_info,
			plate_data_list[i]->filament_maps,
			extruder_volume_types,
			nozzle_diameter_values
		);

		std::vector<int> fil_seq(plate_data_list[i]->filament_change_sequence.begin(), plate_data_list[i]->filament_change_sequence.end());
		std::vector<int> noz_seq(plate_data_list[i]->nozzle_change_sequence.begin(), plate_data_list[i]->nozzle_change_sequence.end());
		bool enable_filament_dynamic_map =false;
        if (plate_data_list[i]->config.has("enable_filament_dynamic_map"))
            enable_filament_dynamic_map = plate_data_list[i]->config.option<ConfigOptionBool>("enable_filament_dynamic_map")->value;
		auto group_result = MultiNozzleUtils::StaticNozzleGroupResult::create(plate_data_list[i]->slice_filaments_info, nozzle_infos, fil_seq, noz_seq,enable_filament_dynamic_map);
        if (group_result)
            gcode_result->nozzle_group_result = std::make_shared<MultiNozzleUtils::StaticNozzleGroupResult>(group_result.value());
        else
            gcode_result->nozzle_group_result = nullptr;


		if (m_plater && !plate_data_list[i]->thumbnail_file.empty()) {
            BOOST_LOG_TRIVIAL(info) << boost::format("plate %1%, load thumbnail from %2%.") % (i + 1) % PathSanitizer::sanitize(plate_data_list[i]->thumbnail_file);
			if (boost::filesystem::exists(plate_data_list[i]->thumbnail_file)) {
				m_plate_list[index]->load_thumbnail_data(plate_data_list[i]->thumbnail_file, m_plate_list[index]->thumbnail_data);
				BOOST_LOG_TRIVIAL(info) <<boost::format("plate %1% after load, width %2%, height %3%, size %4%!")
					%(i+1) %m_plate_list[index]->thumbnail_data.width %m_plate_list[index]->thumbnail_data.height %m_plate_list[index]->thumbnail_data.pixels.size();
			}
		}

		if (m_plater && !plate_data_list[i]->no_light_thumbnail_file.empty()) {
			if (boost::filesystem::exists(plate_data_list[i]->no_light_thumbnail_file)) {
                BOOST_LOG_TRIVIAL(info) << boost::format("plate %1%, load no_light_thumbnail_file from %2%.") % (i + 1) % PathSanitizer::sanitize(plate_data_list[i]->no_light_thumbnail_file);
				m_plate_list[index]->load_thumbnail_data(plate_data_list[i]->no_light_thumbnail_file, m_plate_list[index]->no_light_thumbnail_data);
			}
		}

		/*if (m_plater && !plate_data_list[i]->pattern_file.empty()) {
			if (boost::filesystem::exists(plate_data_list[i]->pattern_file)) {
				//no need to load pattern data currently
				//m_plate_list[index]->load_pattern_thumbnail_data(plate_data_list[i]->pattern_file);
			}
		}*/
		if (m_plater && !plate_data_list[i]->top_file.empty()) {
			if (boost::filesystem::exists(plate_data_list[i]->top_file)) {
                BOOST_LOG_TRIVIAL(info) << boost::format("plate %1%, load top_thumbnail from %2%.") % (i + 1) % PathSanitizer::sanitize(plate_data_list[i]->top_file);
				m_plate_list[index]->load_thumbnail_data(plate_data_list[i]->top_file, m_plate_list[index]->top_thumbnail_data);
			}
		}
		if (m_plater && !plate_data_list[i]->pick_file.empty()) {
			if (boost::filesystem::exists(plate_data_list[i]->pick_file)) {
                BOOST_LOG_TRIVIAL(info) << boost::format("plate %1%, load pick_thumbnail from %2%.") % (i + 1) % PathSanitizer::sanitize(plate_data_list[i]->pick_file);
				m_plate_list[index]->load_thumbnail_data(plate_data_list[i]->pick_file, m_plate_list[index]->pick_thumbnail_data);
			}
		}
		if (m_plater && !plate_data_list[i]->pattern_bbox_file.empty()) {
			if (boost::filesystem::exists(plate_data_list[i]->pattern_bbox_file)) {
				m_plate_list[index]->load_pattern_box_data(plate_data_list[i]->pattern_bbox_file);
			}
		}

	}
	print();
	ret = reload_all_objects();
	print();

	// Deliberately do not decide the placed-flag here: needed config isn't fully applied yet
	// at this point in the 3mf-load sequence. The real decision happens later once config and
	// wipe_tower_x/y are fully restored.

	return ret;
}

//load gcode files
int PartPlateList::load_gcode_files()
{
	int ret = 0;

	//only do this while m_plater valid for gui mode
	if (!m_plater)
		return ret;

	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		if (!m_plate_list[i]->m_gcode_path_from_3mf.empty()) {
			//the same as plater::priv::update_print_volume_state();
			//BoundingBoxf3   print_volume = m_plate_list[i]->get_bounding_box(false);
			//print_volume.max(2) = this->m_plate_height;
			//print_volume.min(2) = -1e10;
			m_model->update_print_volume_state({m_plate_list[i]->get_shape(), (double)this->m_plate_height, m_plate_list[i]->get_extruder_areas(), m_plate_list[i]->get_extruder_heights() });

			if (!m_plate_list[i]->load_gcode_from_file(m_plate_list[i]->m_gcode_path_from_3mf))
				ret ++;
		}
	}

	BOOST_LOG_TRIVIAL(trace) << boost::format("totally got %1% gcode files") % ret;

	return ret;
}

void PartPlateList::print() const
{
	BOOST_LOG_TRIVIAL(trace) << boost::format("PartPlateList %1%, m_plate_count %2%, current_plate %3%, print_count %4%, current print index %5%, plate cols %6%") % this % m_plate_count % m_current_plate % m_print_list.size() % m_print_index % m_plate_cols;
	BOOST_LOG_TRIVIAL(trace) << boost::format("m_plate_width %1%, m_plate_depth %2%, m_plate_height %3%, plate count %4%\nplate list:") % m_plate_width % m_plate_depth % m_plate_height % m_plate_list.size();
	for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
	{
		BOOST_LOG_TRIVIAL(trace) << boost::format("the %1%th plate") % i;
		m_plate_list[i]->print();
	}
	BOOST_LOG_TRIVIAL(trace) << boost::format("the unprintable plate:");
	unprintable_plate.print();

	flush_logs();
	return;
}

bool PartPlateList::is_load_bedtype_textures = false;
bool PartPlateList::is_load_extruder_only_area_textures = false;
bool PartPlateList::is_load_cali_texture     = false;

void PartPlateList::BedTextureInfo::TexturePart::update_buffer()
{
	if (w == 0 || h == 0) {
		return;
	}

	Pointfs rectangle;
	rectangle.push_back(Vec2d(x, y));
	rectangle.push_back(Vec2d(x+w, y));
	rectangle.push_back(Vec2d(x+w, y+h));
	rectangle.push_back(Vec2d(x, y+h));
	ExPolygon poly;

	for (int i = 0; i < 4; i++) {
		const Vec2d & p = rectangle[i];
		for (auto& p : rectangle) {
			Vec2d pp = Vec2d(p.x() + offset.x(), p.y() + offset.y());
			poly.contour.append({ scale_(pp(0)), scale_(pp(1)) });
		}
	}

	if (!buffer) buffer = new GLModel();
    buffer->reset();
    if (!buffer->init_model_from_poly(triangulate_expolygon_2f(poly, NORMALS_UP), GROUND_Z + 0.02f)) {
		BOOST_LOG_TRIVIAL(error) << "Unable to create buffer triangles\n";
	}
}

void PartPlateList::BedTextureInfo::TexturePart::reset()
{
    if (texture) {
        texture->reset();
        delete texture;
    }
    if (buffer) {
        release_vbo();
        delete buffer;
    }
}

void PartPlateList::BedTextureInfo::TexturePart::release_vbo()
{
    if (vbo_id != 0) {
        glsafe(::glDeleteBuffers(1, &vbo_id));
        vbo_id = 0;
    }
}

void PartPlateList::BedTextureInfo::reset()
{
    for (size_t i = 0; i < parts.size(); i++)
        parts[i].reset();
}

void PartPlateList::BedTextureInfo::apply_bottom_texture(
    TexturePart &               part,
    const std::string &         left_bottom_base,
    const std::string &         bottom_base,
    const std::string &         bind_name,
    const std::string &         bottom_texture_end_name,
    const std::array<float, 4> &bottom_rect,
    const std::array<float, 4> &bottom_rect_longer,
    BedType                     bed_type,
    const std::vector<std::string> &longer_ignore_list)
{
    bool ignore_longer = false; //  Skip bottom_texture_rect_longer when current bed type is in the ignore list.
    if (!longer_ignore_list.empty()) {
        const t_config_enum_values &enum_keys_map = ConfigOptionEnum<BedType>::get_enum_values();
        std::string                 plate_name;
        for (const auto &elem : enum_keys_map) {
            if (elem.second == bed_type) {
                plate_name = elem.first;
                break;
            }
        }
        if (!plate_name.empty())
            ignore_longer = std::find(longer_ignore_list.begin(), longer_ignore_list.end(), plate_name) != longer_ignore_list.end();
    }
    if (!bind_name.empty()) {//bind machine logic
        // Highest priority: independent SVG keyed by resource_bind_name.
        std::string name = left_bottom_base + "_" + bind_name + ".svg";
        if (!ignore_longer && bottom_rect_longer[2] > 0.f) {
            part = TexturePart(bottom_rect_longer[0], bottom_rect_longer[1],
                               bottom_rect_longer[2], bottom_rect_longer[3], name);
        } else if (bottom_rect[2] > 0.f) {
            part = TexturePart(bottom_rect[0], bottom_rect[1],
                               bottom_rect[2], bottom_rect[3], name);
        } else {
            part.update_file(name);
        }
        return;
    }
    //old logic
    if (!bottom_texture_end_name.empty() && bottom_rect[2] > 0.f) {
        std::string name = bottom_base + "_" + bottom_texture_end_name + ".svg";
        part = TexturePart(bottom_rect[0], bottom_rect[1], bottom_rect[2], bottom_rect[3], name);
    } else if (!ignore_longer && bottom_rect_longer[2] > 0.f) {
        part.update_pos(bottom_rect_longer[0], bottom_rect_longer[1],
                        bottom_rect_longer[2], bottom_rect_longer[3]);
    } else if (bottom_rect[2] > 0.f) {
        part.update_pos(bottom_rect[0], bottom_rect[1], bottom_rect[2], bottom_rect[3]);
    }
}

void PartPlateList::init_bed_type_info(const VendorProfile::PrinterModel *printer_model, int current_extruder_count)
{
    BedTextureInfo::TexturePart st_part1(10, 52, 8.393f, 192, "bbl_bed_st_left.svg");
    BedTextureInfo::TexturePart st_part2(74, -10, 148, 12, "bbl_bed_st_bottom.svg");
    BedTextureInfo::TexturePart pc_part1(10, 52, 8.393f, 192, "bbl_bed_pc_left.svg");
    BedTextureInfo::TexturePart pc_part2(74, -10, 148, 12, "bbl_bed_pc_bottom.svg");
    BedTextureInfo::TexturePart ep_part1(10, 52, 8.393f, 192, "bbl_bed_ep_left.svg");
    BedTextureInfo::TexturePart ep_part2(74, -10, 148, 12, "bbl_bed_ep_bottom.svg");
    BedTextureInfo::TexturePart pei_part1(10, 52, 8.393f, 192, "bbl_bed_pei_left.svg");
    BedTextureInfo::TexturePart pei_part2(74, -10, 148, 12, "bbl_bed_pei_bottom.svg");
    BedTextureInfo::TexturePart effect_part1(10, 52, 8.393f, 192, "bbl_bed_3de_left.svg");
    BedTextureInfo::TexturePart effect_part2(74, -10, 148, 12, "bbl_bed_3de_bottom.svg");
    BedTextureInfo::TexturePart pte_part1(10, 52, 8.393f, 192, "bbl_bed_pte_left.svg");
    BedTextureInfo::TexturePart pte_part2(74, -10, 148, 12, "bbl_bed_pte_bottom.svg");
    auto bed_texture_maps = printer_model ? printer_model->get_bed_texture_maps() : wxGetApp().plater()->get_bed_texture_maps();
    std::string bottom_texture_end_name = bed_texture_maps.find("bottom_texture_end_name") != bed_texture_maps.end() ? bed_texture_maps["bottom_texture_end_name"] : "";
    std::string bottom_texture_rect_str = bed_texture_maps.find("bottom_texture_rect") != bed_texture_maps.end() ? bed_texture_maps["bottom_texture_rect"] : "";
    std::string bottom_texture_rect_longer_str = bed_texture_maps.find("bottom_texture_rect_longer") != bed_texture_maps.end() ? bed_texture_maps["bottom_texture_rect_longer"] : "";
    std::string middle_texture_rect_str = bed_texture_maps.find("middle_texture_rect") != bed_texture_maps.end() ? bed_texture_maps["middle_texture_rect"] : "";
    std::string use_double_extruder_default_texture = bed_texture_maps.find("use_double_extruder_default_texture") != bed_texture_maps.end() ? bed_texture_maps["use_double_extruder_default_texture"] : "";
    std::array<float, 4> bottom_texture_rect = {0, 0, 0, 0}, bottom_texture_rect_longer = {0, 0, 0, 0}, middle_texture_rect = {0, 0, 0, 0};
    if (bottom_texture_rect_str.size() > 0) {
        std::vector<std::string> items;
        boost::algorithm::erase_all(bottom_texture_rect_str, " ");
        boost::split(items, bottom_texture_rect_str, boost::is_any_of(","));
        if (items.size() == 4) {
            for (int i = 0; i < items.size(); i++) {
                bottom_texture_rect[i] = std::atof(items[i].c_str());
            }
        }
    }
    if (bottom_texture_rect_longer_str.size() > 0) {
        std::vector<std::string> items;
        boost::algorithm::erase_all(bottom_texture_rect_longer_str, " ");
        boost::split(items, bottom_texture_rect_longer_str, boost::is_any_of(","));
        if (items.size() == 4) {
            for (int i = 0; i < items.size(); i++) {
                bottom_texture_rect_longer[i] = std::atof(items[i].c_str());
            }
        }
    }
    if (middle_texture_rect_str.size() > 0) {
        std::vector<std::string> items;
        boost::algorithm::erase_all(middle_texture_rect_str, " ");
        boost::split(items, middle_texture_rect_str, boost::is_any_of(","));
        if (items.size() == 4) {
            for (int i = 0; i < items.size(); i++) {
                middle_texture_rect[i] = std::atof(items[i].c_str());
            }
        }
    }
    auto is_single_extruder = current_extruder_count > 0 ? current_extruder_count == 1 : wxGetApp().preset_bundle->get_printer_extruder_count() == 1;
    bool use_double_extruder_texture = !is_single_extruder || use_double_extruder_default_texture == "true";
    if (use_double_extruder_texture) {
        const VendorProfile::PrinterModel *pm_for_bind = printer_model;
        if (!pm_for_bind && wxGetApp().plater())
            pm_for_bind = wxGetApp().plater()->get_curr_printer_model();
        const std::string bind_name = pm_for_bind ? pm_for_bind->resource_bind_name : std::string();
        static const std::vector<std::string> empty_longer_ignore_list;
        const std::vector<std::string> &longer_ignore_list =
            pm_for_bind ? pm_for_bind->bottom_texture_rect_longer_ignore_list : empty_longer_ignore_list;
        auto &bottom_rect        = bottom_texture_rect;
        auto &bottom_rect_longer = bottom_texture_rect_longer;
        auto &middle_rect        = middle_texture_rect;

        pte_part1 = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_pte_middle.svg");
        if (middle_rect[2] > 0.f) {
            pte_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_pte_middle.svg");
        }
        pte_part2 = BedTextureInfo::TexturePart(45, -14.5, 70, 8, "bbl_bed_pte_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(pte_part2, "bbl_bed_pte_left_bottom", "bbl_bed_pte_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             btPTE, longer_ignore_list);

        pei_part1  = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_pei_middle.svg");
        if (middle_rect[2] > 0.f) {
            pei_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_pei_middle.svg");
        }
        pei_part2  = BedTextureInfo::TexturePart(45, -14.5, 70, 8, "bbl_bed_pei_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(pei_part2, "bbl_bed_pei_left_bottom", "bbl_bed_pei_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             btPEI, longer_ignore_list);

        effect_part1 = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_3de_middle.svg");
        if (middle_rect[2] > 0.f) {
            effect_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_3de_middle.svg");
        }
        effect_part2 = BedTextureInfo::TexturePart(45, -14.5, 70, 8, "bbl_bed_3de_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(effect_part2, "bbl_bed_3de_left_bottom", "bbl_bed_3de_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             bt3DEffect, longer_ignore_list);

        st_part1 = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_st_middle.svg");
        if (middle_rect[2] > 0.f) {
            st_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_st_middle.svg");
        }
        st_part2 = BedTextureInfo::TexturePart(45, -14.5, 260, 8, "bbl_bed_st_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(st_part2, "bbl_bed_st_left_bottom", "bbl_bed_st_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             btSuperTack, longer_ignore_list);

        ep_part1 = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_ep_middle.svg");
        if (middle_rect[2] > 0.f) {
            ep_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_ep_middle.svg");
        }
        ep_part2 = BedTextureInfo::TexturePart(45, -14.5, 260, 8, "bbl_bed_ep_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(ep_part2, "bbl_bed_ep_left_bottom", "bbl_bed_ep_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             btEP, longer_ignore_list);

        pc_part1 = BedTextureInfo::TexturePart(57, 300, 236.12f, 10.f, "bbl_bed_pc_middle.svg");
        if (middle_rect[2] > 0.f) {
            pc_part1 = BedTextureInfo::TexturePart(middle_rect[0], middle_rect[1], middle_rect[2], middle_rect[3], "bbl_bed_pc_middle.svg"); }
        pc_part2 = BedTextureInfo::TexturePart(45, -14.5, 70, 8, "bbl_bed_pc_left_bottom.svg");
        BedTextureInfo::apply_bottom_texture(pc_part2, "bbl_bed_pc_left_bottom", "bbl_bed_pc_bottom",
                                             bind_name, bottom_texture_end_name, bottom_rect, bottom_rect_longer,
                                             btPC, longer_ignore_list);

        m_allow_bed_type_in_double_nozzle.clear();
        auto bed_types = wxGetApp().plater()->sidebar().get_cur_combox_bed_types();
        for (int i = 0; i < bed_types.size(); i++) {
            m_allow_bed_type_in_double_nozzle[bed_types[i]] = true;
        }
    } else {
        if (bottom_texture_end_name.size() > 0) {
            st_part2.update_file("bbl_bed_st_bottom_" + bottom_texture_end_name + ".svg");
            pc_part2.update_file("bbl_bed_pc_bottom_" + bottom_texture_end_name + ".svg");
            ep_part2.update_file("bbl_bed_ep_bottom_" + bottom_texture_end_name + ".svg");
            pei_part2.update_file("bbl_bed_pei_bottom_" + bottom_texture_end_name + ".svg");
            effect_part2.update_file("bbl_bed_3de_bottom_" + bottom_texture_end_name + ".svg");
            pte_part2.update_file("bbl_bed_pte_bottom_" + bottom_texture_end_name + ".svg");
        }
    }

	for (size_t i = 0; i < btCount; i++) {
		bed_texture_info[i].reset();
		bed_texture_info[i].parts.clear();
	}
    bed_texture_info[btSuperTack].parts.push_back(st_part1);
    bed_texture_info[btSuperTack].parts.push_back(st_part2);
	bed_texture_info[btPC].parts.push_back(pc_part1);
	bed_texture_info[btPC].parts.push_back(pc_part2);
	bed_texture_info[btEP].parts.push_back(ep_part1);
	bed_texture_info[btEP].parts.push_back(ep_part2);
	bed_texture_info[btPEI].parts.push_back(pei_part1);
	bed_texture_info[btPEI].parts.push_back(pei_part2);
	bed_texture_info[bt3DEffect].parts.push_back(effect_part1);
	bed_texture_info[bt3DEffect].parts.push_back(effect_part2);
	bed_texture_info[btPTE].parts.push_back(pte_part1);
	bed_texture_info[btPTE].parts.push_back(pte_part2);

	auto  bed_ext     = get_extents(m_shape);
	int   bed_width   = bed_ext.size()(0);
	int   bed_height  = bed_ext.size()(1);
    float base_width  = 256;//standard 256*256 for single_extruder
    float base_height = 256;
    if (use_double_extruder_texture) { // standard 350*325 for double_extruder
        base_width  = bed_width;
        base_height = bed_height;
    }
    float x_rate      = bed_width / base_width;
    float y_rate      = bed_height / base_height;
    for (int i = 0; i < btCount; i++) {
        for (int j = 0; j < bed_texture_info[i].parts.size(); j++) {
            if (j == 0 && (bed_width == 180 && bed_height == 180) && is_single_extruder) {
                bed_texture_info[i].parts[j].x = 10;
                bed_texture_info[i].parts[j].y = 35;
            } else {
                bed_texture_info[i].parts[j].x *= x_rate;
                bed_texture_info[i].parts[j].y *= y_rate;
            }
            bed_texture_info[i].parts[j].w *= x_rate;
            bed_texture_info[i].parts[j].h *= y_rate;
            bed_texture_info[i].parts[j].update_buffer();
        }
    }
}

bool PartPlateList::calc_extruder_only_area(Rect &left_only_rect, Rect &right_only_rect)
{
    auto                convert_to_rect         = [](const Pointfs &pts, Rect &rect) {
		rect.x = pts[0].x();
        rect.y = pts[0].y();
        rect.w = pts[1].x() - pts[0].x();
        rect.h = pts[2].y() - pts[1].y();
    };
    auto is_single_extruder = wxGetApp().preset_bundle->get_printer_extruder_count() ==1;
    if (is_single_extruder) {
		return false;
	}
    if (m_extruder_areas.size() == 2) {
        Rect printable_rect, left_extruder_printable_area, right_extruder_printable_area;
        convert_to_rect(m_shape, printable_rect);
        convert_to_rect(m_extruder_areas[0], left_extruder_printable_area);
        convert_to_rect(m_extruder_areas[1], right_extruder_printable_area);
        left_only_rect.x = left_extruder_printable_area.x;
        left_only_rect.y = left_extruder_printable_area.y;
        left_only_rect.w = printable_rect.w - right_extruder_printable_area.w;
        left_only_rect.h = left_extruder_printable_area.h;

        right_only_rect.x = left_extruder_printable_area.x + left_extruder_printable_area.w;
        right_only_rect.y = right_extruder_printable_area.y;
        right_only_rect.w = printable_rect.w - left_extruder_printable_area.w;
        right_only_rect.h = right_extruder_printable_area.h;
        if (left_only_rect.w < 0 || right_only_rect.w < 0) {
			return false;
		}
        return true;
	}
    return false;
}

bool PartPlateList::init_extruder_only_area_info()
{
    Rect left_only_rect,  right_only_rect;
    auto ok = calc_extruder_only_area(left_only_rect, right_only_rect);
    if (!ok) { return false; }
    float  base_width  = 25.f;
    float  base_height = 320.f;
    float  left_x_rate = left_only_rect.w / base_width;
    float  left_y_rate = left_only_rect.h / base_height;
    bool   is_zh       = wxGetApp().app_config->get("language") == "zh_CN";
    Vec4f  base_left(-6.f, -75.f, 12.f, 150.f);
    if (is_zh) {
		base_left = Vec4f(-5.5f, -76.f, 12.f, 150.f);
    }
    base_left[0]   = base_left[0] * left_x_rate + left_only_rect.x + left_only_rect.w / 2.f;
    base_left[1]   = base_left[1] * left_y_rate + left_only_rect.y + left_only_rect.h / 2.f;
    base_left[2]   = base_left[2] * left_x_rate;
    base_left[3]   = base_left[3] * left_y_rate;
    Vec4f   base_right(-5.5f, -75.f, 12.f, 150.f);
    if (is_zh) {
        base_right = Vec4f(-4.5f, -76.f, 12.f, 150.f);
    }
    float right_x_rate = right_only_rect.w / base_width;
    float right_y_rate = right_only_rect.h / base_height;
    base_right[0]                   = base_right[0] * right_x_rate + right_only_rect.x + right_only_rect.w / 2.f;
    base_right[1]                   = base_right[1] * right_y_rate + right_only_rect.y + right_only_rect.h / 2.f;
    base_right[2]                   = base_right[2] * right_x_rate;
    base_right[3]                   = base_right[3] * right_y_rate;
    BedTextureInfo::TexturePart left_part(base_left[0], base_left[1], base_left[2], base_left[3], "left_extruder_only_area.svg");
    BedTextureInfo::TexturePart left_ch_part(base_left[0], base_left[1], base_left[2], base_left[3], "left_extruder_only_area_ch.svg");
    BedTextureInfo::TexturePart right_part(base_right[0], base_right[1], base_right[2], base_right[3], "right_extruder_only_area.svg");
    BedTextureInfo::TexturePart right_ch_part(base_right[0], base_right[1], base_right[2], base_right[3], "right_extruder_only_area_ch.svg");

    for (size_t i = 0; i < (unsigned char) ExtruderOnlyAreaType::btAreaCount; i++) {
        extruder_only_area_info[i].reset();
        extruder_only_area_info[i].parts.clear();
    }
    extruder_only_area_info[(unsigned char) ExtruderOnlyAreaType::Engilish].parts.push_back(left_part);
    if (base_right[2]>5) {//width should >5
        extruder_only_area_info[(unsigned char) ExtruderOnlyAreaType::Engilish].parts.push_back(right_part);
    }
    extruder_only_area_info[(unsigned char) ExtruderOnlyAreaType::Chinese].parts.push_back(left_ch_part);
    if (base_right[2] > 5) { // width should >5
        extruder_only_area_info[(unsigned char) ExtruderOnlyAreaType::Chinese].parts.push_back(right_ch_part);
    }

    for (int i = 0; i < (unsigned char) ExtruderOnlyAreaType::btAreaCount; i++) {
        for (int j = 0; j < extruder_only_area_info[i].parts.size(); j++) {
            extruder_only_area_info[i].parts[j].update_buffer();
        }
    }
    return true;
}

void PartPlateList::load_bedtype_textures(const VendorProfile::PrinterModel *printer_model, int current_extruder_count)
{
	if (PartPlateList::is_load_bedtype_textures) return;

    init_bed_type_info(printer_model, current_extruder_count);
	GLint max_tex_size = OpenGLManager::get_gl_info().get_max_tex_size();
	GLint logo_tex_size = (max_tex_size < 2048) ? max_tex_size : 2048;
	for (int i = 0; i < (unsigned int)btCount; ++i) {
		for (int j = 0; j < bed_texture_info[i].parts.size(); j++) {
			std::string filename = resources_dir() + "/images/" + bed_texture_info[i].parts[j].filename;
			if (boost::filesystem::exists(filename)) {
				PartPlateList::bed_texture_info[i].parts[j].texture = new GLTexture();
				if (!PartPlateList::bed_texture_info[i].parts[j].texture->load_from_svg_file(filename, true, false, false, logo_tex_size)) {
					BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % filename;
				}
			} else {
				BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % filename;
			}
		}
	}
	PartPlateList::is_load_bedtype_textures = true;
}

void PartPlateList::load_extruder_only_area_textures() {
    if (PartPlateList::is_load_extruder_only_area_textures) return;

    auto ok  = init_extruder_only_area_info();
    if (!ok) {
        PartPlateList::is_load_extruder_only_area_textures = true;
        return;
    }
    GLint max_tex_size  = OpenGLManager::get_gl_info().get_max_tex_size();
    GLint logo_tex_size = (max_tex_size < 2048) ? max_tex_size : 2048;
    for (int i = 0; i < (unsigned int) ExtruderOnlyAreaType::btAreaCount; ++i) {
        for (int j = 0; j < extruder_only_area_info[i].parts.size(); j++) {
            std::string filename = resources_dir() + "/images/" + extruder_only_area_info[i].parts[j].filename;
            if (boost::filesystem::exists(filename)) {
                PartPlateList::extruder_only_area_info[i].parts[j].texture = new GLTexture();
                if (!PartPlateList::extruder_only_area_info[i].parts[j].texture->load_from_svg_file(filename, true, false, false, logo_tex_size)) {
                    BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % filename;
                }
            } else {
                BOOST_LOG_TRIVIAL(warning) << boost::format("load logo texture from %1% failed!") % filename;
            }
        }
    }
    PartPlateList::is_load_extruder_only_area_textures = true;
}

void PartPlateList::init_cali_texture_info()
{
	BedTextureInfo::TexturePart cali_line(18, 2, 224, 16, "bbl_cali_lines.svg");
	cali_texture_info.parts.push_back(cali_line);

	for (int j = 0; j < cali_texture_info.parts.size(); j++) {
		cali_texture_info.parts[j].update_buffer();
	}
}

void PartPlateList::load_cali_textures()
{
	if (PartPlateList::is_load_cali_texture) return;

	init_cali_texture_info();
	GLint max_tex_size = OpenGLManager::get_gl_info().get_max_tex_size();
	GLint logo_tex_size = (max_tex_size < 2048) ? max_tex_size : 2048;
	for (int i = 0; i < (unsigned int)btCount; ++i) {
		for (int j = 0; j < cali_texture_info.parts.size(); j++) {
			std::string filename = resources_dir() + "/images/" + cali_texture_info.parts[j].filename;
			if (boost::filesystem::exists(filename)) {
				PartPlateList::cali_texture_info.parts[j].texture = new GLTexture();
				if (!PartPlateList::cali_texture_info.parts[j].texture->load_from_svg_file(filename, true, false, false, logo_tex_size)) {
					BOOST_LOG_TRIVIAL(warning) << boost::format("load cali texture from %1% failed!") % filename;
				}
			}
			else {
				BOOST_LOG_TRIVIAL(warning) << boost::format("load cali texture from %1% failed!") % filename;
			}
		}
	}
	PartPlateList::is_load_cali_texture = true;
}

void PartPlateList::on_extruder_count_changed(int extruder_count)
{
    for (unsigned int i = 0; i < (unsigned int) m_plate_list.size(); ++i) {
        m_plate_list[i]->on_extruder_count_changed(extruder_count);
    }
    BOOST_LOG_TRIVIAL(info) << boost::format("extruder_count=%1%")%extruder_count;
}

void PartPlateList::set_filament_count(int filament_count)
{
    m_filament_count = filament_count;
    for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
    {
        m_plate_list[i]->set_filament_count(filament_count);
    }
    BOOST_LOG_TRIVIAL(info) << boost::format("filament_count=%1%")%filament_count;
}

void PartPlateList::on_filament_added(int filament_count)
{
    m_filament_count++;
    for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
    {
        m_plate_list[i]->on_filament_added();
    }
    BOOST_LOG_TRIVIAL(info) << boost::format("filament_count=%1%")%filament_count;
}

void PartPlateList::on_filament_deleted(int filament_count, int filament_id)
{
    m_filament_count--;
    for (unsigned int i = 0; i < (unsigned int)m_plate_list.size(); ++i)
    {
        m_plate_list[i]->on_filament_deleted(filament_count, filament_id);
    }
    BOOST_LOG_TRIVIAL(info) << "filament_count=" << filament_count << " " << KV(log_key::filament_id, filament_id);
}

}//end namespace GUI
}//end namespace slic3r
