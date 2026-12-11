#include "libslic3r/libslic3r.h"
#include "GLCanvas3D.hpp"
#include "WipeTowerPlacement.hpp"
#include "Overview/AssemblyStepsUtils.hpp"
#include "Overview/OverviewUtils.hpp"

#include <chrono>
#include <igl/unproject.h>
#include <wx/string.h>

#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Technologies.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/PresetBundle.hpp"

#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/BackgroundSlicingProcess.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/Tab.hpp"
#include "slic3r/GUI/GUI_Preview.hpp"
#include "slic3r/GUI/OpenGLManager.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/Utils/UndoRedo.hpp"
#include "slic3r/GUI/Gizmos/GLGizmoPainterBase.hpp"
#include "slic3r/GUI/BitmapCache.hpp"
#include "slic3r/Utils/MacDarkMode.hpp"
#include "slic3r/GUI/GuiColor.hpp"
#include "slic3r/GUI/UIHelpers/ImGuiFilamentWidgets.hpp"

#include "WipeTowerDialog.hpp"
#include "GLToolbar.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_Colors.hpp"
#include "Mouse3DController.hpp"
#include "I18N.hpp"
#include "NotificationManager.hpp"
#include "format.hpp"
#include "DailyTips.hpp"
#include "FilamentMapDialog.hpp"
#include "FilamentMapPanel.hpp"
#include "DeviceCore/DevConfigUtil.h"
#include "../Utils/CpuMemory.hpp"
#include "../Utils/HelioDragon.hpp"
#if ENABLE_RETINA_GL
#include "slic3r/Utils/RetinaHelper.hpp"
#endif
#ifdef __APPLE__
#include "libslic3r/MacUtils.hpp"
#endif
#include <GL/glew.h>

#include <wx/glcanvas.h>
#include <wx/bitmap.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/settings.h>
#include <wx/tooltip.h>
#include <wx/debug.h>
#include <wx/fontutil.h>
// Print now includes tbb, and tbb includes Windows. This breaks compilation of wxWidgets if included before wx.
#include "libslic3r/Print.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "GCodeViewer.hpp"

#include "wxExtensions.hpp"

#include <tbb/parallel_for.h>
#include <tbb/spin_mutex.h>

#include <boost/algorithm/string/predicate.hpp>

#include <iostream>
#include <float.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <tuple>
#include <unordered_map>

#define TINYBVH_NO_SIMD
#ifdef _WINDOWS_
#ifdef MessageBox
#undef MessageBox
#endif
#define MessageBox MessageBoxA
#endif
#define TINYBVH_IMPLEMENTATION
#include "../../tinybvh/tiny_bvh.h"
#undef TINYBVH_IMPLEMENTATION
#ifdef _WINDOWS_
#undef MessageBox
#endif
#undef TINYBVH_NO_SIMD

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <imgui/imgui_internal.h>
#include <imguizmo/ImGuizmo.h>
#include "libslic3r/Log.hpp"
#ifdef __APPLE__
#include "MacIME.hpp"
#endif

static const float SLIDER_DEFAULT_RIGHT_MARGIN  = 10.0f;
static const float SLIDER_DEFAULT_BOTTOM_MARGIN = 10.0f;
static const float SLIDER_RIGHT_MARGIN          = 124.0f;
static const float SLIDER_BOTTOM_MARGIN         = 64.0f;

float GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[3] = { 0.906f, 0.906f, 0.906f };
float GLCanvas3D::DEFAULT_BG_LIGHT_COLOR_DARK[3] = { 0.329f, 0.329f, 0.353f };
float GLCanvas3D::ERROR_BG_LIGHT_COLOR[3] = { 0.753f, 0.192f, 0.039f };
float GLCanvas3D::ERROR_BG_LIGHT_COLOR_DARK[3] = { 0.753f, 0.192f, 0.039f };

void GLCanvas3D::update_render_colors()
{
    GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[0] = RenderColor::colors[RenderCol_3D_Background].x;
    GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[1] = RenderColor::colors[RenderCol_3D_Background].y;
    GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[2] = RenderColor::colors[RenderCol_3D_Background].z;
}

void GLCanvas3D::load_render_colors()
{
    RenderColor::colors[RenderCol_3D_Background] = ImVec4(GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[0],
                                                          GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[1],
                                                          GLCanvas3D::DEFAULT_BG_LIGHT_COLOR[2],
                                                          1.0f);
}

//static constexpr const float AXES_COLOR[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };

// Number of floats
static constexpr const size_t MAX_VERTEX_BUFFER_SIZE     = 131072 * 6; // 3.15MB
// Reserve size in number of floats.
static constexpr const size_t VERTEX_BUFFER_RESERVE_SIZE = 131072 * 2; // 1.05MB
// Reserve size in number of floats, maximum sum of all preallocated buffers.
//static constexpr const size_t VERTEX_BUFFER_RESERVE_SIZE_SUM_MAX = 1024 * 1024 * 128 / 4; // 128MB

namespace Slic3r {
namespace GUI {

bool                                        GLCanvas3D::s_enable_bvh = true;
std::vector<GLCanvas3D::IsolatedVolumeInfo> GLCanvas3D::s_isolated_volumes;
int                                         GLCanvas3D::s_assemble_candidate_volumes_size;
bool                                        GLCanvas3D::s_isolated_notification_shown = false;
int                                         GLCanvas3D::s_assemble_ratio = 0;
int                                         GLCanvas3D::s_assemble_volume_ratio = 0;
bool                                        GLCanvas3D::s_far_from_origin_notification_shown = false;
BoundingBoxf3                               GLCanvas3D::s_bvh_primary_bounds;
double                                      GLCanvas3D::s_expand_bvh_box_dist = 50.0;
BoundingBoxf3                               GLCanvas3D::s_bvh_expanded_bounds;
BoundingBoxf3                               GLCanvas3D::s_first_primary_bounds;

#ifdef __WXGTK3__
// wxGTK3 seems to simulate OSX behavior in regard to HiDPI scaling support.
RetinaHelper::RetinaHelper(wxWindow* window) : m_window(window), m_self(nullptr) {}
RetinaHelper::~RetinaHelper() {}
float RetinaHelper::get_scale_factor() { return float(m_window->GetContentScaleFactor()); }
#endif // __WXGTK3__

// Fixed the collision between BuildVolume::Type::Convex and macro Convex defined inside /usr/include/X11/X.h that is included by WxWidgets 3.0.
#if defined(__linux__) && defined(Convex)
#undef Convex
#endif


std::string get_object_limited_text() {
    std::string object_limited_text = _u8L("An object is placed in the left/right nozzle-only area or exceeds the printable height of the left nozzle.\n"
            "Please ensure the filaments used by this object are not arranged to other nozzles.");
    return object_limited_text;
}

// serve as a text container, not the real text
std::string& get_object_clashed_text() {
    static std::string object_clashed_text = _u8L("An object is laid over the boundary of plate or exceeds the height limit.\n"
            "Please solve the problem by moving it totally on or off the plate, and confirming that the height is within the build volume.");
    return object_clashed_text;
}

std::string& get_left_extruder_unprintable_text() {
    static std::string left_unprintable_text;
    return left_unprintable_text;
}

std::string& get_right_extruder_unprintable_text() {
    static std::string right_unprintable_text;
    return right_unprintable_text;
}

std::string& get_nozzle_filament_incompatible_text() {
    static std::string nozzle_filament_incompatible_text;
    return nozzle_filament_incompatible_text;
}

std::string& get_filament_mixture_warning_text(){
    static std::string filament_mixture_warning_text;
    return filament_mixture_warning_text;
}
std::string &get_filament_flow_warning_text()
{
    static std::string filament_flow_warning_text;
    return filament_flow_warning_text;
}
std::string& get_tpu_nozzle_multi_filaments_warning_text()
{
    static std::string tpu_nozzle_multi_filaments_warning_text;
    return tpu_nozzle_multi_filaments_warning_text;
}

std::string& get_high_temp_wrapping_warning_text()
{
    static std::string high_temp_wrapping_warning_text;
    return high_temp_wrapping_warning_text;
}

static std::string& get_single_extruder_mixed_filament_warning_text()
{
    static std::string text;
    return text;
}

static std::string format_number(float value)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision((static_cast<int>(value * 10) % 10 == 0) ? 0 : 1) << value;
    return oss.str();
}

static float get_window_pixel_scale(float content_scale)
{
    float scale = content_scale;
#ifdef _WIN32
    // wxMouseEvent coordinates on Windows are already physical pixels; divide out DPI scale so rotation matches logical pixels.
    const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
    scale *= float(dpi) / float(DPI_DEFAULT);
#endif
    return scale < 1.f ? 1.f : scale;
}

static float get_rotate_rad_per_px(float pixel_scale)
{
    const std::string level = wxGetApp().app_config->get("rotate_sensitivity");
    float degrees = 0.4f;
    if (level == "low")
        degrees = 0.2f;
    else if (level == "high")
        degrees = 0.8f;
    return degrees * float(PI) / 180.f / std::max(1.f, pixel_scale);
}

enum class ViewportOrbitMode { CameraTarget, PlateCenter, AtMouse };

static ViewportOrbitMode get_viewport_orbit_mode(const AppConfig& config)
{
    const std::string mode = config.get("viewport_orbit_mode");
    if (mode == "at_mouse")
        return ViewportOrbitMode::AtMouse;
    if (mode == "plate_center" || (mode.empty() && config.get_bool("viewport_orbit_around_plate")))
        return ViewportOrbitMode::PlateCenter;
    return ViewportOrbitMode::CameraTarget;
}

wxString filament_printable_error_msg;

GLModel GLCanvas3D::s_full_screen_mesh;

GLCanvas3D::LayersEditing::~LayersEditing()
{
    if (m_z_texture_id != 0) {
        glsafe(::glDeleteTextures(1, &m_z_texture_id));
        m_z_texture_id = 0;
    }
    delete m_slicing_parameters;

    m_background.reset();
    m_baseline.reset();
    m_profile_curve.reset();
}

const float GLCanvas3D::LayersEditing::THICKNESS_BAR_WIDTH = 70.0f;

void GLCanvas3D::LayersEditing::init()
{
    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    const auto& gl_info = p_ogl_manager->get_gl_info();
    const auto formated_gl_version = gl_info.get_formated_gl_version();
    glsafe(::glGenTextures(1, (GLuint*)&m_z_texture_id));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_z_texture_id));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, formated_gl_version >= 30 ? GL_CLAMP_TO_EDGE : GL_CLAMP));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, formated_gl_version >= 30 ? GL_CLAMP_TO_EDGE : GL_CLAMP));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
}

void GLCanvas3D::LayersEditing::set_config(const DynamicPrintConfig* config)
{
    m_config = config;
    delete m_slicing_parameters;
    m_slicing_parameters = nullptr;
    m_layers_texture.valid = false;
    m_layer_height_profile.clear();
    m_profile_dirty = true;
}

void GLCanvas3D::LayersEditing::select_object(const Model& model, int object_id)
{
    const ModelObject* model_object_new = (object_id >= 0) ? model.objects[object_id] : nullptr;
    // Maximum height of an object changes when the object gets rotated or scaled.
    // Changing maximum height of an object will invalidate the layer heigth editing profile.
    // m_model_object->bounding_box() is cached, therefore it is cheap even if this method is called frequently.
    const float new_max_z = (model_object_new == nullptr) ? 0.0f : static_cast<float>(model_object_new->bounding_box().max.z());
    if (m_model_object != model_object_new || this->last_object_id != object_id || m_object_max_z != new_max_z ||
        (model_object_new != nullptr && m_model_object->id() != model_object_new->id())) {
        m_layer_height_profile.clear();
        delete m_slicing_parameters;
        m_slicing_parameters = nullptr;
        m_layers_texture.valid = false;
        this->last_object_id = object_id;
        m_model_object = model_object_new;
        m_object_max_z = new_max_z;
        m_profile_dirty = true;
    }
}

bool GLCanvas3D::LayersEditing::is_allowed() const
{
    return wxGetApp().get_shader("variable_layer_height") != nullptr && m_z_texture_id > 0;
}

bool GLCanvas3D::LayersEditing::is_enabled() const
{
    return m_enabled;
}

void GLCanvas3D::LayersEditing::set_enabled(bool enabled)
{
    m_enabled = is_allowed() && enabled;
    if (!m_enabled) {
        m_model_object = nullptr;
        last_object_id = -1;
        m_object_max_z = 0.0f;
        state = Unknown;
    }
}

float GLCanvas3D::LayersEditing::s_overlay_window_width;
void GLCanvas3D::LayersEditing::show_tooltip_information(const GLCanvas3D& canvas, std::map<wxString, wxString> captions_texts, float x, float y)
{
    ImTextureID normal_id = canvas.get_gizmos_manager().get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_TOOLBAR_TOOLTIP);
    ImTextureID hover_id = canvas.get_gizmos_manager().get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_TOOLBAR_TOOLTIP_HOVER);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    float caption_max = 0.f;
    for (auto caption_text : captions_texts) {
        caption_max = std::max(imgui.calc_text_size(caption_text.first).x, caption_max);
    }
    caption_max += GImGui->Style.WindowPadding.x + imgui.scaled(1);

    float font_size = ImGui::GetFontSize();
    ImVec2 button_size = ImVec2(font_size * 1.8, font_size * 1.3);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0.0f, GImGui->Style.FramePadding.y});
    ImGui::ImageButton3(normal_id, hover_id, button_size);

    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip2(ImVec2(x, y));
        auto draw_text_with_caption = [this, &caption_max, &imgui](const wxString& caption, const wxString& text) {
            imgui.text_colored(ImGuiWrapper::COL_ACTIVE, caption);
            ImGui::SameLine(caption_max);
            imgui.text_colored(ImGuiWrapper::COL_WINDOW_BG, text);
        };

        for (const auto& caption_text : captions_texts) draw_text_with_caption(caption_text.first, caption_text.second);

        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar(2);
}

void GLCanvas3D::LayersEditing::render_variable_layer_height_dialog(const GLCanvas3D& canvas) {
    if (!m_enabled)
        return;

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const Size& cnv_size = canvas.get_canvas_size();
    float         zoom   = (float) canvas.get_active_camera().get_zoom();
    const auto& p_main_toolbar = canvas.get_main_toolbar();
    float left_pos = 0.0f;
    float main_toolbar_height = 0.0f;
    if (p_main_toolbar) {
        left_pos = p_main_toolbar->get_item("layersediting")->render_rect[0];
        main_toolbar_height = p_main_toolbar->get_height();
    }
    float x = 0.5 * cnv_size.get_width() + left_pos * zoom;

    const auto canvas_width = cnv_size.get_width();
    if (abs(GLCanvas3D::LayersEditing::s_overlay_window_width) > 0.01f) {
        if (x + GLCanvas3D::LayersEditing::s_overlay_window_width > canvas_width) {
            if (GLCanvas3D::LayersEditing::s_overlay_window_width > canvas_width)
                x = 0;
            else
                x = canvas_width - GLCanvas3D::LayersEditing::s_overlay_window_width;
        }
    }
    x = std::max(x, 0.0f);

    imgui.set_next_window_pos(x, main_toolbar_height, ImGuiCond_Always, 0.0f, 0.0f);

    imgui.push_toolbar_style(canvas.get_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * canvas.get_scale(), 4.0f * canvas.get_scale()));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * canvas.get_scale(), 10.0f * canvas.get_scale()));
    imgui.begin(_L("Variable layer height"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
    const float sliders_width = imgui.scaled(7.0f);
    const float input_box_width = 1.5 * imgui.get_slider_icon_size().x;

    if (imgui.button(_L("Adaptive")))
        wxPostEvent((wxEvtHandler*)canvas.get_wxglcanvas(), Event<float>(EVT_GLCANVAS_ADAPTIVE_LAYER_HEIGHT_PROFILE, m_adaptive_quality));
    ImGui::SameLine();
    static float text_align = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    text_align = std::max(text_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(text_align);
    imgui.text(_L("Quality / Speed"));
    if (ImGui::IsItemHovered()) {
        //ImGui::BeginTooltip();
        //ImGui::TextUnformatted(_L("Higher print quality versus higher print speed.").ToUTF8());
        //ImGui::EndTooltip();
    }
    ImGui::SameLine();
    static float slider_align = ImGui::GetCursorPosX();
    ImGui::PushItemWidth(sliders_width);
    m_adaptive_quality = std::clamp(m_adaptive_quality, 0.0f, 1.f);
    slider_align = std::max(slider_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(slider_align);
    imgui.bbl_slider_float_style("##adaptive_slider", &m_adaptive_quality, 0.0f, 1.f, "%.2f");
    ImGui::SameLine();
    static float input_align = ImGui::GetCursorPosX();
    ImGui::PushItemWidth(input_box_width);
    input_align = std::max(input_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(input_align);
    ImGui::BBLDragFloat("##adaptive_input", &m_adaptive_quality, 0.05f, 0.0f, 0.0f, "%.2f");
    const float controls_right = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;

    if (imgui.button(_L("Smooth")))
        wxPostEvent((wxEvtHandler*)canvas.get_wxglcanvas(), HeightProfileSmoothEvent(EVT_GLCANVAS_SMOOTH_LAYER_HEIGHT_PROFILE, m_smooth_params));
    ImGui::SameLine();
    text_align = std::max(text_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(text_align);
    ImGui::AlignTextToFramePadding();
    imgui.text(_L("Radius"));
    ImGui::SameLine();
    slider_align = std::max(slider_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(slider_align);
    ImGui::PushItemWidth(sliders_width);
    int radius = (int)m_smooth_params.radius;
    int v_min = 1, v_max = 10;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(238 / 255.0f, 238 / 255.0f, 238 / 255.0f, 0.00f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(238 / 255.0f, 238 / 255.0f, 238 / 255.0f, 0.00f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.81f, 0.81f, 0.81f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0.00f, 0.68f, 0.26f, 1.00f));
    if(ImGui::BBLSliderScalar("##radius_slider", ImGuiDataType_S32, &radius, &v_min, &v_max)){
        radius = std::clamp(radius, 1, 10);
        m_smooth_params.radius = (unsigned int)radius;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    ImGui::SameLine();
    input_align = std::max(input_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(input_align);
    ImGui::PushItemWidth(input_box_width);
    ImGui::PushStyleColor(ImGuiCol_BorderActive, ImVec4(0.00f, 0.68f, 0.26f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.00f, 0.68f, 0.26f, 0.00f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.00f, 0.68f, 0.26f, 0.00f));
    if (ImGui::BBLDragScalar("##radius_input", ImGuiDataType_S32, &radius, 1, &v_min, &v_max)) {
        radius = std::clamp(radius, 1, 10);
        m_smooth_params.radius = (unsigned int)radius;
    }
    ImGui::PopStyleColor(3);

    imgui.bbl_checkbox("##keep_min", m_smooth_params.keep_min);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    imgui.text(_L("Keep min"));

    ImGui::Separator();

    float get_cur_y = ImGui::GetContentRegionMax().y + ImGui::GetFrameHeight();
    if (p_main_toolbar) {
        get_cur_y += p_main_toolbar->get_height();
    }
    std::map<wxString, wxString> captions_texts = {
        {_L("Left mouse button:") ,_L("Add detail")},
        {_L("Right mouse button:"), _L("Remove detail")},
        {_L("Shift + Left mouse button:"),_L("Reset to base")},
        {_L("Shift + Right mouse button:"), _L("Smoothing")},
        {_L("Mouse wheel:"), _L("Increase/decrease edit area")}
    };
    show_tooltip_information(canvas, captions_texts, x, get_cur_y);
    ImGui::SameLine();
    if (imgui.button(_L("Reset")))
        wxPostEvent((wxEvtHandler*)canvas.get_wxglcanvas(), SimpleEvent(EVT_GLCANVAS_RESET_LAYER_HEIGHT_PROFILE));

    if (m_model_object && wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_bool("enable_mixed_color_sublayer")
        && model_object_uses_mixed_filament(*m_model_object)) {
        ImGui::Separator();
        // Keep the note inside the widest control row so the auto-resized panel does not grow wider for it.
        const float scale       = canvas.get_scale();
        const float box_width   = std::max(controls_right - ImGui::GetCursorPosX(), imgui.scaled(10.0f));
        const float padding_x   = 8.0f * scale;
        const float padding_y   = 6.0f * scale;
        const float icon_size   = ImGui::GetFontSize();
        const float icon_gap    = 6.0f * scale;
        const float text_width  = std::max(box_width - 2.0f * padding_x - icon_size - icon_gap, imgui.scaled(5.0f));
        const std::string text  = into_u8(_L("Mixed color sublayer is enabled. Using it with variable layer height may affect print quality."));
        const std::string link  = into_u8(_L("View Wiki for details"));
        const ImVec2 text_size  = ImGui::CalcTextSize(text.c_str(), nullptr, false, text_width);
        const ImVec2 link_size  = ImGui::CalcTextSize(link.c_str());
        const float link_gap    = 4.0f * scale;
        const ImVec2 box_min    = ImGui::GetCursorScreenPos();
        const ImVec2 box_max(box_min.x + box_width, box_min.y + std::max(text_size.y + link_gap + link_size.y, icon_size) + 2.0f * padding_y);
        // Same color as ColorRGB::WARNING(); the WARNING macro is defined in this translation unit.
        const ImU32 warning_col = IM_COL32(241, 117, 78, 255);
        ImDrawList *draw_list   = ImGui::GetWindowDrawList();
        const ImU32 background_col = wxGetApp().dark_mode() ? IM_COL32(74, 49, 42, 255) : IM_COL32(255, 244, 235, 255);
        draw_list->AddRectFilled(box_min, box_max, background_col, 4.0f * scale);
        draw_list->AddRect(box_min, box_max, warning_col, 4.0f * scale, 0, std::max(1.0f, scale));

        const ImVec2 icon_center(box_min.x + padding_x + 0.5f * icon_size, box_min.y + padding_y + 0.5f * icon_size);
        const float icon_radius = 0.42f * icon_size;
        draw_list->AddCircle(icon_center, icon_radius, warning_col, 24, std::max(1.0f, scale));
        draw_list->AddLine(ImVec2(icon_center.x, icon_center.y - 0.2f * icon_size), ImVec2(icon_center.x, icon_center.y + 0.08f * icon_size),
                           warning_col, std::max(1.0f, 1.4f * scale));
        draw_list->AddCircleFilled(ImVec2(icon_center.x, icon_center.y + 0.22f * icon_size), std::max(1.0f, 0.06f * icon_size), warning_col);

        ImGui::SetCursorScreenPos(ImVec2(box_min.x + padding_x + icon_size + icon_gap, box_min.y + padding_y));
        imgui.warning_text_wrapped(text.c_str(), text_width);
        const ImVec2 link_pos(box_min.x + padding_x + icon_size + icon_gap, box_min.y + padding_y + text_size.y + link_gap);
        ImGui::SetCursorScreenPos(link_pos);
        ImGui::InvisibleButton("##mixed_sublayer_variable_layer_wiki", link_size);
        const bool link_hovered = ImGui::IsItemHovered();
        const ImU32 link_col    = link_hovered ? IM_COL32(0, 240, 91, 255) : IM_COL32(0, 174, 66, 255);
        draw_list->AddText(link_pos, link_col, link.c_str());
        draw_list->AddLine(ImVec2(link_pos.x, link_pos.y + link_size.y - 1.0f * scale),
                           ImVec2(link_pos.x + link_size.x, link_pos.y + link_size.y - 1.0f * scale), link_col, std::max(1.0f, scale));
        if (link_hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            const std::string language = wxGetApp().app_config->get("language");
            const wxString    region   = language.find("zh") == 0 ? "zh" : "en";
            wxGetApp().open_browser_with_warning_dialog(wxString::Format("https://wiki.bambulab.com/%s/bambu-studio/color-mixing", region));
        }
        ImGui::SetCursorScreenPos(box_min);
        ImGui::Dummy(ImVec2(box_width, box_max.y - box_min.y));
    }

    GLCanvas3D::LayersEditing::s_overlay_window_width = ImGui::GetWindowSize().x;
    imgui.end();
    ImGui::PopStyleVar(2);
    imgui.pop_toolbar_style();
}

void GLCanvas3D::LayersEditing::render_overlay(const GLCanvas3D& canvas)
{
    render_variable_layer_height_dialog(canvas);
    render_background_texture(canvas);
    const Rect& bar_rect = get_bar_rect_viewport(canvas);
    render_curve(bar_rect);
}

float GLCanvas3D::LayersEditing::get_cursor_z_relative(const GLCanvas3D& canvas)
{
    const Vec2d mouse_pos = canvas.get_local_mouse_position();
    const Rect& rect = get_bar_rect_screen(canvas);
    float x = (float)mouse_pos.x();
    float y = (float)mouse_pos.y();
    float t = rect.get_top();
    float b = rect.get_bottom();

    return (rect.get_left() <= x && x <= rect.get_right() && t <= y && y <= b) ?
        // Inside the bar.
        (b - y - 1.0f) / (b - t - 1.0f) :
        // Outside the bar.
        -1000.0f;
}

bool GLCanvas3D::LayersEditing::bar_rect_contains(const GLCanvas3D& canvas, float x, float y)
{
    const Rect& rect = get_bar_rect_screen(canvas);
    return rect.get_left() <= x && x <= rect.get_right() && rect.get_top() <= y && y <= rect.get_bottom();
}

Rect GLCanvas3D::LayersEditing::get_bar_rect_screen(const GLCanvas3D& canvas)
{
    const Size& cnv_size = canvas.get_canvas_size();
    float w = (float)cnv_size.get_width();
    float h = (float)cnv_size.get_height();

    return { w - thickness_bar_width(canvas), 0.0f, w, h };
}

Rect GLCanvas3D::LayersEditing::get_bar_rect_viewport(const GLCanvas3D& canvas)
{
    const Size& cnv_size = canvas.get_canvas_size();
    float half_w = 0.5f * (float)cnv_size.get_width();
    float half_h = 0.5f * (float)cnv_size.get_height();
    float inv_zoom = (float) canvas.get_active_camera().get_inv_zoom();
    return { (half_w - thickness_bar_width(canvas)) * inv_zoom, half_h * inv_zoom, half_w * inv_zoom, -half_h * inv_zoom };
}

bool GLCanvas3D::LayersEditing::is_initialized() const
{
    return wxGetApp().get_shader("variable_layer_height") != nullptr;
}

std::string GLCanvas3D::LayersEditing::get_tooltip(const GLCanvas3D& canvas) const
{
    std::string ret;
    if (m_enabled && m_layer_height_profile.size() >= 4) {
        float z = get_cursor_z_relative(canvas);
        if (z != -1000.0f) {
            z *= m_object_max_z;

            float h = 0.0f;
            for (size_t i = m_layer_height_profile.size() - 2; i >= 2; i -= 2) {
                const float zi = static_cast<float>(m_layer_height_profile[i]);
                const float zi_1 = static_cast<float>(m_layer_height_profile[i - 2]);
                if (zi_1 <= z && z <= zi) {
                    float dz = zi - zi_1;
                    h = (dz != 0.0f) ? static_cast<float>(lerp(m_layer_height_profile[i - 1], m_layer_height_profile[i + 1], (z - zi_1) / dz)) :
                        static_cast<float>(m_layer_height_profile[i + 1]);
                    break;
                }
            }
            if (h > 0.0f)
                ret = std::to_string(h);
        }
    }
    return ret;
}

void GLCanvas3D::LayersEditing::render_background_texture(const GLCanvas3D& canvas)
{
    if (!m_enabled)
        return;

    const Size cnv_size = canvas.get_canvas_size();
    const int cnv_width = cnv_size.get_width();
    const int cnv_height = cnv_size.get_height();
    if (cnv_width == 0 || cnv_height == 0)
        return;

    const float cnv_inv_width = 1.0f / static_cast<float>(cnv_width);

    const auto& shader = wxGetApp().get_shader("variable_layer_height");
    if (shader == nullptr)
        return;

    wxGetApp().bind_shader(shader);

    shader->set_uniform("z_to_texture_row", float(m_layers_texture.cells - 1) / (float(m_layers_texture.width) * m_object_max_z));
    shader->set_uniform("z_texture_row_to_normalized", 1.0f / (float)m_layers_texture.height);
    shader->set_uniform("z_cursor", m_object_max_z * this->get_cursor_z_relative(canvas));
    shader->set_uniform("z_cursor_band_width", band_width);
    shader->set_uniform("object_max_z", m_object_max_z);

    const auto thickness = thickness_bar_width(canvas) * cnv_inv_width;
    if (abs(thickness - m_cached_background_thickness) > 1e-6f)
    {
        const float l = 1.0f - 2.0f * thickness;
        const float r = 1.0f;
        const float t = 1.0f;
        const float b = -1.0f;

        const float center_x = (l + r) * 0.5f;
        const float center_y = (t + b) * 0.5f;
        const float center_z = 0.0f;
        const float scale_x = r - l;
        const float scale_y = t - b;
        const float scale_z = 0.0f;

        m_model_matrix_for_background = Transform3d::Identity();
        m_model_matrix_for_background.data()[3 * 4 + 0] = center_x;
        m_model_matrix_for_background.data()[3 * 4 + 1] = center_y;
        m_model_matrix_for_background.data()[3 * 4 + 2] = center_z;

        m_model_matrix_for_background.data()[0 * 4 + 0] = scale_x;
        m_model_matrix_for_background.data()[1 * 4 + 1] = scale_y;
        m_model_matrix_for_background.data()[2 * 4 + 2] = scale_z;

        m_normal_matrix_for_background = (Matrix3d)m_model_matrix_for_background.matrix().block(0, 0, 3, 3).inverse().transpose();

        m_cached_background_thickness = thickness;
    }

    shader->set_uniform("view_model_matrix", m_model_matrix_for_background);
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    shader->set_uniform("normal_matrix", m_normal_matrix_for_background);

    glsafe(::glActiveTexture(GL_TEXTURE0 + 0));
    glsafe(::glPixelStorei(GL_UNPACK_ALIGNMENT, 1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_z_texture_id));

    // Render the color bar
    if (!m_background.is_initialized()) {
        GLModel::Geometry init_data;
        init_data.format = { GLModel::PrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3T2 };
        init_data.reserve_vertices(4);
        init_data.reserve_indices(6);

        // vertices
        init_data.add_vertex(Vec3f(-0.5f, -0.5f, 0.0f), Vec3f(0.0f, 0.0f, 1.0f), Vec2f(0.0f, 0.0f));
        init_data.add_vertex(Vec3f(0.5f, -0.5f, 0.0f),  Vec3f(0.0f, 0.0f, 1.0f), Vec2f(1.0f, 0.0f));
        init_data.add_vertex(Vec3f(0.5f, 0.5f, 0.0f),   Vec3f(0.0f, 0.0f, 1.0f), Vec2f(1.0f, 1.0f));
        init_data.add_vertex(Vec3f(-0.5f, 0.5f, 0.0f),  Vec3f(0.0f, 0.0f, 1.0f), Vec2f(0.0f, 1.0f));

        // indices
        init_data.add_triangle(0, 1, 2);
        init_data.add_triangle(2, 3, 0);

        m_background.init_from(std::move(init_data));
    }

    m_background.render_geometry();

    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));

    wxGetApp().unbind_shader();
}

void GLCanvas3D::LayersEditing::render_curve(const Rect & bar_rect)
{
    if (!m_enabled)
        return;

    //FIXME show some kind of legend.
    if (!m_slicing_parameters)
        return;

    const auto& shader = wxGetApp().get_shader("flat");
    if (!shader) {
        return;
    }

    wxGetApp().bind_shader(shader);
    // Make the vertical bar a bit wider so the layer height curve does not touch the edge of the bar region.
    const float scale_x = bar_rect.get_width() / float(1.12 * m_slicing_parameters->max_layer_height);
    const float scale_y = bar_rect.get_height() / m_object_max_z;
    const float x = bar_rect.get_left() + float(m_slicing_parameters->layer_height) * scale_x;

    const Camera &camera    = m_canvas.get_active_camera();
    Transform3d view_matrix = camera.get_view_matrix_for_billboard();

    Transform3d model_matrix{ Transform3d::Identity() };
    model_matrix.data()[3 * 4 + 0] = x;
    model_matrix.data()[3 * 4 + 1] = (bar_rect.get_top() + bar_rect.get_bottom()) * 0.5f;
    model_matrix.data()[0 * 4 + 0] = 0.0f;
    model_matrix.data()[1 * 4 + 1] = (bar_rect.get_top() - bar_rect.get_bottom());

    const auto& projection_matrix = camera.get_projection_matrix();
    shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);

    if (!m_baseline.is_initialized()) {
        GLModel::Geometry init_data;
        init_data.format = { GLModel::PrimitiveType::LineStrip, GLModel::Geometry::EVertexLayout::P3 };
        init_data.reserve_vertices(2);
        init_data.reserve_indices(2);

        // vertices
        init_data.add_vertex(Vec3f(0.0f, -0.5f, 0.0f));
        init_data.add_vertex(Vec3f(0.0f, 0.5f, 0.0f));

        // indices
        init_data.add_line(0, 1);

        m_baseline.init_from(std::move(init_data));
    }
    m_baseline.set_color({ 0.0f, 0.0f, 0.0f , 1.0f});
    m_baseline.render_geometry();

    // Curve

    Transform3d model_matrix_curve{ Transform3d::Identity() };
    model_matrix_curve.data()[3 * 4 + 0] = bar_rect.get_left();
    model_matrix_curve.data()[3 * 4 + 1] = bar_rect.get_bottom();
    model_matrix_curve.data()[0 * 4 + 0] = scale_x;
    model_matrix_curve.data()[1 * 4 + 1] = scale_y;
    shader->set_uniform("view_model_matrix", view_matrix * model_matrix_curve);

    if (!m_profile_curve.is_initialized() || m_profile_dirty) {
        m_profile_curve.reset();
        GLModel::Geometry init_data;
        init_data.format = { GLModel::PrimitiveType::LineStrip, GLModel::Geometry::EVertexLayout::P3 };
        init_data.reserve_vertices(m_layer_height_profile.size() / 2);
        init_data.reserve_indices(m_layer_height_profile.size() / 2);

        // vertices
        for (unsigned int i = 0; i < m_layer_height_profile.size(); i += 2) {
            init_data.add_vertex(Vec3f((float)m_layer_height_profile[i + 1], (float)m_layer_height_profile[i], 0.0f));
            init_data.add_index(i / 2);
        }

        m_profile_curve.init_from(std::move(init_data));

        m_profile_dirty = false;
    }
    m_profile_curve.set_color({ 0.0f, 0.0f, 1.0f , 1.0f });
    m_profile_curve.render_geometry();

    wxGetApp().unbind_shader();
}

void GLCanvas3D::LayersEditing::render_volumes(const GLCanvas3D & canvas, const GLVolumeCollection & volumes)//render volume and layer height texture (has mapping relation with each other)
{
    assert(this->is_allowed());
    assert(this->last_object_id != -1);

    const auto& current_shader = wxGetApp().get_current_shader();
    ScopeGuard guard([current_shader]() { if (current_shader != nullptr) wxGetApp().bind_shader(current_shader); });
    if (current_shader != nullptr)
        wxGetApp().unbind_shader();

    const auto& shader = wxGetApp().get_shader("variable_layer_height");
    if (shader == nullptr)
        return;

    wxGetApp().bind_shader(shader);

    generate_layer_height_texture();

    // Uniforms were resolved, go ahead using the layer editing shader.
    shader->set_uniform("z_to_texture_row", float(m_layers_texture.cells - 1) / (float(m_layers_texture.width) * float(m_object_max_z)));
    shader->set_uniform("z_texture_row_to_normalized", 1.0f / float(m_layers_texture.height));
    shader->set_uniform("z_cursor", float(m_object_max_z) * float(this->get_cursor_z_relative(canvas)));
    shader->set_uniform("z_cursor_band_width", float(this->band_width));

    const Camera &camera    = m_canvas.get_active_camera();
    const auto& view_matrix = camera.get_view_matrix();
    const auto& projection_matrix = camera.get_projection_matrix();
    shader->set_uniform("projection_matrix", projection_matrix);

    // Initialize the layer height texture mapping.
    const GLsizei w = (GLsizei)m_layers_texture.width;
    const GLsizei h = (GLsizei)m_layers_texture.height;
    const GLsizei half_w = w / 2;
    const GLsizei half_h = h / 2;
    glsafe(::glActiveTexture(GL_TEXTURE0 + 0));
    glsafe(::glPixelStorei(GL_UNPACK_ALIGNMENT, 1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_z_texture_id));
    glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0));
    glsafe(::glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, half_w, half_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0));
    glsafe(::glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, m_layers_texture.data.data()));
    glsafe(::glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, half_w, half_h, GL_RGBA, GL_UNSIGNED_BYTE, m_layers_texture.data.data() + m_layers_texture.width * m_layers_texture.height * 4));
    std::vector<std::array<float, 4>> colors = m_canvas.get_active_colors();
    for (GLVolume* glvolume : volumes.volumes) {
        // Render the object using the layer editing shader and texture.
        if (!glvolume->is_active || glvolume->composite_id.object_id != this->last_object_id || glvolume->is_modifier)
            continue;

        shader->set_uniform("volume_world_matrix", glvolume->world_matrix());
        shader->set_uniform("object_max_z", 0.0f);

        const Transform3d view_model_matrix = view_matrix * glvolume->world_matrix();
        shader->set_uniform("view_model_matrix", view_model_matrix);
        shader->set_uniform("normal_matrix", (Matrix3d)view_model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose());

        glvolume->render(camera, colors, m_canvas.get_ref_model());
    }
    // Revert back to the previous shader.
    glBindTexture(GL_TEXTURE_2D, 0);
}

void GLCanvas3D::LayersEditing::adjust_layer_height_profile()
{
    this->update_slicing_parameters();
    bool nozzle_range_reset = false;
    PrintObject::update_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile, nozzle_range_reset);
    if (nozzle_range_reset) {
        wxGetApp().plater()->get_notification_manager()->push_plater_warning_notification(
            _u8L("The variable layer height profile has been reset because some layer heights "
                 "exceed the allowed range of the current nozzle."));
    }
    Slic3r::adjust_layer_height_profile(*m_slicing_parameters, m_layer_height_profile, this->last_z, this->strength, this->band_width, this->last_action);
    m_layers_texture.valid = false;
    m_profile_dirty = true;
}

void GLCanvas3D::LayersEditing::reset_layer_height_profile(GLCanvas3D & canvas)
{
    const_cast<ModelObject*>(m_model_object)->layer_height_profile.clear();
    m_layer_height_profile.clear();
    m_layers_texture.valid = false;
    canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
    wxGetApp().obj_list()->update_info_items(last_object_id);
    m_profile_dirty = true;
}

void GLCanvas3D::LayersEditing::adaptive_layer_height_profile(GLCanvas3D & canvas, float quality_factor)
{
    this->update_slicing_parameters();
    m_layer_height_profile = layer_height_profile_adaptive(*m_slicing_parameters, *m_model_object, quality_factor);
    const_cast<ModelObject*>(m_model_object)->layer_height_profile.set(m_layer_height_profile);
    m_layers_texture.valid = false;
    canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
    wxGetApp().obj_list()->update_info_items(last_object_id);
    m_profile_dirty = true;
}

void GLCanvas3D::LayersEditing::smooth_layer_height_profile(GLCanvas3D & canvas, const HeightProfileSmoothingParams & smoothing_params)
{
    this->update_slicing_parameters();
    m_layer_height_profile = smooth_height_profile(m_layer_height_profile, *m_slicing_parameters, smoothing_params);
    const_cast<ModelObject*>(m_model_object)->layer_height_profile.set(m_layer_height_profile);
    m_layers_texture.valid = false;
    canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
    wxGetApp().obj_list()->update_info_items(last_object_id);
    m_profile_dirty = true;
}

void GLCanvas3D::LayersEditing::generate_layer_height_texture()
{
    this->update_slicing_parameters();
    // Always try to update the layer height profile.
    bool update = !m_layers_texture.valid;
    bool nozzle_range_reset = false;
    if (PrintObject::update_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile, nozzle_range_reset)) {
        // Initialized to the default value.
        update = true;
        m_profile_dirty = true;
    }
    if (nozzle_range_reset) {
        wxGetApp().plater()->get_notification_manager()->push_plater_warning_notification(
            _u8L("The variable layer height profile has been reset because some layer heights "
                 "exceed the allowed range of the current nozzle."));
    }
    // Update if the layer height profile was changed, or when the texture is not valid.
    if (!update && !m_layers_texture.data.empty() && m_layers_texture.cells > 0)
        // Texture is valid, don't update.
        return;

    if (m_layers_texture.data.empty()) {
        m_layers_texture.width = 1024;
        m_layers_texture.height = 1024;
        m_layers_texture.levels = 2;
        m_layers_texture.data.assign(m_layers_texture.width * m_layers_texture.height * 5, 0);
    }

    bool level_of_detail_2nd_level = true;
    m_layers_texture.cells = Slic3r::generate_layer_height_texture(
        *m_slicing_parameters,
        Slic3r::generate_object_layers(*m_slicing_parameters, m_layer_height_profile, false),
        m_layers_texture.data.data(), m_layers_texture.height, m_layers_texture.width, level_of_detail_2nd_level);
    m_layers_texture.valid = true;
}

void GLCanvas3D::LayersEditing::accept_changes(GLCanvas3D & canvas)
{
    if (last_object_id >= 0) {
        wxGetApp().plater()->take_snapshot("Variable layer height - Manual edit");
        const_cast<ModelObject*>(m_model_object)->layer_height_profile.set(m_layer_height_profile);
        canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
        wxGetApp().obj_list()->update_info_items(last_object_id);
    }
}

void GLCanvas3D::LayersEditing::update_slicing_parameters()
{
    if (m_slicing_parameters == nullptr) {
        m_slicing_parameters = new SlicingParameters();
        *m_slicing_parameters = PrintObject::slicing_parameters(*m_config, *m_model_object, m_object_max_z);
    }
}

float GLCanvas3D::LayersEditing::thickness_bar_width(const GLCanvas3D & canvas)
{
    return
#if ENABLE_RETINA_GL
        canvas.get_canvas_size().get_scale_factor()
#else
        canvas.get_wxglcanvas()->GetContentScaleFactor()
#endif
        * THICKNESS_BAR_WIDTH;
}

Size::Size()
    : m_width(0)
    , m_height(0)
{
}

Size::Size(int width, int height, float scale_factor)
    : m_width(width)
    , m_height(height)
    , m_scale_factor(scale_factor)
{
}

int Size::get_width() const
{
    return m_width;
}

void Size::set_width(int width)
{
    m_width = width;
}

int Size::get_height() const
{
    return m_height;
}

void Size::set_height(int height)
{
    m_height = height;
}

int Size::get_scale_factor() const
{
    return m_scale_factor;
}

void Size::set_scale_factor(int scale_factor)
{
    m_scale_factor = scale_factor;
}

const Point GLCanvas3D::Mouse::Drag::Invalid_2D_Point(INT_MAX, INT_MAX);
const Vec3d GLCanvas3D::Mouse::Drag::Invalid_3D_Point(DBL_MAX, DBL_MAX, DBL_MAX);
const int GLCanvas3D::Mouse::Drag::MoveThresholdPx = 5;

GLCanvas3D::Mouse::Drag::Drag()
    : start_position_2D(Invalid_2D_Point)
    , start_position_3D(Invalid_3D_Point)
    , move_volume_idx(-1)
    , move_requires_threshold(false)
    , move_start_threshold_position_2D(Invalid_2D_Point)
{
}

GLCanvas3D::Mouse::Mouse()
    : dragging(false)
    , position(DBL_MAX, DBL_MAX)
    , scene_position(DBL_MAX, DBL_MAX, DBL_MAX)
    , ignore_left_up(false)
    , ignore_right_up(false)
{
}

void GLCanvas3D::Labels::render(const std::vector<const ModelInstance*>& sorted_instances) const
{
    if (!m_enabled || m_canvas.get_gizmos_manager().is_running()) {
        return;
    }
    if ((!m_show_layer_labels && !m_show_object_labels) )
        return;

    // Lambda to check print sequence of current plate
    auto get_plate_print_sequence = [&]() -> PrintSequence {
        PartPlate* cur_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
        if (cur_plate) {
            PrintSequence plate_seq = cur_plate->get_print_seq();
            if (plate_seq != PrintSequence::ByDefault) {
                return plate_seq;
            }
            // If plate uses default, check global print sequence
            return wxGetApp().global_print_sequence();
        }
        return PrintSequence::ByLayer; // Default fallback
    };
    PrintSequence seq = get_plate_print_sequence();
    // Check if current plate follows global/layer sequence
    bool is_layer_seq = (seq == PrintSequence::ByLayer || seq == PrintSequence::ByDefault);
    if (is_layer_seq && !m_show_layer_labels) {
        return;
    }
    bool is_object_seq = (seq == PrintSequence::ByObject || seq == PrintSequence::ByDefault);
    if (is_object_seq && !m_show_object_labels) {
        return;
    }

    const Camera &camera = m_canvas.get_active_camera();
    const Model* model = m_canvas.get_model();
    if (model == nullptr)
        return;

    Transform3d world_to_eye = camera.get_view_matrix();
    const std::array<int, 4>& viewport = camera.get_viewport();
    struct Owner
    {
        int obj_idx;
        int inst_idx;
        size_t model_instance_id;
        BoundingBoxf3 world_box;
        double eye_center_z;
        std::string title;
        std::string label;
        std::string print_order;
        bool selected;
    };

    // collect owners world bounding boxes and data from volumes
    std::vector<Owner> owners;
    const GLVolumeCollection& volumes = m_canvas.get_volumes();
    PartPlate* cur_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    for (const GLVolume* volume : volumes.volumes) {
        int obj_idx = volume->object_idx();
        if (0 <= obj_idx && obj_idx < (int)model->objects.size()) {
            int inst_idx = volume->instance_idx();
            //only show current plate's label
            if (!cur_plate->contain_instance(obj_idx, inst_idx))
                continue;
            std::vector<Owner>::iterator it = std::find_if(owners.begin(), owners.end(), [obj_idx, inst_idx](const Owner& owner) {
                return (owner.obj_idx == obj_idx) && (owner.inst_idx == inst_idx);
                });
            if (it != owners.end()) {
                it->world_box.merge(volume->transformed_bounding_box());
                it->selected &= volume->selected;
            } else {
                const ModelObject* model_object = model->objects[obj_idx];
                Owner owner;
                owner.obj_idx = obj_idx;
                owner.inst_idx = inst_idx;
                owner.model_instance_id = model_object->instances[inst_idx]->id().id;
                owner.world_box = volume->transformed_bounding_box();
                owner.title = "object" + std::to_string(obj_idx) + "_inst##" + std::to_string(inst_idx);
                owner.label = model_object->name;
                if (model_object->instances.size() > 1)
                    owner.label += " (" + std::to_string(inst_idx + 1) + ")";
                owner.selected = volume->selected;
                owners.emplace_back(owner);
            }
        }
    }

    // updates print order strings
    if (sorted_instances.size() > 0) {
        for (size_t i = 0; i < sorted_instances.size(); ++i) {
            size_t id = sorted_instances[i]->id().id;
            std::vector<Owner>::iterator it = std::find_if(owners.begin(), owners.end(), [id](const Owner& owner) {
                return owner.model_instance_id == id;
                });
            if (it != owners.end())
                //it->print_order = std::string((_(L("Sequence"))).ToUTF8()) + "#: " + std::to_string(i + 1);
                it->print_order = std::string((_(L("Sequence"))).ToUTF8()) + "#: " + std::to_string(sorted_instances[i]->arrange_order);
        }
    }

    // calculate eye bounding boxes center zs
    for (Owner& owner : owners) {
        owner.eye_center_z = (world_to_eye * owner.world_box.center())(2);
    }

    // sort owners by center eye zs and selection
    std::sort(owners.begin(), owners.end(), [](const Owner& owner1, const Owner& owner2) {
        if (!owner1.selected && owner2.selected)
            return true;
        else if (owner1.selected && !owner2.selected)
            return false;
        else
            return (owner1.eye_center_z < owner2.eye_center_z);
        });

    ImGuiWrapper& imgui = *wxGetApp().imgui();

    // render info windows
    Matrix4d world_to_screen = camera.get_projection_matrix().matrix() * world_to_eye.matrix();
    for (const Owner& owner : owners) {
        Vec4d temp_center(owner.world_box.center().x(), owner.world_box.center().y(), owner.world_box.center().z(), 1.0);
        Vec4d temp_ndc = world_to_screen * temp_center;
        Vec3d screen_box_center = Vec3d(temp_ndc.x(), temp_ndc.y(), temp_ndc.z()) / temp_ndc.w();

        float x = 0.5f * (1 + screen_box_center(0)) * viewport[2];
        float y  = 0.5f * (1 - screen_box_center(1)) * viewport[3];

        if (x < 0.0f || viewport[2] < x || y < 0.0f || viewport[3] < y)
            continue;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, owner.selected ? 3.0f : 1.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, owner.selected ? ImVec4(1/255.f, 174/255.f, 66/255.f, 1.0f) : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.4f));
        imgui.set_next_window_pos(x, y, ImGuiCond_Always, 0.5f, 0.5f);
        imgui.begin(owner.title, ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::AlignTextToFramePadding();

        bool show_object_label = m_show_object_labels && !owner.print_order.empty();

        imgui.text(owner.label);

        if (show_object_label) {
            ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.0f, 1.0f, 1.0f, 0.3f));
            ImGui::Separator();
            ImGui::PopStyleColor();
            ImGui::AlignTextToFramePadding();
            imgui.text(owner.print_order);
        }

        // force re-render while the windows gets to its final size (it takes several frames)
        if (ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
            imgui.set_requires_extra_frame();

        imgui.end();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
}

void GLCanvas3D::Tooltip::set_text(const std::string& text)
{
    // If the mouse is inside an ImGUI dialog, then the tooltip is suppressed.
    m_text = m_in_imgui ? std::string() : text;
}

void GLCanvas3D::Tooltip::render(const Vec2d& mouse_position, GLCanvas3D& canvas)
{
    static ImVec2 size(0.0f, 0.0f);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    // Both the gap below the cursor and the window padding are in device pixels, so they have to
    // follow the style scaling the same way ImGuiStyle does. Hardcoding them halved both on Retina
    // (where set_scaling() scales the style by the backing factor): the box shrank around the text,
    // which made the vertical offset inherent to the font baseline visible, and the tooltip sat
    // twice as close to the cursor as on Windows.
    const float style_scaling = imgui.get_style_scaling();
    const float cursor_offset = 16.0f * style_scaling;
    const float padding = 8.0f * style_scaling;

    auto validate_position = [cursor_offset](const Vec2d& position, const GLCanvas3D& canvas, const ImVec2& wnd_size) {
        const Size cnv_size = canvas.get_canvas_size();
        const float x = std::clamp((float)position.x(), 0.0f, (float)cnv_size.get_width() - wnd_size.x);
        const float y = std::clamp((float)position.y() + cursor_offset, 0.0f, (float)cnv_size.get_height() - wnd_size.y);
        return Vec2f(x, y);
    };

    if (m_text.empty()) {
        m_start_time = std::chrono::steady_clock::now();
        return;
    }

    // draw the tooltip as hidden until the delay is expired
    // use a value of alpha slightly different from 0.0f because newer imgui does not calculate properly the window size if alpha == 0.0f
    const float alpha = (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start_time).count() < 500) ? 0.01f : 1.0f;

    const Vec2f position = validate_position(mouse_position, canvas, size);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.13f, 0.13f, 0.13f, 0.94f));
    imgui.set_next_window_pos(position.x(), position.y(), ImGuiCond_Always, 0.0f, 0.0f);

    imgui.begin(wxString("canvas_tooltip"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::TextUnformatted(m_text.c_str());
    ImGui::PopStyleColor();

    // force re-render while the windows gets to its final size (it may take several frames) or while hidden
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    if (alpha < 1.0f || ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
        imgui.set_requires_extra_frame();
#else
    if (alpha < 1.0f || ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
        canvas.request_extra_frame();
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    size = ImGui::GetWindowSize();

    imgui.end();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);
}

//BBS: add height limit logic

GLCanvas3D::SequentialPrintClearance::~SequentialPrintClearance()
{
    reset();
}

void GLCanvas3D::SequentialPrintClearance::set_polygons(const Polygons& polygons, const std::vector<std::pair<Polygon, float>>& height_polygons)
{
    //BBS: add height limit logic
    m_height_limit.reset();
    m_perimeter.reset();
    m_fill.reset();
    if (!polygons.empty()) {
        size_t triangles_count = 0;
        for (const Polygon &poly : polygons) { triangles_count += poly.points.size() - 2; }
        const size_t vertices_count = 3 * triangles_count;

        if (m_render_fill) {
            GLModel::Geometry fill_data;
            fill_data.format = {GLModel::PrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
            fill_data.color  = {0.8f, 0.8f, 1.0f, 0.5f};

            // vertices + indices
            const ExPolygons polygons_union   = union_ex(polygons);
            unsigned int     vertices_counter = 0;
            for (const ExPolygon &poly : polygons_union) {
                const std::vector<Vec3d> triangulation = triangulate_expolygon_3d(poly);
                fill_data.reserve_vertices(fill_data.vertices_count() + triangulation.size());
                fill_data.reserve_indices(fill_data.indices_count() + triangulation.size());
                for (const Vec3d &v : triangulation) {
                    fill_data.add_vertex((Vec3f) (v.cast<float>() + 0.0125f * Vec3f::UnitZ())); // add a small positive z to avoid z-fighting
                    ++vertices_counter;
                    if (vertices_counter % 3 == 0)
                        fill_data.add_triangle(vertices_counter - 3, vertices_counter - 2, vertices_counter - 1);
                }
            }
            m_fill.init_from(std::move(fill_data));

        }

        m_perimeter.init_model_from_polygon(polygons, 0.025f);
    }

    //BBS: add the height limit compute logic
    if (!height_polygons.empty()) {
        size_t height_triangles_count = 0;
        for (const auto &poly : height_polygons) { height_triangles_count += poly.first.points.size() - 2; }
        const size_t height_vertices_count = 3 * height_triangles_count;

        GLModel::InitializationData         height_fill_data;
        GLModel::InitializationData::Entity height_entity;
        height_entity.type  = GLModel::PrimitiveType::Triangles;
        height_entity.color = {0.8f, 0.8f, 1.0f, 0.5f};
        height_entity.positions.reserve(height_vertices_count);
        height_entity.normals.reserve(height_vertices_count);
        height_entity.indices.reserve(height_vertices_count);

        for (const auto &poly : height_polygons) {
            ExPolygon                ex_poly(poly.first);
            const std::vector<Vec3d> height_triangulation = triangulate_expolygon_3d(ex_poly);
            for (const Vec3d &v : height_triangulation) {
                Vec3d point{v.x(), v.y(), poly.second};
                height_entity.positions.emplace_back(point.cast<float>());
                height_entity.normals.emplace_back(Vec3f::UnitZ());
                const size_t height_positions_count = height_entity.positions.size();
                if (height_positions_count % 3 == 0) {
                    height_entity.indices.emplace_back(height_positions_count - 3);
                    height_entity.indices.emplace_back(height_positions_count - 2);
                    height_entity.indices.emplace_back(height_positions_count - 1);
                }
            }
        }

        height_fill_data.entities.emplace_back(height_entity);
        m_height_limit.init_from(height_fill_data);
    }
}

void GLCanvas3D::SequentialPrintClearance::render()
{
    std::array<float, 4> FILL_COLOR = { 0.7f, 0.7f, 1.0f, 0.5f };
    std::array<float, 4> NO_FILL_COLOR = { 0.75f, 0.75f, 0.75f, 0.75f };

    const auto& shader = wxGetApp().get_shader("flat");
    if (shader == nullptr)
        return;

    wxGetApp().bind_shader(shader);

    const Camera &camera = m_canvas.get_active_camera();
    shader->set_uniform("view_model_matrix", camera.get_view_matrix());
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_CULL_FACE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    m_perimeter.set_color(-1, m_render_fill ? FILL_COLOR : NO_FILL_COLOR);
    m_perimeter.render_geometry();
    m_fill.render_geometry();
    //BBS: add height limit
    m_height_limit.set_color(-1, m_render_fill ? FILL_COLOR : NO_FILL_COLOR);
    m_height_limit.render_geometry();

    glsafe(::glDisable(GL_BLEND));
    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glDisable(GL_DEPTH_TEST));

    wxGetApp().unbind_shader();
}

void GLCanvas3D::SequentialPrintClearance::reset()
{
    m_height_limit.reset();
    m_fill.reset();
    m_perimeter.reset();
}

wxDEFINE_EVENT(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_OBJECT_SELECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_NAME_CHANGE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_MOVE_PLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_SELECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RIGHT_CLICK, RBtnEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_RIGHT_CLICK, RBtnPlateEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_REMOVE_OBJECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ARRANGE, SimpleEvent);
//BBS: add arrange and orient event
wxDEFINE_EVENT(EVT_GLCANVAS_ARRANGE_PARTPLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ARRANGE_OUTPLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ORIENT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ORIENT_PARTPLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SELECT_CURR_PLATE_ALL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SELECT_ALL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_QUESTION_MARK, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INCREASE_INSTANCES, Event<int>);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_MOVED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_ROTATED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_SCALED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_FORCE_UPDATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, Event<bool>);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE_GEOMETRY, Vec3dsEvent<2>);
wxDEFINE_EVENT(EVT_GLCANVAS_MOUSE_DRAGGING_STARTED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE_BED_SHAPE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_TAB, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RESETGIZMOS, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_MOVE_SLIDERS, wxKeyEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_EDIT_COLOR_CHANGE, wxKeyEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_JUMP_TO, wxKeyEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UNDO, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_REDO, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SWITCH_TO_OBJECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SWITCH_TO_GLOBAL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_COLLAPSE_SIDEBAR, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RELOAD_FROM_DISK, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RENDER_TIMER, wxTimerEvent/*RenderTimerEvent*/);
wxDEFINE_EVENT(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, wxTimerEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, wxTimerEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE, SimpleEvent);
wxDEFINE_EVENT(EVT_CUSTOMEVT_TICKSCHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RESET_LAYER_HEIGHT_PROFILE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ADAPTIVE_LAYER_HEIGHT_PROFILE, Event<float>);
wxDEFINE_EVENT(EVT_GLCANVAS_SMOOTH_LAYER_HEIGHT_PROFILE, HeightProfileSmoothEvent);

const double GLCanvas3D::DefaultCameraZoomToBoxMarginFactor = 1.25;
const double GLCanvas3D::DefaultCameraZoomToBedMarginFactor = 2.00;
const double GLCanvas3D::DefaultCameraZoomToPlateMarginFactor = 1.25;

void GLCanvas3D::load_arrange_settings()
{
    std::string dist_fff_str =
        wxGetApp().app_config->get("arrange", "min_object_distance");

    std::string dist_fff_seq_print_str =
        wxGetApp().app_config->get("arrange", "min_object_distance_seq_print");

    std::string dist_sla_str =
        wxGetApp().app_config->get("arrange", "min_object_distance_sla");

    std::string en_rot_fff_str =
        wxGetApp().app_config->get("arrange", "enable_rotation");

    std::string en_rot_fff_seqp_str =
        wxGetApp().app_config->get("arrange", "enable_rotation_seq_print");

    std::string en_rot_sla_str =
        wxGetApp().app_config->get("arrange", "enable_rotation_sla");

    if (!dist_fff_str.empty())
        m_arrange_settings_fff.distance = std::stof(dist_fff_str);

    if (!dist_fff_seq_print_str.empty())
        m_arrange_settings_fff_seq_print.distance = std::stof(dist_fff_seq_print_str);

    if (!dist_sla_str.empty())
        m_arrange_settings_sla.distance = std::stof(dist_sla_str);

    if (!en_rot_fff_str.empty())
        m_arrange_settings_fff.enable_rotation = (en_rot_fff_str == "1" || en_rot_fff_str == "yes");

    if (!en_rot_fff_seqp_str.empty())
        m_arrange_settings_fff_seq_print.enable_rotation = (en_rot_fff_seqp_str == "1" || en_rot_fff_seqp_str == "yes");

    if (!en_rot_sla_str.empty())
        m_arrange_settings_sla.enable_rotation = (en_rot_sla_str == "1" || en_rot_sla_str == "yes");

    //BBS: add specific arrange settings
    m_arrange_settings_fff_seq_print.is_seq_print = true;
}

GLCanvas3D::ArrangeSettings& GLCanvas3D::get_arrange_settings()
{
    PrinterTechnology ptech = current_printer_technology();

    auto* ptr = &m_arrange_settings_fff;

    if (ptech == ptSLA) {
        ptr = &m_arrange_settings_sla;
        ptr->postfix = "_sla";
    }
    else if (ptech == ptFFF) {
        if (wxGetApp().global_print_sequence() == PrintSequence::ByObject) {
            ptr     = &m_arrange_settings_fff_seq_print;
            ptr->postfix = "_fff_seq_print";
        } else {
            ptr     = &m_arrange_settings_fff;
            ptr->postfix = "_fff";
        }
    }

    return *ptr;
}

int GLCanvas3D::GetHoverId()
{
    if (m_hover_plate_idxs.size() == 0) {
        return -1; }
    return m_hover_plate_idxs.front();

}

Vec2i GLCanvas3D::convert_world_pt_to_screen(Vec3d pos)
{
    Vec2i                     result(-1,-1);

    auto camera = get_active_camera();
    Transform3d world_to_eye    = camera.get_view_matrix();
    Matrix4d world_to_screen = camera.get_projection_matrix().matrix() * world_to_eye.matrix();
    const std::array<int, 4> &viewport        = camera.get_viewport();

    Vec4d       temp_center(pos.x(), pos.y(), pos.z(), 1.0);
    Vec4d       temp_ndc          = world_to_screen * temp_center;
    Vec3d       screen_box_center = Vec3d(temp_ndc.x(), temp_ndc.y(), temp_ndc.z()) / temp_ndc.w();

    float x = 0.5f * (1 + screen_box_center(0)) * viewport[2];
    float y = 0.5f * (1 - screen_box_center(1)) * viewport[3];

    if (x < 0.0f || viewport[2] < x || y < 0.0f || viewport[3] < y)
        return result;
    result[0] = x;
    result[1] = y;
    return result;
}

bool GLCanvas3D::is_mouse_in_screen_convex_hull(Vec2i mouse, const BoundingBoxf3 &box) {
    //convert_world_pt_to_screen
    auto &               _min = box.min;
    auto &               _max = box.max;
    std::array<Vec3d, 8> src_vertices;
    src_vertices[0] = _min;
    src_vertices[1] = Vec3d(_max.x(), _min.y(), _min.z());
    src_vertices[2] = Vec3d(_max.x(), _max.y(), _min.z());
    src_vertices[3] = Vec3d(_min.x(), _max.y(), _min.z());
    src_vertices[4] = Vec3d(_min.x(), _min.y(), _max.z());
    src_vertices[5] = Vec3d(_max.x(), _min.y(), _max.z());
    src_vertices[6] = _max;
    src_vertices[7] = Vec3d(_min.x(), _max.y(), _max.z());
    Points pts;
    for (int i = 0; i < src_vertices.size(); i++) {
        auto temp = convert_world_pt_to_screen(src_vertices[i]);
        if (temp[0] >= 0 && temp[1] >= 0) {
            pts.emplace_back(coord_t(temp.x()), coord_t(temp.y()));
        }
    }
    Polygon pg = Geometry::convex_hull(std::move(pts));
    Point   temp_mouse(mouse[0], mouse[1]);
    if (pg.contains(temp_mouse)) {
        return true;
    }
    return false;
}

PrinterTechnology GLCanvas3D::current_printer_technology() const {
    return m_process->current_printer_technology();
}

GLCanvas3D::GLCanvas3D(wxGLCanvas* canvas, Bed3D &bed)
    : m_canvas(canvas)
    , m_context(nullptr)
    , m_bed(bed)
#if ENABLE_RETINA_GL
    , m_retina_helper(nullptr)
#endif
    , m_in_render(false)
    , m_return_toolbar()
    , m_canvas_type(ECanvasType::CanvasView3D)
    , m_gizmos(*this)
    , m_use_clipping_planes(false)
    , m_sidebar_field("")
    , m_extra_frame_requested(false)
    , m_config(nullptr)
    , m_process(nullptr)
    , m_model(nullptr)
    , m_dirty(true)
    , m_initialized(false)
    , m_apply_zoom_to_volumes_filter(false)
    , m_picking_enabled(false)
    , m_moving_enabled(false)
    , m_dynamic_background_enabled(false)
    , m_multisample_allowed(false)
    , m_moving(false)
    , m_tab_down(false)
    , m_cursor_type(Standard)
    , m_color_by("volume")
    , m_reload_delayed(false)
#if ENABLE_RENDER_PICKING_PASS
    , m_show_picking_texture(false)
#endif // ENABLE_RENDER_PICKING_PASS
    , m_render_sla_auxiliaries(true)
    , m_layers_editing(*this)
    , m_labels(*this)
    , m_slope(m_volumes)
    , m_sequential_print_clearance(*this)
{
    if (m_canvas != nullptr) {
        m_timer.SetOwner(m_canvas);
        m_render_timer.SetOwner(m_canvas);
#if ENABLE_RETINA_GL
        m_retina_helper.reset(new RetinaHelper(canvas));
#endif // ENABLE_RETINA_GL
    }
    m_timer_set_color.Bind(wxEVT_TIMER, &GLCanvas3D::on_set_color_timer, this);
    m_render_fallback_timer.Bind(wxEVT_TIMER, &GLCanvas3D::on_render_fallback_timer, this);
    load_arrange_settings();

    m_selection.set_volumes(&m_volumes.volumes);

    const wxString alt                               = GUI::shortkey_alt_prefix();
    m_assembly_view_desc["object_selection_caption"] = _L("Left mouse button");
    m_assembly_view_desc["object_selection"]         = _L("object selection");
    m_assembly_view_desc["part_selection_caption"]   = alt  + _L("Left mouse button");
    m_assembly_view_desc["part_selection"]         = _L("part selection");
    m_assembly_view_desc["number_key_caption"]       = wxString::Format("1~%d ", (int) EnforcerBlockerType::ExtruderMax) + _L("number keys");
    m_assembly_view_desc["number_key"]       = _L("number keys can quickly change the color of objects");

    m_render_pipeline_stage_stack.push(ERenderPipelineStage::Normal);
}

GLCanvas3D::~GLCanvas3D()
{
    reset_volumes(false);

    m_sel_plate_toolbar.del_all_item();
    m_sel_plate_toolbar.del_stats_item();

    s_full_screen_mesh.reset();
    m_unit_cube.reset();
#if ENABLE_SHOW_CAMERA_TARGET
    m_camera_target_mark.reset();
#endif // ENABLE_SHOW_CAMERA_TARGET

    m_sequential_print_clearance.reset();
}

void GLCanvas3D::set_context(wxGLContext* context)
{
    if (context != m_context) {
        m_context = context;
        m_dirty_context = true;
    }
}

void GLCanvas3D::set_type(ECanvasType type)
{
    if (type != m_canvas_type) {
        m_canvas_type = type;
        if (m_canvas_type == ECanvasType::CanvasAssembleView) {
            set_show_world_axes(true);
            set_show_world_grid(true);

            m_assembly_steps = std::make_unique<AssemblyStepsUtils>();
            m_assembly_steps->set_commond_callback([this](std::string commond) {
                std::vector<std::string> parts;
                boost::split(parts, commond, boost::is_any_of(":"));
                const std::string &cmd = parts[0];

                if (cmd == "dirty") {
                    m_dirty = true;
                } else if (cmd == "reset_explosion_ratio") {
                    reset_explosion_ratio();
                } else if (cmd == "request_extra_frame") {
                    request_extra_frame();
                } else if (cmd == "exit_gizmo") { // do_commond_callback("exit_gizmo");
                    m_gizmos.reset_all_states();
                    m_gizmos.update_data();
                } else if (cmd == "reset_cursor") {
                    set_cursor(ECursorType::Standard);
                } else if (cmd == "zoom_to_volumes") {
                    wxGetApp().plater()->mark_assemble_view_requires_zoom_to_volumes();
                    m_dirty = true;
                    request_extra_frame();
                } else if (cmd == "rebuild_assembly_bvh") {
                    _rebuild_assembly_bvh_from_canvas();
                    m_dirty = true;
                } else if (cmd == "update_gizmos_on_off_state") {
                    update_gizmos_on_off_state();
                } else if (cmd == "deselect_all") {
                    deselect_all();
                    m_dirty = true;
                } else if (cmd == "return_to_3d_view") {
                    _exit_assembly_to_3d_view();
                    m_dirty = true;
                } else if (parts.size() > 1) {
                    if (cmd == "set_cursor") {
                        const std::string &cursor_name = parts[1];
                        ECursorType        type        = Standard;
                        if (cursor_name == "Hand")
                            type = ECursorType::Hand;
                        else if (cursor_name == "Move")
                            type = ECursorType::Move;
                        else if (cursor_name == "ResizeNWSE")
                            type = ECursorType::ResizeNWSE;
                        else if (cursor_name == "ResizeNESW")
                            type = ECursorType::ResizeNESW;
                        else if (cursor_name == "Cross")
                            type = ECursorType::Cross;
                        set_cursor(type);
                    }
                }
            });
        }
    }
}

void GLCanvas3D::on_prepare_volume_renamed(int object_idx, int volume_idx, const std::string &new_name)
{
    if (m_assembly_steps)
        m_assembly_steps->on_prepare_volume_renamed(object_idx, volume_idx, new_name);
}

void GLCanvas3D::post_event(wxEvent &&event)
{
    event.SetEventObject(m_canvas);
    wxPostEvent(m_canvas, event);
}

bool GLCanvas3D::init()
{
    if (m_initialized)
        return true;

    if (m_canvas == nullptr || m_context == nullptr)
        return false;

    // init dark mode status
    on_change_color_mode(wxGetApp().app_config->get("dark_color_mode") == "1", false);

    BOOST_LOG_TRIVIAL(info) << "enter";
    glsafe(::glClearColor(1.0f, 1.0f, 1.0f, 1.0f));
    glsafe(::glClearDepth(1.0f));

    glsafe(::glDepthFunc(GL_LESS));

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    // Set antialiasing / multisampling
    glsafe(::glDisable(GL_LINE_SMOOTH));
    glsafe(::glDisable(GL_POLYGON_SMOOTH));

    if (m_multisample_allowed)
        glsafe(::glEnable(GL_MULTISAMPLE));

    BOOST_LOG_TRIVIAL(info) << "before m_layers_editing init";
    if (m_canvas_type == ECanvasType::CanvasView3D)
        m_layers_editing.init();

    // on linux the gl context is not valid until the canvas is not shown on screen
    // we defer the geometry finalization of volumes until the first call to render()
    m_volumes.finalize_geometry(true);

    BOOST_LOG_TRIVIAL(info) << "before gizmo init";
    if (m_gizmos.is_enabled() && !m_gizmos.init())
        BOOST_LOG_TRIVIAL(error) << "Unable to initialize gizmos: please, check that all the required textures are available";

    BOOST_LOG_TRIVIAL(info) << "before _init_toolbars";
    if (!_init_toolbars())
        return false;

    BOOST_LOG_TRIVIAL(info) << "finish _init_toolbars";
    if (m_selection.is_enabled() && !m_selection.init())
        return false;

    BOOST_LOG_TRIVIAL(info) << "finish m_selection";

#if ENABLE_IMGUI_STYLE_EDITOR
    //BBS load render color for style editor
    GLVolume::load_render_colors();
    PartPlate::load_render_colors();
    GLGizmoBase::load_render_colors();
    GLCanvas3D::load_render_colors();
    Bed3D::load_render_colors();
#endif
    //if (!wxGetApp().is_gl_version_greater_or_equal_to(3, 0))
    //    wxGetApp().plater()->enable_wireframe(false);
    m_initialized = true;

    return true;
}

void GLCanvas3D::on_change_color_mode(bool is_dark, bool reinit) {
    m_is_dark = is_dark;
    // Bed color
    m_bed.on_change_color_mode(is_dark);
    // GcodeViewer color
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.on_change_color_mode(is_dark);
    // ImGui Style
    wxGetApp().imgui()->on_change_color_mode(is_dark);
    // Notification
    wxGetApp().plater()->get_notification_manager()->on_change_color_mode(is_dark);
    // DailyTips Window
    wxGetApp().plater()->get_dailytips()->on_change_color_mode(is_dark);
    // Preview Slider
    IMSlider *layers_slider = get_gcode_viewer().get_layers_slider();
    IMSlider *moves_slider  = get_gcode_viewer().get_moves_slider();
    if (layers_slider) layers_slider->on_change_color_mode(is_dark);
    if (moves_slider) moves_slider->on_change_color_mode(is_dark);
    // Partplate
    wxGetApp().plater()->get_partplate_list().on_change_color_mode(is_dark);

    // Toolbar
    if (m_canvas_type == CanvasView3D) {
        m_gizmos.on_change_color_mode(is_dark);
        if (reinit) {
            // reset svg
            _switch_toolbars_icon_filename();
            const auto& p_main_toolbar = get_main_toolbar();
            if (p_main_toolbar) {
                p_main_toolbar->set_icon_dirty();
            }
            wxGetApp().plater()->get_collapse_toolbar().set_icon_dirty();
        }
    }
    if (m_canvas_type == CanvasAssembleView) {
        m_gizmos.on_change_color_mode(is_dark);
        if (reinit) {
            _switch_toolbars_icon_filename();
            const auto& p_main_toolbar = get_main_toolbar();
            if (p_main_toolbar) {
                p_main_toolbar->set_icon_dirty();
            }
        }
        // The dark-mode switch relayouts/resizes the canvas, leaving the assembly
        if (m_assembly_steps)
            m_assembly_steps->on_color_mode_changed();
    }
}

void GLCanvas3D::set_as_dirty()
{
    m_dirty = true;
}

void GLCanvas3D::kick_render_fallback()
{
#if defined(__WXOSX__)
    // STUDIO-18472: when a canvas is brought to front by a tab switch its first
    // frame (and the scene loaded by reload_print/do_reslice) is normally drawn
    // from wxEVT_IDLE. After the Filament Manager WKWebView churn idle is starved
    // on macOS, so the Preview tab stays blank for a few seconds until idle
    // finally fires. Mark dirty and arm the CFRunLoopTimer-backed fallback so the
    // freshly loaded scene paints promptly; on_idle() stops it as soon as real
    // idle resumes.
    m_dirty = true;
    _ensure_render_fallback_running();
#endif
}

const float GLCanvas3D::get_scale() const
{
#if ENABLE_RETINA_GL
    return m_retina_helper->get_scale_factor();
#else
    return 1.0f;
#endif
}

const float GLCanvas3D::get_imgui_layout_scale() const
{
#if ENABLE_RETINA_GL
    // Windows draws these design pixels in window pixels (get_scale()==1) and does
    // not multiply by the desktop scale. At 150% the 365px text panel and 36px
    // move-tool icons are therefore 1/1.5 of a 96dpi point. Mac ImGui space is
    // framebuffer pixels, so the backing scale alone restores the full point size
    // and both widgets come out larger than that Windows view. 96/144 matches it.
    return get_scale() * (96.f / 144.f);
#else
    return 1.0f;
#endif
}

gcode::GCodeViewer& GLCanvas3D::get_gcode_viewer() const
{
    if (!m_p_gcode_viewer) {
        m_p_gcode_viewer = std::make_shared<gcode::GCodeViewer>();
    }
    return *m_p_gcode_viewer;
}

void GLCanvas3D::init_gcode_viewer(ConfigOptionMode mode, Slic3r::PresetBundle* preset_bundle)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.init(mode, preset_bundle);
}

void GLCanvas3D::reset_gcode_toolpaths()
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.reset();
}

void GLCanvas3D::update_gcode_sequential_view_current(unsigned int first, unsigned int last)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.update_sequential_view_current(first, last);
}

bool GLCanvas3D::is_in_same_model_object(const std::vector<int> volume_ids) {
    if (volume_ids.size() >= 2) {
        auto gl_volume        = m_selection.get_volume(volume_ids[0]);
        if (gl_volume) {
            std::set<int> object_sets;
            object_sets.insert(gl_volume->object_idx());
            for (int i = 1; i < volume_ids.size(); i++) {
                auto temp_volume = m_selection.get_volume(volume_ids[i]);
                if (temp_volume) {
                    auto temp_object_idx = temp_volume->object_idx();
                    if (object_sets.find(temp_object_idx) == object_sets.end()) { return false; }
                } else {
                    BOOST_LOG_TRIVIAL(info) << "check code";
                }
            }
            if (object_sets.size() == 1) {
                return true;
            }
        }
    }
    return false;
}

unsigned int GLCanvas3D::get_volumes_count() const {
    return (unsigned int)m_volumes.volumes.size();
}

void GLCanvas3D::reset_volumes(bool set_notice)
{
    if (!m_initialized)
        return;

    if (m_volumes.empty())
        return;

    _set_current(true);

    m_selection.clear();
    m_volumes.clear();
    // Drop the assembly BVH cache built from the volumes being released.
    clear_isolated_volumes_cache();
    m_dirty = true;
    if (set_notice) { _set_warning_notification(EWarning::ObjectOutside, false); }
}

// A GLVolume locates its ModelVolume by composite_id, which stores the plain index of the
// ModelObject in Model::objects. Model::delete_object(obj_idx) shifts every object after obj_idx
// down by one, but the volumes on screen survive that call: they are only rebuilt by the next
// reload_scene(). Operations that rewrite the Model inline, such as the cut, pump the event loop and
// so do get rendered in between, with composite_id resolving onto the wrong ModelObject.
//
// Call this right before Model::delete_object(). reload_scene() rewrites composite_id anyway, so
// callers that reload before the next frame do not need it.
void GLCanvas3D::reindex_volumes_for_object_removal(int obj_idx)
{
    for (GLVolume *volume : m_volumes.volumes) {
        // The wipe tower encodes 1000 + plate_id in object_id, it does not index the Model.
        if (volume == nullptr || volume->is_wipe_tower)
            continue;
        if (volume->composite_id.object_id == obj_idx) {
            // No ModelVolume left to point at, so there is no index to correct. Detaching makes
            // render() keep drawing what is already uploaded, instead of rebuilding the MMU meshes
            // from whichever object takes this index - geometry it would still draw with this
            // volume's own matrix. reload_scene() drops the volume later, or reattaches it if an
            // undo brings the original ModelVolume back.
            volume->mmuseg_detached_from_model = true;
        } else if (volume->composite_id.object_id > obj_idx) {
            // This volume's ModelObject moves down one slot, so the index has to follow it, the same
            // way PartPlateList::notify_instance_removed() moves the plate membership along.
            -- volume->composite_id.object_id;
        }
    }
}

//BBS: get current plater's bounding box
BoundingBoxf3 GLCanvas3D::_get_current_partplate_print_volume()
{
    BoundingBoxf3 test_volume;
    if (m_process && m_config)
    {
        BoundingBoxf3 plate_bb = m_process->get_current_plate()->get_bounding_box(false);
        BoundingBoxf3 print_volume({ plate_bb.min(0), plate_bb.min(1), 0.0 }, { plate_bb.max(0), plate_bb.max(1), m_config->opt_float("printable_height") });
        // Allow the objects to protrude below the print bed
        print_volume.min(2) = -1e10;
        print_volume.min(0) -= Slic3r::BuildVolume::BedEpsilon;
        print_volume.min(1) -= Slic3r::BuildVolume::BedEpsilon;
        print_volume.max(0) += Slic3r::BuildVolume::BedEpsilon;
        print_volume.max(1) += Slic3r::BuildVolume::BedEpsilon;
        test_volume = print_volume;
    }
    else
        test_volume = BoundingBoxf3();

    return test_volume;
}

static bool construct_error_string(ObjectFilamentResults& object_result, std::string& error_string)
{
    error_string.clear();
    if (!object_result.partly_outside_objects.empty()) {
        error_string += _u8L("Following objects are laid over the boundary of plate or exceeds the height limit:\n");
        for(auto& object: object_result.partly_outside_objects)
        {
            error_string += object->name;
            error_string += "\n";
        }
        error_string += _u8L("Please solve the problem by moving it totally on or off the plate, and confirming that the height is within the build volume.\n");
        return true;
    }
    return false;
}

static std::pair<bool, bool> construct_extruder_unprintable_error(ObjectFilamentResults& object_result, std::string& left_extruder_unprintable_text, std::string& right_extruder_unprintable_text)
{
    left_extruder_unprintable_text.clear();
    right_extruder_unprintable_text.clear();
    if (object_result.filaments.empty())
        return {false,false};

    std::string gc_pt = wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
    std::string gc_dep_nz = DevPrinterConfigUtil::get_toolhead_display_name(gc_pt, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::LowerCase);
    std::string gc_main_nz = DevPrinterConfigUtil::get_toolhead_display_name(gc_pt, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::LowerCase);
    const std::vector<std::string> nozzle_name_list = { _u8L(gc_dep_nz.c_str()), _u8L(gc_main_nz.c_str()) };

    std::vector<ObjectFilamentInfo> left_unprintable_objects;
    std::vector<ObjectFilamentInfo> right_unprintable_objects;

    std::vector<int> conflicted_filaments = object_result.filaments;

    auto mode = object_result.mode;

    for (auto& obj_filament : object_result.object_filaments) {
        if (mode == FilamentMapMode::fmmManual) {
            for (auto& elem : obj_filament.manual_filaments) {
                bool found_left = false, found_right = false;
                int filamnet_id = elem.first;
                int extruder_id = elem.second;
                if (extruder_id == 1 && !found_left) {
                    found_left = true;
                    left_unprintable_objects.emplace_back(obj_filament);
                }
                if (extruder_id == 2 && !found_right) {
                    found_right = true;
                    right_unprintable_objects.emplace_back(obj_filament);
                }
            }
        }
        else {
            if (!obj_filament.auto_filaments.empty()) {
                left_unprintable_objects.emplace_back(obj_filament);
                right_unprintable_objects.emplace_back(obj_filament);
            }
        }
    }

    Preset &preset = GUI::wxGetApp().preset_bundle->printers.get_edited_preset();
    float   left_x_min = 0, left_x_max = 0, left_y_min = 0, left_y_max = 0, left_z_min = 0, left_z_max = 0;
    float   right_x_min = 0, right_x_max = 0, right_y_min = 0, right_y_max = 0, right_z_min = 0, right_z_max = 0;
    auto printable_height_option = preset.config.option<ConfigOptionFloatsNullable>("extruder_printable_height");
    if (printable_height_option && printable_height_option->values.size() == 2) {
        left_z_max = (float) printable_height_option->values[0];
        right_z_max = (float) printable_height_option->values[1];
    }
    std::vector<Pointfs> printable_areas = preset.config.option<ConfigOptionPointsGroups>("extruder_printable_area")->values;
    if (printable_areas.size() == 2 && printable_areas[0].size() == 4) {
        left_x_min = printable_areas[0][0][0];
        left_y_min = printable_areas[0][0][1];
        left_x_max = printable_areas[0][2][0];
        left_y_max = printable_areas[0][2][1];

        right_x_min = printable_areas[1][0][0];
        right_y_min = printable_areas[1][0][1];
        right_x_max = printable_areas[1][2][0];
        right_y_max = printable_areas[1][2][1];
    }

    std::vector<std::string> tips(2);
    for (size_t idx = 0; idx < tips.size(); ++idx) {
        const auto& unprintable_objs = idx == 0 ? left_unprintable_objects : right_unprintable_objects;
        auto& output_text = idx == 0 ? left_extruder_unprintable_text : right_extruder_unprintable_text;
        if (unprintable_objs.empty())
            continue;
        std::string nozzle_name = nozzle_name_list[idx];
        std::string model_prefix;
        if ((idx == 0 && left_unprintable_objects.size() > 1) || (idx == 1 && right_unprintable_objects.size() > 1))
            model_prefix = (boost::format(_u8L("The position or size of some models exceeds the %s's printable range.")) % nozzle_name).str();
        else
            model_prefix = (boost::format(_u8L("The position or size of the model %s exceeds the %s's printable range."))
                           %object_result.object_filaments.front().object->name % nozzle_name).str();
        tips[idx] += model_prefix;

        tips[idx] += (boost::format(_u8L(" Please check and adjust the part's position or size to fit the printable range:\n"))).str();
        if (idx == 0) {
            std::string dep_nz_sc = DevPrinterConfigUtil::get_toolhead_display_name(gc_pt, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::SentenceCase);
            tips[idx] += (boost::format(_u8L(dep_nz_sc.c_str()) + std::string(": X:%1%-%2%, Y:%3%-%4%, Z:%5%-%6%\n"))
                         % format_number(left_x_min) % format_number(left_x_max) % format_number(left_y_min)
                         % format_number(left_y_max) % format_number(left_z_min) % format_number(left_z_max)).str();
        } else {
            std::string main_nz_sc = DevPrinterConfigUtil::get_toolhead_display_name(gc_pt, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::SentenceCase);
            tips[idx] += (boost::format(_u8L(main_nz_sc.c_str()) + std::string(": X:%1%-%2%, Y:%3%-%4%, Z:%5%-%6%"))
                         %format_number(right_x_min) %format_number(right_x_max) %format_number(right_y_min)
                         %format_number(right_y_max) %format_number(right_z_min) %format_number(right_z_max)).str();
        }
        output_text = tips[idx];
    }

    return { !left_unprintable_objects.empty(),!right_unprintable_objects.empty() };
}

ModelInstanceEPrintVolumeState GLCanvas3D::check_volumes_outside_state(ObjectFilamentResults* object_results) const
{
    //BBS: if not initialized, return inside directly insteadof assert
    if (!m_initialized) {
        return ModelInstancePVS_Inside;
    }
    //assert(m_initialized);

    ModelInstanceEPrintVolumeState state;
    m_volumes.check_outside_state(m_bed.build_volume(), &state, object_results,*m_model);

    construct_error_string(*object_results, get_object_clashed_text());
    construct_extruder_unprintable_error(*object_results, get_left_extruder_unprintable_text(), get_right_extruder_unprintable_text());
    return state;
}

bool GLCanvas3D::is_volumes_selected_and_sinking() const {
    for (GLVolume *volume : m_volumes.volumes) {
        if (volume->selected && volume->is_sinking() && !volume->is_below_printbed()) {
            return true;
        }
    }
    return false;
}

void GLCanvas3D::toggle_selected_volume_visibility(bool selected_visible)
{
    m_render_sla_auxiliaries = !selected_visible;
    if (selected_visible) {
        const Selection::IndicesList &idxs = m_selection.get_volume_idxs();
        if (idxs.size() > 0) {
            for (GLVolume *vol : m_volumes.volumes) {
                if (vol->is_wipe_tower || vol->composite_id.volume_id >= 0) {
                    vol->is_active = false;
                }
            }
            for (unsigned int idx : idxs) {
                GLVolume *v  = const_cast<GLVolume *>(m_selection.get_volume(idx));
                v->is_active = true;
            }
        }
    } else { // show all
        for (GLVolume *vol : m_volumes.volumes) {
            if (vol->is_wipe_tower || vol->composite_id.volume_id >= 0) {
                vol->is_active = true;
            }
        }
    }
}

void GLCanvas3D::toggle_sla_auxiliaries_visibility(bool visible, const ModelObject *mo, int instance_idx)
{
    m_render_sla_auxiliaries = visible;

    for (GLVolume* vol : m_volumes.volumes) {
        if (vol->composite_id.object_id >= 1000 &&
            vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count())
            continue; // the wipe tower
        if ((mo == nullptr || m_model->objects[vol->composite_id.object_id] == mo)
        && (instance_idx == -1 || vol->composite_id.instance_id == instance_idx)
        && vol->composite_id.volume_id < 0)
            vol->is_active = visible;
    }
}

void GLCanvas3D::toggle_model_objects_visibility(bool visible, const ModelObject* mo, int instance_idx, const ModelVolume* mv)
{
    for (GLVolume* vol : m_volumes.volumes) {
        // BBS: add partplate logic
        if (vol->composite_id.object_id >= 1000 &&
            vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count()) { // wipe tower
            vol->is_active = (visible && mo == nullptr);
        }
        else {
            if ((mo == nullptr || m_model->objects[vol->composite_id.object_id] == mo)
            && (instance_idx == -1 || vol->composite_id.instance_id == instance_idx)
            && (mv == nullptr || m_model->objects[vol->composite_id.object_id]->volumes[vol->composite_id.volume_id] == mv)) {
                vol->is_active = visible;

                if (instance_idx == -1) {
                    vol->force_native_color = false;
                    vol->force_neutral_color = false;
                } else {
                    auto  gizmo_type = m_gizmos.get_current_type();
                    if (m_gizmos.is_paint_gizmo()
                        && ! vol->is_modifier)
                        vol->force_neutral_color = true;
                    else if (gizmo_type == GLGizmosManager::BrimEars)
                        vol->force_neutral_color = false;
                    else if (gizmo_type == GLGizmosManager::MmuSegmentation)
                        vol->is_active = false;
                    else if (gizmo_type == GLGizmosManager::Text || gizmo_type == GLGizmosManager::MeshBoolean) {
                        vol->force_native_color  = false;
                        vol->force_neutral_color = false;
                    }
                    else
                        vol->force_native_color = true;
                }
            }
        }
    }
    if (visible && !mo)
        toggle_sla_auxiliaries_visibility(true, mo, instance_idx);

    if (!mo && !visible && !m_model->objects.empty() && (m_model->objects.size() > 1 || m_model->objects.front()->instances.size() > 1))
        _set_warning_notification(EWarning::SomethingNotShown, true);

    if (!mo && visible)
        _set_warning_notification(EWarning::SomethingNotShown, false);
}

void GLCanvas3D::update_instance_printable_state_for_object(const size_t obj_idx)
{
    ModelObject* model_object = m_model->objects[obj_idx];
    for (int inst_idx = 0; inst_idx < (int)model_object->instances.size(); ++inst_idx) {
        ModelInstance* instance = model_object->instances[inst_idx];

        for (GLVolume* volume : m_volumes.volumes) {
            if ((volume->object_idx() == (int)obj_idx) && (volume->instance_idx() == inst_idx)) {
                bool vol_printable = true;
                const int vi = volume->volume_idx();
                if (vi >= 0 && vi < (int) model_object->volumes.size() && model_object->volumes[vi])
                    vol_printable = model_object->volumes[vi]->printable();
                volume->printable = instance->printable && vol_printable;
                if (!volume->printable)
                    volume->render_color = GLVolume::UNPRINTABLE_COLOR;
            }
        }
    }
    update_all_objects_unprintable_warning();
}

void GLCanvas3D::update_instance_printable_state_for_objects(const std::vector<size_t>& object_idxs)
{
    for (size_t obj_idx : object_idxs)
        update_instance_printable_state_for_object(obj_idx);
}

void GLCanvas3D::set_config(const DynamicPrintConfig* config)
{
    m_config = config;
    m_layers_editing.set_config(config);
}

void GLCanvas3D::set_process(BackgroundSlicingProcess *process)
{
    m_process = process;
}

void GLCanvas3D::set_model(Model* model)
{
#if !BBL_RELEASE_TO_PUBLIC
    // [DIAG] temporary: trace assembly-canvas rebinding (only the assembly canvas owns m_assembly_steps).
    if (m_assembly_steps)
        BOOST_LOG_TRIVIAL(warning) << "[assemble-set_model] canvas=" << (void *) this
                                   << " new_model=" << (void *) model
                                   << " objects=" << (model ? model->objects.size() : 0)
                                   << " is_assembly_model=" << (model ? model->is_assembly_model : false);
#endif
    m_model = model;
    m_selection.set_model(m_model);
}

void GLCanvas3D::_rebuild_assembly_bvh_from_canvas()
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView || m_model == nullptr)
        return;

    s_enable_bvh = wxGetApp().app_config->get_bool("enable_bvh");

    std::vector<GLVolume *>             volumes;
    std::vector<BoundingBoxf3>          boxes;
    std::vector<AssemblePoseTarget>     targets;
    volumes.reserve(m_volumes.volumes.size());
    boxes.reserve(m_volumes.volumes.size());
    targets.reserve(m_volumes.volumes.size());

    for (GLVolume *vol : m_volumes.volumes) {
        if (vol == nullptr || vol->is_modifier || vol->is_wipe_tower || !vol->printable)
            continue;
        const int oi = vol->object_idx();
        const int vi = vol->volume_idx();
        if (oi < 0 || oi >= (int) m_model->objects.size())
            continue;
        ModelObject *obj = m_model->objects[oi];
        if (obj == nullptr || vi < 0 || vi >= (int) obj->volumes.size() || obj->volumes[vi] == nullptr)
            continue;
        ModelVolume *mv = obj->volumes[vi];
        if (!mv->is_model_part())
            continue;
        const int ii = vol->instance_idx();
        ModelInstance *inst = (ii >= 0 && ii < (int) obj->instances.size()) ? obj->instances[ii] : nullptr;
        if (inst == nullptr && !obj->instances.empty())
            inst = obj->instances.front();
        if (inst == nullptr)
            continue;

        volumes.push_back(vol);
        boxes.push_back(vol->transformed_bounding_box());
        AssemblePoseTarget target;
        target.object_id   = obj->id().id;
        target.instance_id = inst->id().id;
        target.part_guid   = !mv->assembly_src_guid().empty() ? mv->assembly_src_guid() : mv->part_guid();
        targets.push_back(std::move(target));
    }

    if (!s_enable_bvh) {
        s_assemble_candidate_volumes_size = (int) volumes.size();
        s_isolated_volumes.clear();
        s_bvh_primary_bounds.reset();
        s_bvh_expanded_bounds.reset();
        s_first_primary_bounds.reset();
        s_assemble_ratio        = 0;
        s_assemble_volume_ratio = 0;
        refresh_isolated_volumes_notification();
        return;
    }

    compute_assemble_ratio(volumes, boxes, targets);
    refresh_isolated_volumes_notification();
}

int GLCanvas3D::compute_assemble_ratio(const std::vector<GLVolume *> &         volumes,
                                       const std::vector<BoundingBoxf3> &      boxes,
                                       const std::vector<AssemblePoseTarget> & targets)
{
    s_assemble_candidate_volumes_size = (int) volumes.size();
    s_isolated_volumes.clear();
    s_bvh_primary_bounds.reset();
    s_bvh_expanded_bounds.reset();
    s_first_primary_bounds.reset();
    s_assemble_volume_ratio = 0;
    if (volumes.size() <= 1) {
        s_assemble_ratio = 0;
        return 0;
    }

    std::vector<bool> include(volumes.size(), true);
    _filter_assembly_thumbnail_candidates_by_bvh(volumes, boxes, targets, false, true, include);
    s_assemble_ratio = s_assemble_candidate_volumes_size == 0 ? 0
                       : 100 - (int) (s_isolated_volumes.size() * 100 / s_assemble_candidate_volumes_size);
    return s_assemble_ratio;
}

void GLCanvas3D::refresh_isolated_volumes_notification()
{
    auto *notify_mgr = wxGetApp().plater() ? wxGetApp().plater()->get_notification_manager() : nullptr;
    if (s_isolated_volumes.empty()) {
        if (notify_mgr)
            notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
        s_isolated_notification_shown = false;
        return;
    }
    // The click handler returns false, so the old popup stays up with the pre-move names.
    if (notify_mgr)
        notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
    _show_isolated_volumes_notification();
    s_isolated_notification_shown = true;
}

void GLCanvas3D::active_view() {
    if (m_assembly_steps) { // enter CanvasAssembleView
        m_assembly_steps->set_input(wxGetApp().imgui(), m_model, &get_active_camera(), &m_selection, &m_volumes, m_gizmos.get_current_type() != GLGizmosManager::Undefined);
        m_assembly_steps->deal_once_when_enter_assembly_view();
        //show imgui message
        if (s_isolated_volumes.empty()) {
            auto *notify_mgr = wxGetApp().plater() ? wxGetApp().plater()->get_notification_manager() : nullptr;
            if (notify_mgr)
                notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
            s_isolated_notification_shown = false;
        } else if (!s_isolated_notification_shown) {
            _show_isolated_volumes_notification();
            s_isolated_notification_shown = true;
        }
        _check_assembly_far_from_origin();
    }
}

void GLCanvas3D::restore_assembly_guide_ui_after_undo(int selected_folder_id, int keyframe_selected)
{
    if (!m_assembly_steps)
        return;
    m_assembly_steps->set_input(wxGetApp().imgui(), m_model, &get_active_camera(), &m_selection, &m_volumes,
                                m_gizmos.get_current_type() != GLGizmosManager::Undefined);
    m_assembly_steps->restore_guide_ui_after_undo(selected_folder_id, keyframe_selected);
}

void GLCanvas3D::capture_assembly_guide_ui_for_snapshot(int &out_selected_folder_id, int &out_keyframe_selected) const
{
    out_selected_folder_id = -1;
    out_keyframe_selected  = -1;
    if (!m_assembly_steps)
        return;
    m_assembly_steps->capture_guide_ui_for_snapshot(out_selected_folder_id, out_keyframe_selected);
}

void GLCanvas3D::append_step_import_to_assembly_tree(const std::vector<StepImportTreeNode>& step_nodes,
    const std::vector<size_t>&                    loaded_idxs,
    const std::string&                            source_path)
{
    if (m_model == nullptr || step_nodes.empty() || loaded_idxs.empty() || !m_assembly_steps)
        return;
    // Step 1 — translate model_object_idx from the imported Model's index space
    std::vector<StepImportTreeNode> remapped = step_nodes;
    for (StepImportTreeNode& node : remapped) {
        if (node.model_object_idx >= 0 && static_cast<size_t>(node.model_object_idx) < loaded_idxs.size())
            node.model_object_idx = static_cast<int>(loaded_idxs[node.model_object_idx]);
        else
            node.model_object_idx = -1;
    }
    // Step 2 — pick a uid offset that guarantees the new "step:<offset+id>" uids
    AssemblyTreeData& assembly_tree = m_model->get_assembly_tree_data();
    // long long (parsed via stoll) keeps the monotonically growing suffix safe from int overflow across repeated imports.
    long long uid_offset = 0;
    for (const auto& existing : assembly_tree.nodes) {
        if (existing.uid.rfind("step:", 0) != 0)
            continue;
        try {
            const long long suffix = std::stoll(existing.uid.substr(5));
            if (suffix > uid_offset)
                uid_offset = suffix;
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "ignore malformed step uid \""
                                       << existing.uid << "\": " << e.what();
        }
    }

    auto is_step_volume_node = [](const StepImportTreeNode& n) {
        return n.has_shape && n.component_count == 0;
    };
    // Step 3 — append the new step:<N> nodes onto Model::m_assembly_tree_data. We mirror
    std::map<size_t, int> local_to_tree_idx;
    int appended_count = 0;
    for (const StepImportTreeNode& node : remapped) {
        int parent_tree_idx = -1;
        if (node.parent_id != 0) {
            auto it = local_to_tree_idx.find(node.parent_id);
            if (it != local_to_tree_idx.end())
                parent_tree_idx = it->second;
        }

        int  object_idx = -1;
        bool selectable = !is_step_volume_node(node);
        if (node.model_object_idx >= 0 && static_cast<size_t>(node.model_object_idx) < m_model->objects.size()) {
            object_idx = node.model_object_idx;
            if (m_model->objects[object_idx] == nullptr)
                continue;
            if (is_step_volume_node(node) && m_model->objects[object_idx]->volumes.empty())
                continue;
            if (is_step_volume_node(node) && m_model->objects[object_idx]->volumes.size() <= 1)
                selectable = true;
        } else if (is_step_volume_node(node)) {
            continue;
        }

        std::string label = node.name.empty() ? _u8L("Unnamed") : node.name;
        if (is_step_volume_node(node) && selectable && object_idx >= 0 && !m_model->objects[object_idx]->name.empty())
            label = m_model->objects[object_idx]->name;

        AssemblyTreeNodeData tree_node;
        tree_node.id         = static_cast<int>(assembly_tree.nodes.size());
        tree_node.parent_id  = parent_tree_idx;
        tree_node.uid        = "step:" + std::to_string(uid_offset + static_cast<long long>(node.id));
        tree_node.label      = label;
        tree_node.object_idx = object_idx;
        tree_node.volume_idx = -1;
        tree_node.selectable = selectable;
        assembly_tree.nodes.emplace_back(std::move(tree_node));
        const int new_id = assembly_tree.nodes.back().id;

        if (parent_tree_idx >= 0)
            assembly_tree.nodes[parent_tree_idx].children.emplace_back(new_id);
        else
            assembly_tree.roots.emplace_back(new_id);

        local_to_tree_idx[node.id] = new_id;
        ++appended_count;
    }
    // Step 4 — seed the right-side m_assembly_steps tree (Folder/Object rows) for
    _create_assembly_steps_from_step_import_tree(remapped, source_path);
    // Step 5 — persist the freshly-seeded m_assembly_steps to m_model->assembly_json_str.
    m_assembly_steps->save_assembly_steps_json_to_model();
    m_dirty = true;
    BOOST_LOG_TRIVIAL(info) << "AssemblyTree: append_step_import path=" << source_path
                            << ", input_nodes=" << step_nodes.size()
                            << ", appended_tree_nodes=" << appended_count
                            << ", uid_offset=" << uid_offset;
}

void GLCanvas3D::notify_step_import()
{
    if (m_assembly_steps)
        m_assembly_steps->clear_last_recorded_volumes_guid();
}

const Selection& GLCanvas3D::get_selection() const
{
    return m_selection;
}

Selection& GLCanvas3D::get_selection()
{
    return m_selection;
}

void GLCanvas3D::bed_shape_changed()
{
    refresh_camera_scene_box();
    get_active_camera().requires_zoom_to_bed = true;
    m_dirty = true;
}

void GLCanvas3D::plates_count_changed()
{
    refresh_camera_scene_box();
    m_dirty = true;
}

void GLCanvas3D::set_use_clipping_planes(bool use)
{
    if (m_gizmos.get_current_type() == GLGizmosManager::EType::Text) {
        m_use_clipping_planes = false;
    }
    else{
        m_use_clipping_planes = use;
    }
}

void GLCanvas3D::set_color_by(const std::string &value) {
    m_color_by = value;
}

void GLCanvas3D::refresh_camera_scene_box()
{
    get_active_camera().set_scene_box(scene_bounding_box());
}

BoundingBoxf3 GLCanvas3D::assembly_view_cur_bounding_box() const {
    return m_model->bounding_box_in_assembly_view();
}

BoundingBoxf3 GLCanvas3D::assembly_current_step_bounding_box() const
{
    BoundingBoxf3 bb;
    if (m_canvas_type != ECanvasType::CanvasAssembleView || m_assembly_steps == nullptr)
        return bb;
    const std::set<int> step_objects = m_assembly_steps->current_step_focus_object_indices();
    if (step_objects.empty())
        return bb;
    for (const GLVolume *volume : m_volumes.volumes) {
        if (volume == nullptr || !volume->is_active)
            continue;
        if (step_objects.count(volume->object_idx()) == 0)
            continue;
        bb.merge(volume->transformed_bounding_box());
    }
    return bb;
}

BoundingBoxf3 GLCanvas3D::volumes_bounding_box(bool limit_to_expand_plate) const
{
    BoundingBoxf3 bb;
    BoundingBoxf3 expand_part_plate_list_box;
    bool          is_limit = limit_to_expand_plate;
    if (is_limit) {
        auto        plate_list_box    = wxGetApp().plater()->get_partplate_list().get_bounding_box();
        auto        horizontal_radius = 0.5 * sqrt(std::pow(plate_list_box.min[0] - plate_list_box.max[0], 2) + std::pow(plate_list_box.min[1] - plate_list_box.max[1], 2));
        const float scale             = 2;
        expand_part_plate_list_box.merge(plate_list_box.min - scale * Vec3d(horizontal_radius, horizontal_radius, 0));
        expand_part_plate_list_box.merge(plate_list_box.max + scale * Vec3d(horizontal_radius, horizontal_radius, 0));
    }
    for (const GLVolume *volume : m_volumes.volumes) {
        if (!m_apply_zoom_to_volumes_filter || ((volume != nullptr) && volume->zoom_to_volumes)) {
            const auto v_bb     = volume->transformed_bounding_box();
            if (is_limit && !expand_part_plate_list_box.overlap(v_bb))
                continue;
            // Skip absurdly large meshes and objects parked far from the world origin.
            // Far-but-small AABBs (max_size OK, center.norm huge) still poison zoom /
            // apply_projection (Camera::calc_tight_frustrum_zs_around → set_distance).
            if (v_bb.max_size() > 10000 || v_bb.center().norm() >= 10000) {//unit::mm more than 10m
                continue;
            }
            bb.merge(v_bb);
        }
    }
    return bb;
}

bool GLCanvas3D::is_volumes_limit_to_expand_plate() const {
    return m_canvas_type != ECanvasType::CanvasAssembleView;
}

BoundingBoxf3 GLCanvas3D::scene_bounding_box() const
{
    BoundingBoxf3 bb = volumes_bounding_box(is_volumes_limit_to_expand_plate());
    bb.merge(m_bed.extended_bounding_box());
    double h = m_bed.build_volume().printable_height();
    //FIXME why -h?
    bb.min.z() = std::min(bb.min.z(), -h);
    bb.max.z() = std::max(bb.max.z(), h);

    //BBS merge plate scene bounding box
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        PartPlateList& plate = wxGetApp().plater()->get_partplate_list();
        bb.merge(plate.get_bounding_box());
    }

    return bb;
}

BoundingBoxf3 GLCanvas3D::plate_scene_bounding_box(int plate_idx) const
{
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);

    BoundingBoxf3 bb = plate->get_bounding_box(true);
    if (m_config != nullptr) {
        double h = m_config->opt_float("printable_height");
        bb.min(2) = std::min(bb.min(2), -h);
        bb.max(2) = std::max(bb.max(2), h);
    }

    return bb;
}

bool GLCanvas3D::is_layers_editing_enabled() const
{
    return m_layers_editing.is_enabled();
}

bool GLCanvas3D::is_layers_editing_allowed() const
{
    return m_layers_editing.is_allowed();
}

void GLCanvas3D::reset_layer_height_profile()
{
    wxGetApp().plater()->take_snapshot("Variable layer height - Reset");
    m_layers_editing.reset_layer_height_profile(*this);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

void GLCanvas3D::adaptive_layer_height_profile(float quality_factor)
{
    wxGetApp().plater()->take_snapshot("Variable layer height - Adaptive");
    m_layers_editing.adaptive_layer_height_profile(*this, quality_factor);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

void GLCanvas3D::smooth_layer_height_profile(const HeightProfileSmoothingParams& smoothing_params)
{
    wxGetApp().plater()->take_snapshot("Variable layer height - Smooth all");
    m_layers_editing.smooth_layer_height_profile(*this, smoothing_params);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

bool GLCanvas3D::is_reload_delayed() const
{
    return m_reload_delayed;
}

void GLCanvas3D::enable_layers_editing(bool enable)
{
    m_layers_editing.set_enabled(enable);
    set_as_dirty();
}

void GLCanvas3D::release_layers_editing_toolbar_item()
{
    if (m_main_toolbar)
        m_main_toolbar->release_toggled_item("layersediting");
}

void GLCanvas3D::enable_legend_texture(bool enable)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.enable_legend(enable);
}

void GLCanvas3D::enable_picking(bool enable)
{
    m_picking_enabled = enable;
    m_selection.set_mode(Selection::Instance);
}

void GLCanvas3D::enable_moving(bool enable)
{
    m_moving_enabled = enable;
}

void GLCanvas3D::enable_gizmos(bool enable)
{
    m_gizmos.set_enabled(enable);
}

void GLCanvas3D::enable_selection(bool enable)
{
    m_selection.set_enabled(enable);
}

void GLCanvas3D::enable_main_toolbar(bool enable)
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return;
    }
    p_main_toolbar->set_enabled(enable);
}

void GLCanvas3D::reset_select_plate_toolbar_selection() {
    if (m_sel_plate_toolbar.m_all_plates_stats_item)
        m_sel_plate_toolbar.m_all_plates_stats_item->selected = false;
    if (wxGetApp().mainframe)
        wxGetApp().mainframe->update_slice_print_status(MainFrame::eEventSliceUpdate, true, true);
}

void GLCanvas3D::enable_select_plate_toolbar(bool enable)
{
    m_sel_plate_toolbar.set_enabled(enable);
}

void GLCanvas3D::_exit_assembly_to_3d_view()
{
    if (m_canvas != nullptr)
        wxPostEvent(m_canvas, SimpleEvent(EVT_GLVIEWTOOLBAR_3D));
    const_cast<GLGizmosManager *>(&m_gizmos)->reset_all_states();
    wxGetApp().plater()->get_view3D_canvas3D()->get_gizmos_manager().reset_all_states();
    GLVolume::explosion_ratio  = 1.0;
    wxGetApp().plater()->get_view3D_canvas3D()->reload_scene(true);
    {
        GLCanvas3D *                          view_3d       = wxGetApp().plater()->get_view3D_canvas3D();
        const auto& p_main_toolbar = view_3d->get_main_toolbar();
        if (!p_main_toolbar) { return; }
        std::shared_ptr<GLToolbarItem> assembly_item = p_main_toolbar->get_item("assembly_view");
        std::chrono::system_clock::time_point end           = std::chrono::system_clock::now();
        std::chrono::duration<int>            duration      = std::chrono::duration_cast<std::chrono::duration<int>>(end - assembly_item->get_start_time_point());
        int                                   times         = duration.count();
        NetworkAgent *agent = GUI::wxGetApp().getAgent();
        if (agent) {
            std::string name          = assembly_item->get_name() + "_duration";
            std::string value         = "";
            int         existing_time = 0;
            agent->track_get_property(name, value);
            try { if (value != "") { existing_time = std::stoi(value); } } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << current_exception_message();
            }
            BOOST_LOG_TRIVIAL(info) << "tool name:" << name << " duration: " << times + existing_time;
            agent->track_update_property(name, std::to_string(times + existing_time));
        }
    }
}

void GLCanvas3D::enable_return_toolbar(bool enable)
{
    m_return_toolbar.set_enabled(enable);
}

void GLCanvas3D::enable_dynamic_background(bool enable)
{
    m_dynamic_background_enabled = enable;
}

void GLCanvas3D::allow_multisample(bool allow)
{
    m_multisample_allowed = allow;
}

void GLCanvas3D::zoom_to_bed()
{
    BoundingBoxf3 box = m_bed.build_volume().bounding_volume();
    box.min.z() = 0.0;
    box.max.z() = 0.0;
    _zoom_to_box(box, DefaultCameraZoomToBedMarginFactor);
}

void GLCanvas3D::zoom_to_volumes()
{
    m_apply_zoom_to_volumes_filter = true;
    _zoom_to_box(volumes_bounding_box(is_volumes_limit_to_expand_plate()));
    m_apply_zoom_to_volumes_filter = false;
}

void GLCanvas3D::zoom_to_selection()
{
    if (!m_selection.is_empty())
        _zoom_to_box(m_selection.get_bounding_box());
}

void GLCanvas3D::zoom_to_gcode()
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    _zoom_to_box(t_gcode_viewer.get_paths_bounding_box(), 1.05);
}

void GLCanvas3D::zoom_to_plate(int plate_idx)
{
    BoundingBoxf3 box;
    if (plate_idx == REQUIRES_ZOOM_TO_ALL_PLATE) {
        box = wxGetApp().plater()->get_partplate_list().get_bounding_box();
        box.min.z() = 0.0;
        box.max.z() = 0.0;
        _zoom_to_box(box, DefaultCameraZoomToPlateMarginFactor);
    } else {
        PartPlate* plate = nullptr;
        if (plate_idx == REQUIRES_ZOOM_TO_CUR_PLATE) {
            plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
        }else {
            assert(plate_idx >= 0 && plate_idx < wxGetApp().plater()->get_partplate_list().get_plate_count());
            plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);
        }
        box = plate->get_bounding_box(true);
        box.min.z() = 0.0;
        box.max.z() = 0.0;
        _zoom_to_box(box, DefaultCameraZoomToPlateMarginFactor);
    }
}

void GLCanvas3D::zoom_to_fit()
{
    if (!can_show_3d_navigator())
        return;

    select_view("plate");
    if (m_selection.is_empty()) {
        if (m_canvas_type == ECanvasType::CanvasAssembleView) {
            // Inside a step card, fit the objects that step has added instead of
            // the whole model.
            const BoundingBoxf3 step_box = assembly_current_step_bounding_box();
            if (step_box.defined)
                _zoom_to_box(step_box);
            else
                zoom_to_volumes();
        }
        else
            zoom_to_bed();
    }
    else {
        zoom_to_selection();
    }
}

void GLCanvas3D::select_view(const std::string& direction)
{
    get_active_camera().select_view(direction);
    if (m_canvas != nullptr)
        m_canvas->Refresh();
}

void GLCanvas3D::select_plate()
{
    wxGetApp().plater()->get_partplate_list().select_plate_view();
    if (m_canvas != nullptr)
        m_canvas->Refresh();
}

void GLCanvas3D::update_volumes_colors_by_extruder()
{
    if (m_config != nullptr)
        m_volumes.update_colors_by_extruder(m_config);
}

int GLCanvas3D::get_main_toolbar_offset() const
{
    const float cnv_width              = get_canvas_size().get_width();
    const float collapse_toolbar_width = get_collapse_toolbar_width() * 2;

    float main_toolbar_width = 0.0f;
    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        main_toolbar_width = p_main_toolbar->get_width();
    }
    const float toolbar_total_width = main_toolbar_width + collapse_toolbar_width;

    if (cnv_width < toolbar_total_width) {
        return is_collapse_toolbar_on_left() ? collapse_toolbar_width : 0;
    } else {
        const float offset = (cnv_width - toolbar_total_width) / 2.f;
        return is_collapse_toolbar_on_left() ? offset + collapse_toolbar_width : offset;
    }
}

float GLCanvas3D::get_main_toolbar_left(int cnv_width,float inv_zoom) const {
    return (-0.5f * cnv_width + get_main_toolbar_offset()) * inv_zoom;
}

int GLCanvas3D::get_main_toolbar_height() const
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return 0;
    }
    return p_main_toolbar->get_height();
}

int GLCanvas3D::get_main_toolbar_width() const
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return 0;
    }
    return p_main_toolbar->get_width();
}

float GLCanvas3D::get_main_toolbar_scale() const
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return 1.0f;
    }
    return p_main_toolbar->get_scale();
}

bool GLCanvas3D::is_collapse_toolbar_on_left() const
{
    auto state = wxGetApp().plater()->get_sidebar_docking_state();
    return state == Sidebar::Left;
}

float GLCanvas3D::get_collapse_toolbar_width() const
{
    GLToolbar &collapse_toolbar = wxGetApp().plater()->get_collapse_toolbar();
    const auto state            = wxGetApp().plater()->get_sidebar_docking_state();

    return state != Sidebar::None ? collapse_toolbar.get_width() : 0;
}

float GLCanvas3D::get_collapse_toolbar_height() const
{
    GLToolbar &collapse_toolbar = wxGetApp().plater()->get_collapse_toolbar();
    const auto state            = wxGetApp().plater()->get_sidebar_docking_state();

    return state != Sidebar::None ? collapse_toolbar.get_height() : 0;
}

bool GLCanvas3D::make_current_for_postinit() {
    return _set_current(true);
}

void GLCanvas3D::mark_context_dirty()
{
    m_dirty_context = true;
}

void GLCanvas3D::render(bool only_init)
{
    if (m_in_render) {
        // if called recursively, return
        m_dirty = true;
        return;
    }

    m_in_render = true;
    Slic3r::ScopeGuard in_render_guard([this]() { m_in_render = false; });
    (void)in_render_guard;

    if (m_canvas == nullptr)
        return;

    //BBS: add enable_render
    if (!m_enable_render)
        return;

    // ensures this canvas is current and initialized
    if (!_is_shown_on_screen() || !_set_current(true) || !wxGetApp().init_opengl())
        return;

    if (!is_initialized() && !init())
        return;
    if (m_canvas_type == ECanvasType::CanvasView3D  && m_gizmos.get_current_type() == GLGizmosManager::Undefined) {
        enable_return_toolbar(false);
    }
    if (m_canvas_type == ECanvasType::CanvasPreview) {
        auto& t_gcode_viewer = get_gcode_viewer();
        t_gcode_viewer.enable_legend(true);
        t_gcode_viewer.init(wxGetApp().get_mode(), wxGetApp().preset_bundle);
    }

    if (! m_bed.build_volume().valid()) {
        // this happens at startup when no data is still saved under <>\AppData\Roaming\Slic3rPE
        post_event(SimpleEvent(EVT_GLCANVAS_UPDATE_BED_SHAPE));
        return;
    }

    wxGetApp().set_picking_effect(EPickingEffect::Silhouette);
    ColorRGB picking_color;
    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        picking_color.set(0, 1.0f);
        picking_color.set(1, 1.0f);
        picking_color.set(2, 0.0f);
    }
    else {
        picking_color.set(0, 1.0f);
        picking_color.set(1, 1.0f);
        picking_color.set(2, 1.0f);
    }
    wxGetApp().set_picking_color(picking_color);

    if (only_init)
        return;

#if ENABLE_ENVIRONMENT_MAP
    if (wxGetApp().is_editor())
        wxGetApp().plater()->init_environment_texture();
#endif // ENABLE_ENVIRONMENT_MAP

    const Size& cnv_size = get_canvas_size();
    // Probably due to different order of events on Linux/GTK2, when one switched from 3D scene
    // to preview, this was called before canvas had its final size. It reported zero width
    // and the viewport was set incorrectly, leading to tripping glAsserts further down
    // the road (in apply_projection). That's why the minimum size is forced to 10.
    Camera& camera = get_active_camera();
    camera.apply_viewport(0, 0, std::max(10u, (unsigned int)cnv_size.get_width()), std::max(10u, (unsigned int)cnv_size.get_height()));

    if (camera.requires_zoom_to_bed) {
        zoom_to_bed();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_bed = false;
    }

    if (camera.requires_zoom_to_plate > REQUIRES_ZOOM_TO_PLATE_IDLE) {
        zoom_to_plate(camera.requires_zoom_to_plate);
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_plate = REQUIRES_ZOOM_TO_PLATE_IDLE;
    }

    if (camera.requires_zoom_to_volumes) {
        zoom_to_volumes();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_volumes = false;
    }

    camera.apply_projection(_max_bounding_box(true, true, true,is_volumes_limit_to_expand_plate()));
    camera.update_frustum();

    m_frame_callback_list.clear();

    const std::array<int, 4>& viewport = camera.get_viewport();
    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    if (!p_ogl_manager) {
        return;
    }

    if (m_main_toolbar) {
        if (m_canvas_type == ECanvasType::CanvasView3D) {
            const auto toolbar_style = p_ogl_manager->get_toolbar_rendering_style();
            m_main_toolbar->set_rendering_mode(static_cast<GLToolbar::EToolbarRenderingMode>(toolbar_style));
        }
    }

    auto& ogl_manager = *p_ogl_manager;
    ogl_manager.set_viewport_size(viewport[2], viewport[3]);

    ogl_manager.bind_vao();

    // Sync ImGui's DisplaySize to THIS canvas's current size before NewFrame.
    wxGetApp().imgui()->set_display_size(static_cast<float>(cnv_size.get_width()),
        static_cast<float>(cnv_size.get_height()));

    wxGetApp().imgui()->new_frame();

    if (m_picking_enabled) {
        if (m_rectangle_selection.is_dragging())
            // picking pass using rectangle selection
            _rectangular_selection_picking_pass();
        //BBS: enable picking when no volumes for partplate logic
        //else if (!m_volumes.empty())
        else
            // regular picking pass
            _picking_pass();
    }
    glsafe(::glViewport(viewport[0], viewport[1], viewport[2], viewport[3]));
    EPickingEffect picking_effect = wxGetApp().get_picking_effect();
    if (EPickingEffect::Disabled != picking_effect) {
        if (!ogl_manager.are_framebuffers_supported()) {
            picking_effect = EPickingEffect::StencilOutline; // use stencil outline as framebuffer not supported yet.
        }
        if (!m_gizmos.is_allow_show_volume_highlight_outline()) {
            picking_effect = EPickingEffect::Disabled;
        }
    }

    const bool off_screen_rendering_enabled = ogl_manager.is_fxaa_enabled();

    if (m_picking_enabled && EPickingEffect::Silhouette == picking_effect) {
        _render_silhouette_effect();
    }

    std::string write_to_framebuffer_name{};
    if (off_screen_rendering_enabled) {
        write_to_framebuffer_name = "mainframe";
        OpenGLManager::FrameBufferModifier main_frame(ogl_manager, write_to_framebuffer_name, ogl_manager.get_msaa_type());
    }
    else {
        write_to_framebuffer_name = OpenGLManager::s_back_frame;
        OpenGLManager::FrameBufferModifier main_frame(ogl_manager, write_to_framebuffer_name);
    }

#if ENABLE_RENDER_PICKING_PASS
    if (!m_picking_enabled || !m_show_picking_texture) {
#endif // ENABLE_RENDER_PICKING_PASS
    // draw scene
    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    _render_background();

    //BBS add partplater rendering logic
    bool only_current = false, only_body = false, show_axes = true, no_partplate = false;
    bool show_grid = true;
    GLGizmosManager::EType gizmo_type = m_gizmos.get_current_type();
    if (m_canvas_type != CanvasView3D || m_gizmos.is_show_only_active_plate()) {
        //only_body = true;
        if (m_gizmos.get_object_located_outside_plate()) {
            no_partplate = true;
        }
        else {
            only_current = true;
        }
    } else if (m_gizmos.get_current_type() == GLGizmosManager::EType::Text) {
        if (m_gizmos.is_only_text_volume()) {
            only_current = false;
        } else {
            only_current = true;
        }
    } else if (m_gizmos.is_paint_gizmo())
        no_partplate = true;
    else if (gizmo_type == GLGizmosManager::BrimEars && !camera.is_looking_downward())
        show_grid = false;

    /* view3D render*/
    int hover_id = (m_hover_plate_idxs.size() > 0) ? m_hover_plate_idxs.front() : -1;
    bool b_with_stencil_outline = !m_gizmos.is_running() && (EPickingEffect::StencilOutline == picking_effect);
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        //BBS: add outline logic
        _render_objects(m_volumes,GLVolumeCollection::ERenderType::Opaque, b_with_stencil_outline);
        if (!m_paint_outline_volumes.empty()) {
            _render_objects(m_paint_outline_volumes, GLVolumeCollection::ERenderType::Opaque, b_with_stencil_outline,true);
        }
        _render_sla_slices();
        _render_selection();
        if (!no_partplate)
            _render_bed(!camera.is_looking_downward(), show_axes);
        if (!no_partplate) //BBS: add outline logic
            _render_platelist(!camera.is_looking_downward(), only_current, only_body, hover_id, true, show_grid);
        _render_objects(m_volumes, GLVolumeCollection::ERenderType::Transparent, b_with_stencil_outline);
        _render_objects(m_paint_outline_volumes, GLVolumeCollection::ERenderType::Transparent, b_with_stencil_outline, true);
    }
    /* preview render */
    else if (m_canvas_type == ECanvasType::CanvasPreview && m_render_preview) {
        _render_objects(m_volumes, GLVolumeCollection::ERenderType::Opaque, b_with_stencil_outline);
        _render_sla_slices();
        _render_selection();
        _render_bed(!camera.is_looking_downward(), show_axes);
        _render_platelist(!camera.is_looking_downward(), only_current, true, hover_id);
        // BBS: GUI refactor: add canvas size as parameters
        _render_gcode(cnv_size.get_width(), cnv_size.get_height());
    }
    /* assemble render*/
    else if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        //BBS: add outline logic
        bool hide_axes_in_assembly = m_assembly_steps && m_assembly_steps->should_hide_world_axes();
        if (m_show_world_axes && !hide_axes_in_assembly) {
            m_axes.render();
        }
        if (m_show_world_grid && !hide_axes_in_assembly) {
            // Grid covers the XY projection of all GLVolumes (slightly expanded, capped at 500mm).
            m_world_grid.set_from_aabb(volumes_bounding_box(/*limit_to_expand_plate=*/false));
            m_world_grid.set_dark(m_is_dark);
            m_world_grid.set_scale_factor(get_scale());
            m_world_grid.render();
        }
        _render_objects(m_volumes, GLVolumeCollection::ERenderType::Opaque, b_with_stencil_outline);
        //_render_bed(!camera.is_looking_downward(), show_axes);
        _render_plane();
        _render_bvh_primary_bounds();
        //BBS: add outline logic insteadof selection under assemble view
        //_render_selection();
        // BBS: add outline logic
        _render_objects(m_volumes, GLVolumeCollection::ERenderType::Transparent, b_with_stencil_outline);
    }

    // Sample the scene before gizmos or overlays can change its depth buffer.
    if (m_mouse.drag.orbit_start && m_mouse.dragging && !m_mouse.drag.orbit_target) {
        const Point& start = *m_mouse.drag.orbit_start;
        if (start.x() >= 0 && start.x() < viewport[2] && start.y() >= 0 && start.y() < viewport[3]) {
            const int y = viewport[3] - 1 - start.y();
            GLfloat depth = 1.0f;
            if (ogl_manager.read_pixel(write_to_framebuffer_name, start.x(), y, 1, 1, EPixelFormat::DepthComponent, EPixelDataType::Float, &depth)
                && depth >= 0.0f && depth < 1.0f) {
                Vec3d point;
                igl::unproject(Vec3d(start.x() + 0.5, y + 0.5, depth), camera.get_view_matrix().matrix(),
                               camera.get_projection_matrix().matrix(), Vec4i(viewport.data()), point);
                if (point.allFinite())
                    m_mouse.drag.orbit_target = point;
            }
        }
    }

     if (m_picking_enabled && EPickingEffect::Silhouette == picking_effect) {
         _composite_silhouette_effect();
     }

    _render_sequential_clearance();
#if ENABLE_RENDER_SELECTION_CENTER
    _render_selection_center();
#endif // ENABLE_RENDER_SELECTION_CENTER

    // sidebar hints need to be rendered before the gizmos because the depth buffer
    // could be invalidated by the following gizmo render methods
    _render_selection_sidebar_hints();
    _render_current_gizmo();

    _rebuild_postprocessing_pipeline(p_ogl_manager, write_to_framebuffer_name, OpenGLManager::s_back_frame, viewport[2], viewport[3]);

#if ENABLE_RENDER_PICKING_PASS
    }
#endif // ENABLE_RENDER_PICKING_PASS

#if ENABLE_SHOW_CAMERA_TARGET
    _render_camera_target();
#endif // ENABLE_SHOW_CAMERA_TARGET
    if (m_picking_enabled && m_rectangle_selection.is_dragging())
        m_rectangle_selection.render(*this);

    // draw overlays
    _render_overlays();

    if (wxGetApp().plater()->is_render_statistic_dialog_visible()) {
        // Match the canvas tooltip styling: dark window background with white text,
        // no rounding/border, compact padding (see GLCanvas3D::Tooltip::render).
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.13f, 0.13f, 0.13f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));

        ImGui::ShowMetricsWindow();

        ImGuiWrapper& imgui = *wxGetApp().imgui();
        imgui.begin(std::string("Render statistics"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        imgui.text("FPS (SwapBuffers() calls per second):");
        ImGui::SameLine();
        imgui.text(std::to_string(m_render_stats.get_fps_and_reset_if_needed()));
        ImGui::Separator();
        imgui.text("Compressed textures:");
        ImGui::SameLine();
        imgui.text(OpenGLManager::are_compressed_textures_supported() ? "supported" : "not supported");
        imgui.text("Max texture size:");
        ImGui::SameLine();
        imgui.text(std::to_string(OpenGLManager::get_gl_info().get_max_tex_size()));
        imgui.end();

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
    }

#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
    if (wxGetApp().is_editor() && wxGetApp().plater()->is_view3D_shown())
        wxGetApp().plater()->render_project_state_debug_window();
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

    if (wxGetApp().plater()->is_render_statistic_dialog_visible()) {
        camera.debug_render();
        camera.debug_frustum();
    }

#if ENABLE_IMGUI_STYLE_EDITOR
    if (wxGetApp().get_mode() == ConfigOptionMode::comDevelop)
        _render_style_editor();
#endif


    std::string tooltip;

	// Negative coordinate means out of the window, likely because the window was deactivated.
	// In that case the tooltip should be hidden.
    if (m_mouse.position.x() >= 0. && m_mouse.position.y() >= 0.) {
        if (tooltip.empty())
            tooltip = m_layers_editing.get_tooltip(*this);

	    if (tooltip.empty())
	        tooltip = m_gizmos.get_tooltip();

        if (tooltip.empty()) {
            const auto& p_main_toolbar = get_main_toolbar();
            if (p_main_toolbar) {
                tooltip = p_main_toolbar->get_tooltip();
            }
        }

	    if (tooltip.empty())
            tooltip = wxGetApp().plater()->get_collapse_toolbar().get_tooltip();

        // Show tip when hovering an unprintable object volume.
        if (tooltip.empty() && !m_hover_volume_idxs.empty()) {
            const int volume_idx = get_first_hover_volume_idx();
            if (volume_idx >= 0 && volume_idx < (int)m_volumes.volumes.size()) {
                const GLVolume *volume = m_volumes.volumes[volume_idx];
                if (volume != nullptr && !volume->is_wipe_tower && !volume->printable)
                    tooltip = _u8L("Unprintable object");
            }
        }

        // BBS
#if 0
	    if (tooltip.empty())
            tooltip = wxGetApp().plater()->get_view_toolbar().get_tooltip();
#endif
    }

    set_tooltip(tooltip);

    if (m_tooltip_enabled) {
        float offset_x = std::atof(wxGetApp().app_config->get("3d_middle_tooltip_offset_x").c_str());
        float offset_y = std::atof(wxGetApp().app_config->get("3d_middle_tooltip_offset_y").c_str());
        Vec2d position = m_mouse.position + Vec2d(offset_x,offset_y);
        m_tooltip.render(position, *this);
    }

    wxGetApp().plater()->get_mouse3d_controller().render_settings_dialog(*this);

    float right_margin = SLIDER_DEFAULT_RIGHT_MARGIN;
    float bottom_margin = SLIDER_DEFAULT_BOTTOM_MARGIN;
    if (m_canvas_type == ECanvasType::CanvasPreview) {
        right_margin = SLIDER_RIGHT_MARGIN;
        bottom_margin = SLIDER_BOTTOM_MARGIN;
    }
    // In the assembly view, suppress notification toasts while exporting (PDF / video)
    const bool suppress_notifications = m_canvas_type == ECanvasType::CanvasAssembleView
        && m_assembly_steps && m_assembly_steps->is_play_or_export_mode();
    if (!suppress_notifications)
        wxGetApp().plater()->get_notification_manager()->render_notifications(*this, get_overlay_window_width(), bottom_margin, right_margin);
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        const Size& cnv_size = get_canvas_size();
        wxGetApp().plater()->get_dailytips()->render(cnv_size.get_width(), cnv_size.get_height());
    }

    wxGetApp().imgui()->render();

    if (m_assembly_steps) {
        // PBO async readback for video recording (before SwapBuffers).Drive both video capture and assembly-guide PDF capture state machines
        // through AssemblyStepsUtils — GLCanvas3D only owns the imgui debug UI for these features now.
        m_assembly_steps->process_video_capture_per_frame();
        m_assembly_steps->process_assembly_pdf_capture();
    }

    ogl_manager.unbind_vao();
    ogl_manager.clear_dirty();
    m_canvas->SwapBuffers();

    for (const auto& cb : m_frame_callback_list) {
        cb();
    }

    m_render_stats.increment_fps_counter();
}

void GLCanvas3D::render_thumbnail(ThumbnailData &         thumbnail_data,
                                  unsigned int            w,
                                  unsigned int            h,
                                  const ThumbnailsParams &thumbnail_params,
                                  Camera::EType           camera_type,
                                  Camera::ViewAngleType   camera_view_angle_type,
                                  bool                    for_picking,
                                  bool                    ban_light,
                                  const ExtraThumbData&   extra_thumb_data)
{
    ModelObjectPtrs &model_objects = GUI::wxGetApp().model().objects;
    std::vector<std::array<float, 4>> colors = wxGetApp().plater()->get_extruders_colors();
    render_thumbnail(thumbnail_data, colors, w, h, thumbnail_params, model_objects, m_volumes, camera_type, camera_view_angle_type, for_picking, ban_light, extra_thumb_data);
}

void GLCanvas3D::render_thumbnail(ThumbnailData &                    thumbnail_data,
                                  std::vector<std::array<float, 4>> &extruder_colors,
                                  unsigned int                       w,
                                  unsigned int                       h,
                                  const ThumbnailsParams &           thumbnail_params,
                                  ModelObjectPtrs &                  model_objects,
                                  const GLVolumeCollection &         volumes,
                                  Camera::EType                      camera_type,
                                  Camera::ViewAngleType              camera_view_angle_type,
                                  bool                               for_picking,
                                  bool                               ban_light,
                                  const ExtraThumbData&              extra_thumb_data)
{
    const auto& shader = wxGetApp().get_shader("thumbnail");
    if (!shader) {
        return;
    }

    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    p_ogl_manager->bind_vao();
    p_ogl_manager->bind_shader(shader);

    render_thumbnail_framebuffer(p_ogl_manager, thumbnail_data, w, h, thumbnail_params, wxGetApp().plater()->get_partplate_list(), model_objects, volumes, extruder_colors,
                                 shader, camera_type, camera_view_angle_type, for_picking, ban_light, extra_thumb_data);


    p_ogl_manager->unbind_shader();
    p_ogl_manager->unbind_vao();
}

void GLCanvas3D::render_calibration_thumbnail(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params)
{
    //load current plate gcode
    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    if (!p_ogl_manager) {
        return;
    }
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.render_calibration_thumbnail(thumbnail_data, w, h, thumbnail_params,
        wxGetApp().plater()->get_partplate_list(), *p_ogl_manager);
}

//BBS
void GLCanvas3D::select_curr_plate_all()
{
    m_selection.add_curr_plate();
    m_dirty = true;
}

void GLCanvas3D::select_object_from_idx(std::vector<int>& object_idxs) {
    m_selection.add_object_from_idx(object_idxs);
    m_dirty = true;
}

//BBS
void GLCanvas3D::remove_curr_plate_all()
{
    m_selection.remove_curr_plate();
    m_dirty = true;
}

void GLCanvas3D::select_all()
{
    if (!m_gizmos.is_allow_select_all()) {
        return;
    }
    m_selection.add_all();
    m_dirty = true;
    // In the assembly view keep the step/tree state in sync with the selection,
    // mirroring what a manual volume pick does.
    if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps) {
        m_assembly_steps->set_selection_origin(SelectionOrigin::GLVolume);
        m_assembly_steps->sync_tree_ui_selection_from_canvas();
    }
}

void GLCanvas3D::deselect_all()
{
    m_selection.remove_all();
    // BBS
    //wxGetApp().obj_manipul()->set_dirty();
    m_gizmos.reset_all_states();
    m_gizmos.update_data();
    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
}

void GLCanvas3D::exit_gizmo() {
    if (m_gizmos.get_current_type() != GLGizmosManager::Undefined) {
        m_gizmos.reset_all_states();
        m_gizmos.update_data();
    }
}

void GLCanvas3D::do_something_after_gizmo_exit()
{
    if (m_assembly_steps && get_gizmos_manager().is_allow_x_ray_in_assembly())
        m_assembly_steps->apply_keyframe_display_mode();
}

void GLCanvas3D::close_project_and_save_assembly_steps_tree()//dont delete
{
    if (m_assembly_steps) {
        m_assembly_steps->save_assembly_steps_json_to_model();
    }
}

void GLCanvas3D::new_project_clear_assembly_steps_tree_view(bool save) {//dont delete
    if (m_assembly_steps)
        m_assembly_steps->new_project_clear_assembly_steps_tree_view();
}

bool GLCanvas3D::prepare_assembly_steps_for_project_save()//dont delete
{
    const bool changed = m_assembly_steps && m_assembly_steps->prepare_project_save_end_frame();
    if (changed)
        m_dirty = true;
    return changed;
}

bool GLCanvas3D::is_assembly_guide_node_selected() const
{
    return m_assembly_steps && m_assembly_steps->has_selected_node();
}

bool GLCanvas3D::can_add_selected_to_assembly_step() const//dont delete
{
    return m_assembly_steps && m_assembly_steps->can_add_selected_to_assembly_step();
}

bool GLCanvas3D::can_add_selected_to_current_assembly_step() const//dont delete
{
    return m_assembly_steps && m_assembly_steps->can_add_selected_to_current_assembly_step();
}

bool GLCanvas3D::is_allow_use_gizmo_in_different_view() const
{
    // Non-assembly canvases keep normal gizmo behavior.
    if (m_canvas_type != ECanvasType::CanvasAssembleView || !m_assembly_steps)
        return true;
    // OverallPreview: full assemble gizmo set. Normal steps: Move / Rotate only
    // (via get_special_allow_gizmos).
    return m_assembly_steps->is_overall_preview_mode() || !get_special_allow_gizmos().empty();
}

bool GLCanvas3D::is_allow_gizmo_active() const
{
    // Non-assembly canvases keep normal gizmo activability.
    if (m_canvas_type != ECanvasType::CanvasAssembleView || !m_assembly_steps)
        return true;
    return m_assembly_steps->is_selection_added_to_current_step();
}

std::vector<int> GLCanvas3D::get_special_allow_gizmos() const
{
    std::vector<int> out;
    // Non-OverallPreview assemble steps: only Move / Rotate.
    // OverallPreview returns empty so get_selectable_idxs falls back to the
    // hardcoded assemble list (Move / Rotate / Measure / Assembly / MmuSegmentation).
    if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps &&
        !m_assembly_steps->is_overall_preview_mode()) {
        out.push_back(static_cast<int>(GLGizmosManager::EType::Move));
        out.push_back(static_cast<int>(GLGizmosManager::EType::Rotate));
    }
    return out;
}

std::vector<std::pair<int, std::string>> GLCanvas3D::assembly_step_choices() const {//dont delete
    if (m_assembly_steps) {
        return m_assembly_steps->assembly_step_choices();
    }
    static std::vector<std::pair<int, std::string>> empty_list;
    return empty_list;
}

void GLCanvas3D::add_selected_to_new_assembly_step()//dont delete
{
    if (m_assembly_steps)
        m_assembly_steps->add_selected_to_new_assembly_step();
}

void GLCanvas3D::add_selected_to_current_assembly_step()//dont delete
{
    if (m_assembly_steps)
        m_assembly_steps->add_selected_to_current_assembly_step();
}

void GLCanvas3D::add_selected_to_assembly_step(int folder_idx)//dont delete
{
    if (m_assembly_steps)
        m_assembly_steps->add_selected_to_assembly_step(folder_idx);
}

void GLCanvas3D::delete_selected()
{
    m_selection.erase();
}

void GLCanvas3D::ensure_on_bed(unsigned int object_idx, bool allow_negative_z)
{
    //BBS if asseble view canvas
    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        return;
    }

    if (allow_negative_z)
        return;

    typedef std::map<std::pair<int, int>, double> InstancesToZMap;
    InstancesToZMap instances_min_z;

    for (GLVolume* volume : m_volumes.volumes) {
        if (volume->object_idx() == (int)object_idx && !volume->is_modifier) {
            double min_z = volume->transformed_convex_hull_bounding_box().min.z();
            std::pair<int, int> instance = std::make_pair(volume->object_idx(), volume->instance_idx());
            InstancesToZMap::iterator it = instances_min_z.find(instance);
            if (it == instances_min_z.end())
                it = instances_min_z.insert(InstancesToZMap::value_type(instance, DBL_MAX)).first;

            it->second = std::min(it->second, min_z);
        }
    }

    for (GLVolume* volume : m_volumes.volumes) {
        std::pair<int, int> instance = std::make_pair(volume->object_idx(), volume->instance_idx());
        InstancesToZMap::iterator it = instances_min_z.find(instance);
        if (it != instances_min_z.end())
            volume->set_instance_offset(Z, volume->get_instance_offset(Z) - it->second);
    }
}

bool GLCanvas3D::is_gcode_legend_enabled() const
{
    auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.is_legend_enabled();
}

std::vector<double> GLCanvas3D::get_gcode_layers_zs() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    const auto& t_layers = t_gcode_viewer.get_layers_zs();
    std::vector<double> layer_z_list;
    layer_z_list.reserve(t_layers.size());
    for (int i = 0; i < t_layers.size(); ++i) {
        layer_z_list.emplace_back(t_layers[i]);
    }
    return layer_z_list;
}

int GLCanvas3D::get_gcode_layers_count() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.get_layers_zs().size();
}

std::vector<double> GLCanvas3D::get_volumes_print_zs(bool active_only) const
{
    return m_volumes.get_current_print_zs(active_only);
}

void GLCanvas3D::set_gcode_options_visibility_from_flags(unsigned int flags)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.set_options_visibility_from_flags(flags);
}

unsigned int GLCanvas3D::get_gcode_options_visibility_flags() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.get_options_visibility_flags();
}

void GLCanvas3D::set_volumes_z_range(const std::array<double, 2>& range)
{
    m_volumes.set_range(range[0] - 1e-6, range[1] + 1e-6);
}

std::vector<CustomGCode::Item>& GLCanvas3D::get_custom_gcode_per_print_z() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.get_custom_gcode_per_print_z();
}

size_t GLCanvas3D::get_gcode_extruders_count() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.get_extruders_count();
}

std::vector<int> GLCanvas3D::load_object(const ModelObject& model_object, int obj_idx, std::vector<int> instance_idxs, bool lod_enabled)
{
    if (instance_idxs.empty()) {
        for (unsigned int i = 0; i < model_object.instances.size(); ++i) {
            instance_idxs.emplace_back(i);
        }
    }
    return m_volumes.load_object(&model_object, obj_idx, instance_idxs, m_color_by, m_initialized, lod_enabled);
}

std::vector<int> GLCanvas3D::load_object(const Model& model, int obj_idx, bool lod_enabled)
{
    if (0 <= obj_idx && obj_idx < (int)model.objects.size()) {
        const ModelObject* model_object = model.objects[obj_idx];
        if (model_object != nullptr)
            return load_object(*model_object, obj_idx, std::vector<int>(), lod_enabled);
    }

    return std::vector<int>();
}

void GLCanvas3D::mirror_selection(Axis axis)
{
    TransformationType transformation_type;
    //transformation_type.set_world();
    transformation_type.set_relative();
    m_selection.setup_cache();
    m_selection.mirror(axis, transformation_type);
    do_mirror(L("Mirror Object"));
    // BBS
    //wxGetApp().obj_manipul()->set_dirty();
}

// Reload the 3D scene of
// 1) Model / ModelObjects / ModelInstances / ModelVolumes
// 2) Print bed
// 3) SLA support meshes for their respective ModelObjects / ModelInstances
// 4) Wipe tower preview
// 5) Out of bed collision status & message overlay (texture)
void GLCanvas3D::reload_scene(bool refresh_immediately, bool force_full_scene_refresh)
{
    if (m_canvas == nullptr || m_config == nullptr || m_model == nullptr)
        return;

    if (!m_initialized)
        return;

    _set_current(true);

    m_hover_volume_idxs.clear();

    struct ModelVolumeState {
        ModelVolumeState(const GLVolume* volume) :
            model_volume(nullptr), geometry_id(volume->geometry_id), volume_idx(-1) {}
        ModelVolumeState(const ModelVolume* model_volume, const ObjectID& instance_id, const GLVolume::CompositeID& composite_id) :
            model_volume(model_volume), geometry_id(std::make_pair(model_volume->id().id, instance_id.id)), composite_id(composite_id), volume_idx(-1) {}
        ModelVolumeState(const ObjectID& volume_id, const ObjectID& instance_id) :
            model_volume(nullptr), geometry_id(std::make_pair(volume_id.id, instance_id.id)), volume_idx(-1) {}
        bool new_geometry() const { return this->volume_idx == size_t(-1); }
        const ModelVolume* model_volume;
        // ObjectID of ModelVolume + ObjectID of ModelInstance
        // or timestamp of an SLAPrintObjectStep + ObjectID of ModelInstance
        std::pair<size_t, size_t>   geometry_id;
        GLVolume::CompositeID       composite_id;
        // Volume index in the new GLVolume vector.
        size_t                      volume_idx;
    };
    std::vector<ModelVolumeState> model_volume_state;
    std::vector<ModelVolumeState> aux_volume_state;

    struct GLVolumeState {
        GLVolumeState() :
            volume_idx(size_t(-1)) {}
        GLVolumeState(const GLVolume* volume, unsigned int volume_idx) :
            composite_id(volume->composite_id), volume_idx(volume_idx) {}
        GLVolumeState(const GLVolume::CompositeID &composite_id) :
            composite_id(composite_id), volume_idx(size_t(-1)) {}

        GLVolume::CompositeID       composite_id;
        // Volume index in the old GLVolume vector.
        size_t                      volume_idx;
    };

    // SLA steps to pull the preview meshes for.
	typedef std::array<SLAPrintObjectStep, 3> SLASteps;
    SLASteps sla_steps = { slaposDrillHoles, slaposSupportTree, slaposPad };
    struct SLASupportState {
        std::array<PrintStateBase::StateWithTimeStamp, std::tuple_size<SLASteps>::value> step;
    };
    // State of the sla_steps for all SLAPrintObjects.
    std::vector<SLASupportState>   sla_support_state;

    std::vector<size_t> instance_ids_selected;
    std::vector<size_t> map_glvolume_old_to_new(m_volumes.volumes.size(), size_t(-1));
    std::vector<GLVolumeState> deleted_volumes;
    // BBS
    std::vector<GLVolumeState> deleted_wipe_towers;
    std::vector<GLVolume*> glvolumes_new;
    glvolumes_new.reserve(m_volumes.volumes.size());
    auto model_volume_state_lower = [](const ModelVolumeState& m1, const ModelVolumeState& m2) { return m1.geometry_id < m2.geometry_id; };

    m_reload_delayed = !m_canvas->IsShown() && !refresh_immediately && !force_full_scene_refresh;

    PrinterTechnology printer_technology = current_printer_technology();

    // BBS: support wipe tower for multi-plates
    PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
    int n_plates = ppl.get_plate_count();
    std::vector<int> volume_idxs_wipe_tower_old(n_plates, -1);

    // Snapshot each plate's "tower already placed" flag before reload, to detect
    // first-time tower materialization vs. an existing tower whose position stays untouched.
    std::vector<bool> plate_had_wipe_tower(n_plates, false);
    for (int plate_id = 0; plate_id < n_plates; ++plate_id) {
        const PartPlate* plate = ppl.get_plate(plate_id);
        if (plate)
            plate_had_wipe_tower[plate_id] = plate->is_wipe_tower_placed();
    }

    // Release invalidated volumes to conserve GPU memory in case of delayed refresh (see m_reload_delayed).
    // First initialize model_volumes_new_sorted & model_instances_new_sorted.
    for (int object_idx = 0; object_idx < (int)m_model->objects.size(); ++object_idx) {
        const ModelObject* model_object = m_model->objects[object_idx];
        for (int instance_idx = 0; instance_idx < (int)model_object->instances.size(); ++instance_idx) {
            const ModelInstance* model_instance = model_object->instances[instance_idx];
            for (int volume_idx = 0; volume_idx < (int)model_object->volumes.size(); ++volume_idx) {
                const ModelVolume* model_volume = model_object->volumes[volume_idx];
                if (m_canvas_type == ECanvasType::CanvasAssembleView) {
                    if (model_volume->is_model_part())
                        model_volume_state.emplace_back(model_volume, model_instance->id(), GLVolume::CompositeID(object_idx, volume_idx, instance_idx));
                }
                else {
                    model_volume_state.emplace_back(model_volume, model_instance->id(), GLVolume::CompositeID(object_idx, volume_idx, instance_idx));
                }
            }
        }
    }
    if (printer_technology == ptSLA) {
        const SLAPrint* sla_print = this->sla_print();
#ifndef NDEBUG
        // Verify that the SLAPrint object is synchronized with m_model.
        check_model_ids_equal(*m_model, sla_print->model());
#endif /* NDEBUG */
        sla_support_state.reserve(sla_print->objects().size());
        for (const SLAPrintObject* print_object : sla_print->objects()) {
            SLASupportState state;
            for (size_t istep = 0; istep < sla_steps.size(); ++istep) {
                state.step[istep] = print_object->step_state_with_timestamp(sla_steps[istep]);
                if (state.step[istep].state == PrintStateBase::DONE) {
                    if (!print_object->has_mesh(sla_steps[istep]))
                        // Consider the DONE step without a valid mesh as invalid for the purpose
                        // of mesh visualization.
                        state.step[istep].state = PrintStateBase::INVALID;
                    else if (sla_steps[istep] != slaposDrillHoles)
                        for (const ModelInstance* model_instance : print_object->model_object()->instances)
                            // Only the instances, which are currently printable, will have the SLA support structures kept.
                            // The instances outside the print bed will have the GLVolumes of their support structures released.
                            if (model_instance->is_printable())
                                aux_volume_state.emplace_back(state.step[istep].timestamp, model_instance->id());
                }
            }
            sla_support_state.emplace_back(state);
        }
    }
    std::sort(model_volume_state.begin(), model_volume_state.end(), model_volume_state_lower);
    std::sort(aux_volume_state.begin(), aux_volume_state.end(), model_volume_state_lower);

    // BBS: normalize painting data with current filament count
    for (unsigned int obj_idx = 0; obj_idx < (unsigned int)m_model->objects.size(); ++obj_idx) {
        const ModelObject& model_object = *m_model->objects[obj_idx];
        for (int volume_idx = 0; volume_idx < (int)model_object.volumes.size(); ++volume_idx) {
            ModelVolume& model_volume = *model_object.volumes[volume_idx];
            if (!model_volume.is_model_part())
                continue;

            // Use project_config as the source of truth for filament count,
            // because m_config->filament_colour may be truncated by full_config()
            // which only merges filament_presets (physical filaments).
            // project_config includes mixed filament slots.
            unsigned int filaments_count_m_config = (unsigned int)dynamic_cast<const ConfigOptionStrings*>(m_config->option("filament_colour"))->values.size();
            auto* proj_colour_opt = wxGetApp().preset_bundle->project_config.option<ConfigOptionStrings>("filament_colour");
            unsigned int filaments_count = proj_colour_opt
                ? std::max(filaments_count_m_config, (unsigned int)proj_colour_opt->values.size())
                : filaments_count_m_config;
            model_volume.update_extruder_count(filaments_count);
        }
    }

    // Release all ModelVolume based GLVolumes not found in the current Model. Find the GLVolume of a hollowed mesh.
    for (size_t volume_id = 0; volume_id < m_volumes.volumes.size(); ++volume_id) {
        GLVolume* volume = m_volumes.volumes[volume_id];
        ModelVolumeState  key(volume);
        ModelVolumeState* mvs = nullptr;
        if (volume->volume_idx() < 0) {
            auto it = std::lower_bound(aux_volume_state.begin(), aux_volume_state.end(), key, model_volume_state_lower);
            if (it != aux_volume_state.end() && it->geometry_id == key.geometry_id)
                // This can be an SLA support structure that should not be rendered (in case someone used undo
                // to revert to before it was generated). We only reuse the volume if that's not the case.
                if (m_model->objects[volume->composite_id.object_id]->sla_points_status != sla::PointsStatus::NoPoints)
                    mvs = &(*it);
        }
        else {
            auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
            if (it != model_volume_state.end() && it->geometry_id == key.geometry_id)
                mvs = &(*it);
        }
        // Emplace instance ID of the volume. Both the aux volumes and model volumes share the same instance ID.
        // The wipe tower has its own wipe_tower_instance_id().
        if (m_selection.contains_volume(volume_id)) {
            if (m_canvas_type == ECanvasType::CanvasAssembleView) {
                if (!volume->is_modifier)
                    instance_ids_selected.emplace_back(volume->geometry_id.second);
            }
            else {
                instance_ids_selected.emplace_back(volume->geometry_id.second);
            }
        }
        if (mvs == nullptr || force_full_scene_refresh) {
            // This GLVolume will be released.
            if (volume->is_wipe_tower) {
                // There is only one wipe tower.
                //assert(volume_idx_wipe_tower_old == -1);
                int plate_id = volume->composite_id.object_id - 1000;
                if (plate_id < n_plates)
                    volume_idxs_wipe_tower_old[plate_id] = (int)volume_id;
            }
            if (!m_reload_delayed) {
                deleted_volumes.emplace_back(volume, volume_id);
                // BBS
                if (volume->is_wipe_tower)
                    deleted_wipe_towers.emplace_back(volume, volume_id);
                m_volumes.release_volume(volume);
                delete volume;
            }
        }
        else {
            // This GLVolume will be reused.
            volume->set_sla_shift_z(0.0);
            map_glvolume_old_to_new[volume_id] = glvolumes_new.size();
            mvs->volume_idx = glvolumes_new.size();
            glvolumes_new.emplace_back(volume);
            // Update color of the volume based on the current extruder.
            if (mvs->model_volume != nullptr) {
                int extruder_id = mvs->model_volume->extruder_id();
                if (extruder_id != -1)
                    volume->extruder_id = extruder_id;

                volume->is_modifier = !mvs->model_volume->is_model_part();
                volume->set_color(color_from_model_volume(*mvs->model_volume));

                // updates volumes transformations
                if (m_canvas_type != ECanvasType::CanvasAssembleView) {
                    volume->set_instance_transformation(mvs->model_volume->get_object()->instances[mvs->composite_id.instance_id]->get_transformation());
                    volume->set_volume_transformation(mvs->model_volume->get_transformation());
                    // updates volumes convex hull
                    if (mvs->model_volume->is_model_part() && ! volume->convex_hull())
                        // Model volume was likely changed from modifier or support blocker / enforcer to a model part.
                        // Only model parts require convex hulls.
                        volume->set_convex_hull(mvs->model_volume->get_convex_hull_shared_ptr());
                    volume->set_offset_to_assembly(Vec3d(0, 0, 0));
                }
                else {
                    volume->set_instance_transformation(mvs->model_volume->get_object()->instances[mvs->composite_id.instance_id]->get_assemble_transformation());
                    // BBS: assembly view uses the per-volume assemble transformation; falls back
                    // to the regular volume transformation when not initialized.
                    volume->set_volume_transformation(mvs->model_volume->get_assemble_transformation());
                    // updates volumes convex hull
                    if (mvs->model_volume->is_model_part() && ! volume->convex_hull())
                        // Model volume was likely changed from modifier or support blocker / enforcer to a model part.
                        // Only model parts require convex hulls.
                        volume->set_convex_hull(mvs->model_volume->get_convex_hull_shared_ptr());
                    volume->set_offset_to_assembly(mvs->model_volume->get_object()->instances[mvs->composite_id.instance_id]->get_offset_to_assembly());
                }
            }
        }
    }
    sort_remove_duplicates(instance_ids_selected);
    auto deleted_volumes_lower = [](const GLVolumeState &v1, const GLVolumeState &v2) { return v1.composite_id < v2.composite_id; };
    std::sort(deleted_volumes.begin(), deleted_volumes.end(), deleted_volumes_lower);

    //BBS clean hover_volume_idxs
    m_hover_volume_idxs.clear();

    if (m_reload_delayed)
        return;

    // BBS: do not check wipe tower changes
    bool update_object_list = false;
    if (deleted_volumes.size() != deleted_wipe_towers.size())
        update_object_list = true;

    if (m_volumes.volumes != glvolumes_new && !update_object_list) {
        int vol_idx = 0;
        for (; vol_idx < std::min(m_volumes.volumes.size(), glvolumes_new.size()); vol_idx++) {
            if (m_volumes.volumes[vol_idx] != glvolumes_new[vol_idx]) {
                update_object_list = true;
                break;
            }
        }
        for (int temp_idx = vol_idx; temp_idx < m_volumes.volumes.size() && !update_object_list; temp_idx++) {
            // Volumes in m_volumes might not exist anymore, so we cannot
            // directly check if they are is_wipe_towers, for which we do
            // not want to update the object list.  Instead, we do a kind of
            // slow thing of seeing if they were in the deleted list, and if
            // so, if they were a wipe tower.
            bool was_deleted_wipe_tower = false;
            for (int del_idx = 0; del_idx < deleted_wipe_towers.size(); del_idx++) {
                if (deleted_wipe_towers[del_idx].volume_idx == temp_idx) {
                    was_deleted_wipe_tower = true;
                    break;
                }
            }
            if (!was_deleted_wipe_tower) {
                update_object_list = true;
            }
        }
        for (int temp_idx = vol_idx; temp_idx < glvolumes_new.size() && !update_object_list; temp_idx++) {
            if (!glvolumes_new[temp_idx]->is_wipe_tower)
                update_object_list = true;
        }
    }
    m_volumes.volumes = std::move(glvolumes_new);
    bool enable_lod   = GUI::wxGetApp().app_config->get_bool("enable_lod") ;
    for (unsigned int obj_idx = 0; obj_idx < (unsigned int)m_model->objects.size(); ++ obj_idx) {
        const ModelObject &model_object = *m_model->objects[obj_idx];
        for (int volume_idx = 0; volume_idx < (int)model_object.volumes.size(); ++ volume_idx) {
			const ModelVolume &model_volume = *model_object.volumes[volume_idx];
            if (m_canvas_type == ECanvasType::CanvasAssembleView && !model_volume.is_model_part())
                continue;
            for (int instance_idx = 0; instance_idx < (int)model_object.instances.size(); ++ instance_idx) {
				const ModelInstance &model_instance = *model_object.instances[instance_idx];
				ModelVolumeState key(model_volume.id(), model_instance.id());
				auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
				assert(it != model_volume_state.end() && it->geometry_id == key.geometry_id);
                auto update_printable_state = [this, &model_instance, &model_volume](GLVolume &volume) {
                    volume.printable = model_instance.printable && model_volume.printable();
                };
                if (it->new_geometry()) {
                    // New volume.
                    auto it_old_volume = std::lower_bound(deleted_volumes.begin(), deleted_volumes.end(), GLVolumeState(it->composite_id), deleted_volumes_lower);
                    if (it_old_volume != deleted_volumes.end() && it_old_volume->composite_id == it->composite_id)
                        // If a volume changed its ObjectID, but it reuses a GLVolume's CompositeID, maintain its selection.
                        map_glvolume_old_to_new[it_old_volume->volume_idx] = m_volumes.volumes.size();
                    // Note the index of the loaded volume, so that we can reload the main model GLVolume with the hollowed mesh
                    // later in this function.
                    it->volume_idx = m_volumes.volumes.size();
                    if (enable_lod && CpuMemory::cur_free_memory_less_than_specify_size_gb(LOD_FREE_MEMORY_SIZE)) {
                        enable_lod = false;
                    }
#ifdef __APPLE__
                    if (Slic3r::is_mac_version_15()) {
                        enable_lod = false;
                    }
#endif
                    m_volumes.load_object_volume(&model_object, obj_idx, volume_idx, instance_idx, m_color_by, m_initialized, m_canvas_type == ECanvasType::CanvasAssembleView, false, enable_lod);
                    m_volumes.volumes.back()->geometry_id = key.geometry_id;
                    update_printable_state(*m_volumes.volumes.back());
                    update_object_list = true;
                } else {
					// Recycling an old GLVolume.
					GLVolume &existing_volume = *m_volumes.volumes[it->volume_idx];
                    assert(existing_volume.geometry_id == key.geometry_id);
					// Update the Object/Volume/Instance indices into the current Model.
					if (existing_volume.composite_id != it->composite_id) {
						existing_volume.composite_id = it->composite_id;
						update_object_list = true;
					}
                    update_printable_state(existing_volume);
                }
            }
        }
    }
    if (printer_technology == ptSLA) {
        size_t idx = 0;
        const SLAPrint *sla_print = this->sla_print();
		std::vector<double> shift_zs(m_model->objects.size(), 0);
        double relative_correction_z = sla_print->relative_correction().z();
        if (relative_correction_z <= EPSILON)
            relative_correction_z = 1.;
		for (const SLAPrintObject *print_object : sla_print->objects()) {
            SLASupportState   &state        = sla_support_state[idx ++];
            const ModelObject *model_object = print_object->model_object();
            // Find an index of the ModelObject
            int object_idx;
            // There may be new SLA volumes added to the scene for this print_object.
            // Find the object index of this print_object in the Model::objects list.
            auto it = std::find(sla_print->model().objects.begin(), sla_print->model().objects.end(), model_object);
            assert(it != sla_print->model().objects.end());
			object_idx = it - sla_print->model().objects.begin();
			// Cache the Z offset to be applied to all volumes with this object_idx.
			shift_zs[object_idx] = print_object->get_current_elevation() / relative_correction_z;
            // Collect indices of this print_object's instances, for which the SLA support meshes are to be added to the scene.
            // pairs of <instance_idx, print_instance_idx>
			std::vector<std::pair<size_t, size_t>> instances[std::tuple_size<SLASteps>::value];
            for (size_t print_instance_idx = 0; print_instance_idx < print_object->instances().size(); ++ print_instance_idx) {
                const SLAPrintObject::Instance &instance = print_object->instances()[print_instance_idx];
                // Find index of ModelInstance corresponding to this SLAPrintObject::Instance.
				auto it = std::find_if(model_object->instances.begin(), model_object->instances.end(),
                    [&instance](const ModelInstance *mi) { return mi->id() == instance.instance_id; });
                assert(it != model_object->instances.end());
                int instance_idx = it - model_object->instances.begin();
                for (size_t istep = 0; istep < sla_steps.size(); ++ istep)
                    if (sla_steps[istep] == slaposDrillHoles) {
                    	// Hollowing is a special case, where the mesh from the backend is being loaded into the 1st volume of an instance,
                    	// not into its own GLVolume.
                        // There shall always be such a GLVolume allocated.
                        ModelVolumeState key(model_object->volumes.front()->id(), instance.instance_id);
                        auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
                        assert(it != model_volume_state.end() && it->geometry_id == key.geometry_id);
                        assert(!it->new_geometry());
                        GLVolume &volume = *m_volumes.volumes[it->volume_idx];
                        if (! volume.offsets.empty() && state.step[istep].timestamp != volume.offsets.front()) {
                        	// The backend either produced a new hollowed mesh, or it invalidated the one that the front end has seen.
                            volume.indexed_vertex_array->release_geometry();
                        	if (state.step[istep].state == PrintStateBase::DONE) {
                                TriangleMesh mesh = print_object->get_mesh(slaposDrillHoles);
	                            assert(! mesh.empty());
                                mesh.transform(sla_print->sla_trafo(*m_model->objects[volume.object_idx()]).inverse());
#if ENABLE_SMOOTH_NORMALS
                                volume.indexed_vertex_array->load_mesh(mesh, true);
#else
                                volume.indexed_vertex_array->load_mesh(mesh);
#endif // ENABLE_SMOOTH_NORMALS
                            } else {
	                        	// Reload the original volume.
#if ENABLE_SMOOTH_NORMALS
                                volume.indexed_vertex_array->load_mesh(m_model->objects[volume.object_idx()]->volumes[volume.volume_idx()]->mesh(), true);
#else
                                volume.indexed_vertex_array->load_mesh(m_model->objects[volume.object_idx()]->volumes[volume.volume_idx()]->mesh());
#endif // ENABLE_SMOOTH_NORMALS
                            }
                            volume.finalize_geometry(true);
	                    }
                    	//FIXME it is an ugly hack to write the timestamp into the "offsets" field to not have to add another member variable
                    	// to the GLVolume. We should refactor GLVolume significantly, so that the GLVolume will not contain member variables
                    	// of various concenrs (model vs. 3D print path).
                    	volume.offsets = { state.step[istep].timestamp };
                    } else if (state.step[istep].state == PrintStateBase::DONE) {
                        // Check whether there is an existing auxiliary volume to be updated, or a new auxiliary volume to be created.
						ModelVolumeState key(state.step[istep].timestamp, instance.instance_id.id);
						auto it = std::lower_bound(aux_volume_state.begin(), aux_volume_state.end(), key, model_volume_state_lower);
						assert(it != aux_volume_state.end() && it->geometry_id == key.geometry_id);
                    	if (it->new_geometry()) {
                            // This can be an SLA support structure that should not be rendered (in case someone used undo
                            // to revert to before it was generated). If that's the case, we should not generate anything.
                            if (model_object->sla_points_status != sla::PointsStatus::NoPoints)
                                instances[istep].emplace_back(std::pair<size_t, size_t>(instance_idx, print_instance_idx));
                            else
                                shift_zs[object_idx] = 0.;
                        } else {
                            // Recycling an old GLVolume. Update the Object/Instance indices into the current Model.
                            m_volumes.volumes[it->volume_idx]->composite_id = GLVolume::CompositeID(object_idx, m_volumes.volumes[it->volume_idx]->volume_idx(), instance_idx);
                            m_volumes.volumes[it->volume_idx]->set_instance_transformation(model_object->instances[instance_idx]->get_transformation());
                        }
                    }
            }

            for (size_t istep = 0; istep < sla_steps.size(); ++istep)
                if (!instances[istep].empty())
                    m_volumes.load_object_auxiliary(print_object, object_idx, instances[istep], sla_steps[istep], state.step[istep].timestamp, m_initialized);
        }

		// Shift-up all volumes of the object so that it has the right elevation with respect to the print bed
		for (GLVolume* volume : m_volumes.volumes)
			if (volume->object_idx() < (int)m_model->objects.size() && m_model->objects[volume->object_idx()]->instances[volume->instance_idx()]->is_printable())
				volume->set_sla_shift_z(shift_zs[volume->object_idx()]);
    }

    // BBS
    if (printer_technology == ptFFF && m_config->has("filament_colour") && (m_canvas_type != ECanvasType::CanvasAssembleView)) {
        // Should the wipe tower be visualized ?
        unsigned int filaments_count = (unsigned int)dynamic_cast<const ConfigOptionStrings*>(m_config->option("filament_colour"))->values.size();

        bool wt = dynamic_cast<const ConfigOptionBool*>(m_config->option("enable_prime_tower"))->value;
        auto co = dynamic_cast<const ConfigOptionEnum<PrintSequence>*>(m_config->option<ConfigOptionEnum<PrintSequence>>("print_sequence"));

        const DynamicPrintConfig &dconfig           = wxGetApp().preset_bundle->prints.get_edited_preset().config;
        auto timelapse_type = dconfig.option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        bool need_wipe_tower = timelapse_type ? (timelapse_type->value == TimelapseType::tlSmooth) : false;

        if (dconfig.has("enable_wrapping_detection")) {
            need_wipe_tower |= dynamic_cast<const ConfigOptionBool*>(dconfig.option("enable_wrapping_detection"))->value;
        }

        if (wt && (need_wipe_tower || filaments_count > 1) && !wxGetApp().plater()->only_gcode_mode() && !wxGetApp().plater()->is_gcode_3mf()) {
            for (int plate_id = 0; plate_id < n_plates; plate_id++) {
                // If print ByObject and there is only one object in the plate, the wipe tower is allowed to be generated.
                PartPlate* part_plate = ppl.get_plate(plate_id);
                if (part_plate->get_print_seq() == PrintSequence::ByObject ||
                    (part_plate->get_print_seq() == PrintSequence::ByDefault && co != nullptr && co->value == PrintSequence::ByObject)) {
                    if (ppl.get_plate(plate_id)->printable_instance_size() != 1)
                        continue;
                }

                DynamicPrintConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
                float x = dynamic_cast<const ConfigOptionFloats*>(proj_cfg.option("wipe_tower_x"))->get_at(plate_id);
                float y = dynamic_cast<const ConfigOptionFloats*>(proj_cfg.option("wipe_tower_y"))->get_at(plate_id);
                float w = dynamic_cast<const ConfigOptionFloat*>(m_config->option("prime_tower_width"))->value;
                float a = dynamic_cast<const ConfigOptionFloat*>(proj_cfg.option("wipe_tower_rotation_angle"))->value;
                // BBS
                std::vector<double> v = dynamic_cast<const ConfigOptionFloats*>(m_config->option("filament_prime_volume"))->values;
                if (proj_cfg.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value == pvmSaving) {
                    for (auto& val : v)
                        val = 15.f;
                }
                Vec3d plate_origin = ppl.get_plate(plate_id)->get_origin();

                const Print* print = m_process->fff_print();
                const Print* current_print = part_plate->fff_print();
                if (!need_wipe_tower && part_plate->get_extruders(true).size() < 2) continue;
                if (part_plate->get_objects_on_this_plate().empty()) continue;

                // First-time tower materialization on this plate: its position is still a raw
                // machine default, so run avoidance and persist it. Skipped while loading a
                // project since the 3mf's tower config isn't fully restored here yet.
                const bool is_loading_project = wxGetApp().plater()->is_loading_project();
                if (!plate_had_wipe_tower[plate_id] && !is_loading_project) {
                    Vec3d avoided_pos, avoided_size;
                    const DynamicPrintConfig full_cfg_for_avoid = wxGetApp().preset_bundle->full_config();
                    const int nozzle_nums_for_avoid = wxGetApp().preset_bundle->get_printer_extruder_count();
                    part_plate->estimate_wipe_tower_polygon(full_cfg_for_avoid, plate_id, avoided_pos, avoided_size,
                                                             nozzle_nums_for_avoid, 0, false);
                    if (avoided_size(0) > EPSILON && avoided_size(1) > EPSILON) {
                        // Prefer seating the tower next to the parts (optimal position) when enabled;
                        // otherwise fall back to the machine default, avoided via the shared helper.
                        Vec2d optimal_pos;
                        if (wipe_tower_optimal_pos_enabled()) {
                            if (part_plate->compute_optimal_wipe_tower_pos(full_cfg_for_avoid, avoided_size, optimal_pos)) {
                                avoided_pos(0) = optimal_pos.x();
                                avoided_pos(1) = optimal_pos.y();
                            }
                            // Hug failed: keep estimate_wipe_tower_polygon's avoided_pos; do not use machine default.
                        } else {
                            const Vec3d plate_org = part_plate->get_origin();
                            const Vec2d def_local = ppl.get_machine_default_wipe_tower_pos();
                            float px = (float) (def_local.x() + plate_org.x());
                            float py = (float) (def_local.y() + plate_org.y());

                            std::vector<ForbiddenRect2d> forbidden;
                            for (const BoundingBoxf3 &b : part_plate->get_exclude_areas())
                                forbidden.push_back({b.min.x(), b.min.y(), b.max.x(), b.max.y()});
                            if (dynamic_cast<const ConfigOptionBool*>(dconfig.option("enable_wrapping_detection"))->value) {
                                const Pointfs wrap_pts = ppl.get_wrapping_exclude_area();
                                if (!wrap_pts.empty()) {
                                    BoundingBoxf wrap_bb(wrap_pts);
                                    forbidden.push_back({wrap_bb.min.x() + plate_org.x(), wrap_bb.min.y() + plate_org.y(),
                                                          wrap_bb.max.x() + plate_org.x(), wrap_bb.max.y() + plate_org.y()});
                                }
                            }
                            const double fallback_brim = wipe_tower_brim_width(full_cfg_for_avoid, avoided_size(2));
                            wipe_tower_pullback_then_avoid(px, py, Vec2d(avoided_size(0), avoided_size(1)),
                                                            part_plate->get_build_volume(true), fallback_brim,
                                                            wipe_tower_line_width(full_cfg_for_avoid), forbidden);
                            avoided_pos(0) = px - plate_org.x();
                            avoided_pos(1) = py - plate_org.y();
                        }
                        x = (float) avoided_pos(0);
                        y = (float) avoided_pos(1);
                        ConfigOptionFloat wt_x_opt(x), wt_y_opt(y);
                        dynamic_cast<ConfigOptionFloats*>(proj_cfg.option("wipe_tower_x"))->set_at(&wt_x_opt, plate_id, 0);
                        dynamic_cast<ConfigOptionFloats*>(proj_cfg.option("wipe_tower_y"))->set_at(&wt_y_opt, plate_id, 0);
                        part_plate->set_wipe_tower_placed(true);
                    }
                }

                float brim_width = print->wipe_tower_data(filaments_count).brim_width;
                const DynamicPrintConfig &full_cfg    = wxGetApp().preset_bundle->full_config();
                double wipe_vol = get_max_element(v);
                int nozzle_nums = wxGetApp().preset_bundle->get_printer_extruder_count();
                Vec3d wipe_tower_size = ppl.get_plate(plate_id)->estimate_wipe_tower_size(full_cfg, w, wipe_vol, nozzle_nums, 0, false, dynamic_cast<const ConfigOptionBool*>(dconfig.option("enable_wrapping_detection"))->value);

                {
                    // Re-run the forbidden-region safety net when its inputs (estimated tower size,
                    // wrapping detection, usable bed area) change since the last reload, so a
                    // user-dragged tower keeps its position. Wrapping is compared too because a
                    // preset switch may reload once before the user's cached process edits are
                    // re-applied. Skipped while loading a project; the baseline stays unset so the
                    // first post-load reload only records it and the 3mf position is kept.
                    const bool  tower_sliced = current_print->is_step_done(psWipeTower)
                                            && current_print->wipe_tower_data().wipe_tower_mesh_data.has_value();
                    const WipeTowerReloadBaseline &last = part_plate->get_wipe_tower_baseline();
                    const bool  wrapping_now = full_cfg.opt_bool("enable_wrapping_detection");
                    // Height matters only through the footprint; a height-only change must not pull the tower back.
                    const double size_change = (wipe_tower_size - last.est_size).head<2>().norm();
                    // Plate-local, so re-laying out plates (e.g. adding one) does not count as a bed change.
                    BoundingBoxf3 build_volume = part_plate->get_build_volume(true);
                    build_volume.translate(-plate_origin);
                    const double bv_change = (build_volume.min - last.build_volume.min).head<2>().norm()
                                           + (build_volume.max - last.build_volume.max).head<2>().norm();
                    const bool  inputs_changed = !last.est_size.isZero()
                        && (size_change > 1e-3
                            || bv_change > 1e-3
                            || wrapping_now != last.wrapping);
                    // Zero size must not clear the baseline; it would delay the next change
                    // detection by one reload cycle.
                    if (!is_loading_project && !wipe_tower_size.isZero(EPSILON))
                        part_plate->set_wipe_tower_baseline({wipe_tower_size, wrapping_now, build_volume});
                    if (inputs_changed && !is_loading_project) {
                        ConfigOptionFloats *wtx = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_x");
                        ConfigOptionFloats *wty = proj_cfg.opt<ConfigOptionFloats>("wipe_tower_y");
                        if (wtx && wty) {
                            ensure_wipe_tower_clears_forbidden_regions(*part_plate, plate_id, wxGetApp().plater()->model(), ppl, *wtx, *wty, full_cfg, &wipe_tower_size);
                            // ensure may have rewritten the config; refresh the locals used for rendering below.
                            x = wtx->get_at(plate_id);
                            y = wty->get_at(plate_id);
                        }
                    }

                    if (!tower_sliced) {
                        // update for wipe tower position
                        {
                            int volume_idx_wipe_tower_new = m_volumes.load_wipe_tower_preview(1000 + plate_id, x + plate_origin(0), y + plate_origin(1),
                                                                                              (float) wipe_tower_size(0), (float) wipe_tower_size(1), (float) wipe_tower_size(2),
                                                                                              a,
                                                                                              /*!print->is_step_done(psWipeTower)*/ true, brim_width, m_initialized);
                            int volume_idx_wipe_tower_old = volume_idxs_wipe_tower_old[plate_id];
                            if (volume_idx_wipe_tower_old != -1) map_glvolume_old_to_new[volume_idx_wipe_tower_old] = volume_idx_wipe_tower_new;
                        }
                    } else {
                        int volume_idx_wipe_tower_new = m_volumes.load_real_wipe_tower_preview(1000 + plate_id, x + plate_origin(0), y + plate_origin(1),
                                                                                               current_print->wipe_tower_data().wipe_tower_mesh_data->real_wipe_tower_mesh,
                                                                                               current_print->wipe_tower_data().wipe_tower_mesh_data->real_brim_mesh,
                                                                                            true,a,/*!print->is_step_done(psWipeTower)*/ true, m_initialized);
                        int volume_idx_wipe_tower_old = volume_idxs_wipe_tower_old[plate_id];
                        if (volume_idx_wipe_tower_old != -1) map_glvolume_old_to_new[volume_idx_wipe_tower_old] = volume_idx_wipe_tower_new;
                    }
                }
            }
        }
    }

    update_volumes_colors_by_extruder();
    if (m_selection.is_enabled()) {
        // Update selection indices based on the old/new GLVolumeCollection.
        if (m_selection.get_mode() == Selection::Instance)
            m_selection.instances_changed(instance_ids_selected);
        else
            m_selection.volumes_changed(map_glvolume_old_to_new);
    }
    if (m_gizmos.is_enabled()) {
        m_gizmos.update_data();
        m_gizmos.update_assemble_view_data();
        m_gizmos.refresh_on_off_state();
    }

    // Update the toolbar
    //BBS: notify the PartPlateList to reload all objects
    if (update_object_list)
    {
        post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
    }

    //BBS:exclude the assmble view
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        _update_slice_error_status();
        // covers wipe tower changes with no instance add/remove
        if (wxGetApp().is_editor())
            wxGetApp().plater()->on_plate_layout_changed();
        // checks for geometry outside the print volume to render it accordingly
        if (!m_volumes.empty()) {
            ModelInstanceEPrintVolumeState state;
            ObjectFilamentResults object_results;
            const bool contained_min_one = m_volumes.check_outside_state(m_bed.build_volume(), &state, &object_results, *m_model);
            const bool partlyOut = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Partly_Outside);
            const bool fullyOut = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Fully_Outside);
           // const bool objectLimited = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Limited);

            PartPlate *cur_plate  = wxGetApp().plater()->get_partplate_list().get_curr_plate();
            bool show_read_wipe_tower = cur_plate->fff_print()->is_step_done(psWipeTower);
            bool       wipe_tower_outside   = m_volumes.check_wipe_tower_outside_state(m_bed.build_volume(), wxGetApp().plater()->get_partplate_list().get_curr_plate_index());
            bool show_wipe_tower_outside_error = show_read_wipe_tower ? !wipe_tower_outside : false;
            _set_warning_notification(EWarning::PrimeTowerOutside, show_wipe_tower_outside_error);

            auto clash_flag = construct_error_string(object_results, get_object_clashed_text());
            auto unprintable_flag= construct_extruder_unprintable_error(object_results, get_left_extruder_unprintable_text(), get_right_extruder_unprintable_text());

            bool is_flushing_volume_valid = is_flushing_matrix_error();
            _set_warning_notification(EWarning::FlushingVolumeZero, is_flushing_volume_valid);
            _set_warning_notification(EWarning::ObjectClashed, clash_flag);
            _set_warning_notification(EWarning::LeftExtruderPrintableError, unprintable_flag.first);
            _set_warning_notification(EWarning::RightExtruderPrintableError, unprintable_flag.second);
            //_set_warning_notification(EWarning::ObjectLimited, objectLimited);
            //BBS: turn off the warning when fully outside
            //_set_warning_notification(EWarning::ObjectOutside, fullyOut);
            //if (printer_technology != ptSLA || !contained_min_one)
            //    _set_warning_notification(EWarning::SlaSupportsOutside, false);

            auto full_config_temp = wxGetApp().preset_bundle->full_config();
            bool tpu_valid = cur_plate->check_tpu_printable_status(full_config_temp, wxGetApp().preset_bundle->get_used_tpu_filaments(cur_plate->get_extruders(true)));
            _set_warning_notification(EWarning::TPUPrintableError, !tpu_valid);

            // Still computed: it suppresses the generic printable-filament error below, which would
             // otherwise report the same rack in less useful terms. The notification it used to raise
             // is gone -- the flagged-slot card for "no nozzle of that kind in the nozzle settings"
             // says the same thing, names the slots it affects, and links to the same dialog.
            bool tpu285_missing = cur_plate->check_missing_tpu285_nozzle(full_config_temp);

            bool filament_printable = cur_plate->check_filament_printable(full_config_temp, filament_printable_error_msg);
            // Held until the post-load printer sync is done, which re-runs this on the synced nozzles.
            if (!wxGetApp().plater()->is_syncing_printer_after_load())
                _set_warning_notification(EWarning::FilamentPrintableError, !filament_printable && !tpu285_missing);

            bool mix_pla_and_petg = cur_plate->check_mixture_of_pla_and_petg(full_config_temp);
            _set_warning_notification(EWarning::MixUsePLAAndPETG, !mix_pla_and_petg);

            _update_brittle_filament_warning(cur_plate, full_config_temp);

            bool multi_filament_with_wipe_tower = cur_plate->check_multi_filament_without_prime_tower(full_config_temp);
            _set_warning_notification(EWarning::MultiFilaNoWipeTower, !multi_filament_with_wipe_tower);

            bool filament_nozzle_compatible = cur_plate->check_compatible_of_nozzle_and_filament(full_config_temp, wxGetApp().preset_bundle->filament_presets, get_nozzle_filament_incompatible_text());
            _set_warning_notification(EWarning::NozzleFilamentIncompatible, !filament_nozzle_compatible);

            bool filament_mixture_compatible = cur_plate->check_mixture_filament_compatible(full_config_temp, get_filament_mixture_warning_text());
            _set_warning_notification(EWarning::MixtureFilamentIncompatible, !filament_mixture_compatible);

            bool model_fits = contained_min_one && !m_model->objects.empty() && !partlyOut && object_results.filaments.empty() && tpu_valid && filament_printable && !tpu285_missing;
            post_event(Event<bool>(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, model_fits));
            ppl.get_curr_plate()->update_slice_ready_status(model_fits);

            bool filament_flow_compatible = cur_plate->check_flow_compatible_of_nozzle_and_filament(full_config_temp, wxGetApp().preset_bundle->filament_presets, get_filament_flow_warning_text());
            _set_warning_notification(EWarning::FilamentNozzleFlowIncompatible, !filament_flow_compatible && filament_printable && !tpu285_missing);

            bool tpu_nozzle_has_multi_filaments = cur_plate->check_tpu_nozzle_has_multiple_filaments(full_config_temp, get_tpu_nozzle_multi_filaments_warning_text());
            _set_warning_notification(EWarning::TpuNozzleMultipleFilaments, tpu_nozzle_has_multi_filaments);

            bool high_temp_need_wrapping = cur_plate->check_high_temp_need_wrapping_detection(full_config_temp, get_high_temp_wrapping_warning_text());
            _set_warning_notification(EWarning::HighTempNeedWrappingDetection, high_temp_need_wrapping);

            bool single_extruder_mixed_risk = cur_plate->check_single_extruder_mixed_filament_risk(full_config_temp, get_single_extruder_mixed_filament_warning_text());
            _set_warning_notification(EWarning::SingleExtruderMixedFilament, single_extruder_mixed_risk);

            update_all_objects_unprintable_warning();
        }
        else {
            _set_warning_notification(EWarning::ObjectOutside, false);
            _set_warning_notification(EWarning::FlushingVolumeZero, false);
            _set_warning_notification(EWarning::ObjectClashed, false);
            _set_warning_notification(EWarning::LeftExtruderPrintableError, false);
            _set_warning_notification(EWarning::RightExtruderPrintableError, false);
            //_set_warning_notification(EWarning::ObjectLimited, false);
            //_set_warning_notification(EWarning::SlaSupportsOutside, false);
           _set_warning_notification(EWarning::TPUPrintableError, false);
           _set_warning_notification(EWarning::FilamentPrintableError, false);
           _set_warning_notification(EWarning::MixUsePLAAndPETG, false);
           _set_warning_notification(EWarning::BrittleFilament, false);
           _set_warning_notification(EWarning::MultiFilaNoWipeTower, false);
           _set_warning_notification(EWarning::PrimeTowerOutside, false);
           _set_warning_notification(EWarning::MultiExtruderPrintableError,false);
           _set_warning_notification(EWarning::MultiExtruderHeightOutside,false);
           _set_warning_notification(EWarning::NozzleFilamentIncompatible,false);
           _set_warning_notification(EWarning::MixtureFilamentIncompatible,false);
           _set_warning_notification(EWarning::TpuNozzleMultipleFilaments, false);
           _set_warning_notification(EWarning::HighTempNeedWrappingDetection, false);
           _set_warning_notification(EWarning::SingleExtruderMixedFilament, false);
           _set_warning_notification(EWarning::AllObjectsUnprintable, false);

           post_event(Event<bool>(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, false));
        }
    }


    refresh_camera_scene_box();

    if (m_gizmos.is_enabled() && m_selection.is_empty()) {
        // If no object is selected, deactivate the active gizmo, if any
        // Otherwise it may be shown after cleaning the scene (if it was active while the objects were deleted)
        m_gizmos.reset_all_states();
        // BBS
#if 0
        // If no object is selected, reset the objects manipulator on the sidebar
        // to force a reset of its cache
        auto manip = wxGetApp().obj_manipul();
        if (manip != nullptr)
            manip->set_dirty();
#endif
    }

    wxGetApp().plater()->get_partplate_list().reset_thumbnail_assembly_view_data();//reload scene

    // Re-apply the assembly view's keyframe display mode after every full
    if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps)
        m_assembly_steps->apply_keyframe_display_mode();

    // and force this canvas to be redrawn.
    m_dirty = true;
}

static void reserve_new_volume_finalize_old_volume(GLVolume& vol_new, GLVolume& vol_old, bool gl_initialized, size_t prealloc_size = VERTEX_BUFFER_RESERVE_SIZE)
{
	// Assign the large pre-allocated buffers to the new GLVolume.
	*(vol_new.indexed_vertex_array) = std::move(*(vol_old.indexed_vertex_array));
	// Copy the content back to the old GLVolume.
	*(vol_old.indexed_vertex_array) = *(vol_new.indexed_vertex_array);
	// Clear the buffers, but keep them pre-allocated.
	vol_new.indexed_vertex_array->clear();
	// Just make sure that clear did not clear the reserved memory.
	// Reserving number of vertices (3x position + 3x color)
	vol_new.indexed_vertex_array->reserve(prealloc_size / 6);
	// Finalize the old geometry, possibly move data to the graphics card.
	vol_old.finalize_geometry(gl_initialized);
}

//BBS: always load shell at preview
void GLCanvas3D::load_shells(const Print& print, bool force_previewing)
{
    if (m_initialized) {
        auto& t_gcode_viewer = get_gcode_viewer();
        t_gcode_viewer.set_show_horizontal_slider(false);
        t_gcode_viewer.load_shells(print, m_initialized, force_previewing);
        t_gcode_viewer.update_shells_color_by_extruder(m_config);
    }
}

void GLCanvas3D::reset_shells()
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.reset_shell();
}

void GLCanvas3D::set_shells_on_previewing(bool is_preview)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.set_shells_on_preview(is_preview);
}

//BBS: add only gcode mode
void GLCanvas3D::load_gcode_preview(const GCodeProcessorResult& gcode_result, const std::vector<std::string>& str_tool_colors, bool only_gcode)
{
    PartPlateList& partplate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate* plate = partplate_list.get_curr_plate();
    const std::vector<BoundingBoxf3>& exclude_bounding_box = plate->get_exclude_areas();

    //BBS: init is called in GLCanvas3D.render()
    //when load gcode directly, it is too late
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.init(wxGetApp().get_mode(), wxGetApp().preset_bundle);
    t_gcode_viewer.load(gcode_result, *this->fff_print(), wxGetApp().plater()->build_volume(), exclude_bounding_box,
        m_initialized, wxGetApp().get_mode(), only_gcode);

    if (wxGetApp().is_editor()) {
        plate->update_toolpath_heat_soak_level(gcode_result);
        //BBS: always load shell at preview, do this in load_shells
        _update_slice_error_status();
        wxGetApp().plater()->on_plate_layout_changed();
    }

    t_gcode_viewer.refresh(gcode_result, str_tool_colors);
    t_gcode_viewer.refresh_render_paths();
    set_as_dirty();
    request_extra_frame();
}

void GLCanvas3D::refresh_gcode_preview_render_paths()
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.refresh_render_paths();
    set_as_dirty();
    request_extra_frame();
}

void GLCanvas3D::load_sla_preview()
{
    const SLAPrint* print = sla_print();
    if (m_canvas != nullptr && print != nullptr) {
        _set_current(true);
	    // Release OpenGL data before generating new data.
	    reset_volumes();
        _load_sla_shells();
        _update_sla_shells_outside_state();
        _set_warning_notification_if_needed(EWarning::SlaSupportsOutside);
    }
}

/*void GLCanvas3D::load_preview(const std::vector<std::string>& str_tool_colors, const std::vector<CustomGCode::Item>& color_print_values)
{
    const Print *print = this->fff_print();
    if (print == nullptr)
        return;

    _set_current();

    // Release OpenGL data before generating new data.
    this->reset_volumes();

    const BuildVolume &build_volume = m_bed.build_volume();
    _load_print_toolpaths(build_volume);
    _load_wipe_tower_toolpaths(build_volume, str_tool_colors);
    for (const PrintObject* object : print->objects())
        _load_print_object_toolpaths(*object, build_volume, str_tool_colors, color_print_values);

    _set_warning_notification_if_needed(EWarning::ToolpathOutside);
}*/

void GLCanvas3D::bind_event_handlers()
{
    if (m_canvas != nullptr) {
        m_canvas->Bind(wxEVT_SIZE, &GLCanvas3D::on_size, this);
        m_canvas->Bind(wxEVT_IDLE, &GLCanvas3D::on_idle, this);
        m_canvas->Bind(wxEVT_CHAR, &GLCanvas3D::on_char, this);
        m_canvas->Bind(wxEVT_KEY_DOWN, &GLCanvas3D::on_key, this);
        m_canvas->Bind(wxEVT_KEY_UP, &GLCanvas3D::on_key, this);
        m_canvas->Bind(wxEVT_MOUSEWHEEL, &GLCanvas3D::on_mouse_wheel, this);
        m_canvas->Bind(wxEVT_TIMER, &GLCanvas3D::on_timer, this);
        m_canvas->Bind(EVT_GLCANVAS_RENDER_TIMER, &GLCanvas3D::on_render_timer, this);
        m_toolbar_highlighter.set_timer_owner(m_canvas, 0);
        m_canvas->Bind(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, [this](wxTimerEvent&) { m_toolbar_highlighter.blink(); });
        m_gizmo_highlighter.set_timer_owner(m_canvas, 0);
        m_canvas->Bind(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, [this](wxTimerEvent&) { m_gizmo_highlighter.blink(); });
        m_canvas->Bind(wxEVT_LEFT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MOTION, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_ENTER_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEAVE_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_PAINT, &GLCanvas3D::on_paint, this);
        m_canvas->Bind(wxEVT_SET_FOCUS, &GLCanvas3D::on_set_focus, this);
        m_canvas->Bind(wxEVT_KILL_FOCUS, &GLCanvas3D::on_kill_focus, this);
        m_event_handlers_bound = true;

        m_canvas->Bind(wxEVT_GESTURE_PAN, &GLCanvas3D::on_gesture, this);
        m_canvas->Bind(wxEVT_GESTURE_ZOOM, &GLCanvas3D::on_gesture, this);
        m_canvas->Bind(wxEVT_GESTURE_ROTATE, &GLCanvas3D::on_gesture, this);
        m_canvas->EnableTouchEvents(wxTOUCH_ZOOM_GESTURE | wxTOUCH_ROTATE_GESTURE);
#if __WXOSX__
        initGestures(m_canvas->GetHandle(), m_canvas); // for UIPanGestureRecognizer allowedScrollTypesMask
#endif
    }
}

void GLCanvas3D::unbind_event_handlers()
{
    if (m_canvas != nullptr && m_event_handlers_bound) {
        m_canvas->Unbind(wxEVT_SIZE, &GLCanvas3D::on_size, this);
        m_canvas->Unbind(wxEVT_IDLE, &GLCanvas3D::on_idle, this);
        m_canvas->Unbind(wxEVT_CHAR, &GLCanvas3D::on_char, this);
        m_canvas->Unbind(wxEVT_KEY_DOWN, &GLCanvas3D::on_key, this);
        m_canvas->Unbind(wxEVT_KEY_UP, &GLCanvas3D::on_key, this);
        m_canvas->Unbind(wxEVT_MOUSEWHEEL, &GLCanvas3D::on_mouse_wheel, this);
        m_canvas->Unbind(wxEVT_TIMER, &GLCanvas3D::on_timer, this);
        m_canvas->Unbind(EVT_GLCANVAS_RENDER_TIMER, &GLCanvas3D::on_render_timer, this);
        m_canvas->Unbind(wxEVT_LEFT_DOWN, &GLCanvas3D::on_mouse, this);
		m_canvas->Unbind(wxEVT_LEFT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MOTION, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_ENTER_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_LEAVE_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_LEFT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_PAINT, &GLCanvas3D::on_paint, this);
        m_canvas->Unbind(wxEVT_SET_FOCUS, &GLCanvas3D::on_set_focus, this);
        m_event_handlers_bound = false;

        m_canvas->Unbind(wxEVT_GESTURE_PAN, &GLCanvas3D::on_gesture, this);
        m_canvas->Unbind(wxEVT_GESTURE_ZOOM, &GLCanvas3D::on_gesture, this);
        m_canvas->Unbind(wxEVT_GESTURE_ROTATE, &GLCanvas3D::on_gesture, this);
    }
}

void GLCanvas3D::on_size(wxSizeEvent& evt)
{
    m_dirty = true;
}

bool GLCanvas3D::_do_idle_work()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        m_dirty |= p_main_toolbar->update_items_state();
    }
    // BBS
    //m_dirty |= wxGetApp().plater()->get_view_toolbar().update_items_state();
    m_dirty |= wxGetApp().plater()->sidebar().get_update_3d_state();
    if (wxGetApp().plater()->sidebar().get_update_3d_state()) {
        wxGetApp().plater()->sidebar().cancel_update_3d_state();
    }
    m_dirty |= wxGetApp().plater()->get_collapse_toolbar().update_items_state();
    bool mouse3d_controller_applied = wxGetApp().plater()->get_mouse3d_controller().apply(get_active_camera());
    m_dirty |= mouse3d_controller_applied;
    m_dirty |= wxGetApp().plater()->get_notification_manager()->update_notifications(*this);
    auto gizmo = wxGetApp().plater()->get_view3D_canvas3D()->get_gizmos_manager().get_current();
    if (gizmo != nullptr) m_dirty |= gizmo->update_items_state();
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    // ImGuiWrapper::m_requires_extra_frame may have been set by a render made outside of the OnIdle mechanism
    bool imgui_requires_extra_frame = wxGetApp().imgui()->requires_extra_frame();
    m_dirty |= imgui_requires_extra_frame;
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    if (!m_dirty)
        return false;

#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    // this needs to be done here.
    // during the render launched by the refresh the value may be set again
    wxGetApp().imgui()->reset_requires_extra_frame();
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    _refresh_if_shown_on_screen();

    bool wants_more_frames;
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    wants_more_frames = m_extra_frame_requested || mouse3d_controller_applied || imgui_requires_extra_frame || wxGetApp().imgui()->requires_extra_frame();
    if (!wants_more_frames)
        m_dirty = false;
#else
    wants_more_frames = m_extra_frame_requested || mouse3d_controller_applied;
    m_dirty = wants_more_frames;
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    m_extra_frame_requested = false;
    return wants_more_frames;
}

void GLCanvas3D::on_idle(wxIdleEvent& evt)
{
    if (!m_initialized)
        return;

    // A real wxEVT_IDLE means the CFRunLoop reached its idle phase, so the macOS
    // render-fallback timer (started from input handlers) is not needed and can
    // stand down until idle gets starved again by a busy WKWebView tab.
    m_render_fallback_quiet_ticks = 0;
    if (m_render_fallback_timer.IsRunning())
        m_render_fallback_timer.Stop();

    if (_do_idle_work())
        evt.RequestMore();

    if (m_assembly_steps && m_assembly_steps->has_pending_play_frames()) {
        m_dirty = true;
        evt.RequestMore();
    }
}

void GLCanvas3D::on_char(wxKeyEvent& evt)
{
    if (!m_initialized)
        return;

    // see include/wx/defs.h enum wxKeyCode
    int keyCode = evt.GetKeyCode();
    int ctrlMask = wxMOD_CONTROL;
    int shiftMask = wxMOD_SHIFT;
    int altMask   = wxMOD_ALT;

    auto imgui = wxGetApp().imgui();
    if (imgui->update_key_data(evt)) {
        // Text-label notes use an ImGui InputText that sets WantTextInput, which
        // would otherwise swallow Ctrl+Z/Y here. Forward those shortcuts to the
        // assemble undo stack after leaving caret mode (InputText uses NoUndoRedo).
        if (m_canvas_type == CanvasAssembleView && m_assembly_steps &&
            m_assembly_steps->is_note_text_caret_active() &&
            (evt.GetModifiers() & ctrlMask) != 0) {
            const bool is_z = (keyCode == 'z' || keyCode == 'Z' || keyCode == WXK_CONTROL_Z);
            const bool is_y = (keyCode == 'y' || keyCode == 'Y' || keyCode == WXK_CONTROL_Y);
            if (is_z || is_y) {
                m_assembly_steps->exit_note_edit();
                const bool redo = is_y || ((evt.GetModifiers() & shiftMask) != 0 && is_z);
                post_event(SimpleEvent(redo ? EVT_GLCANVAS_REDO : EVT_GLCANVAS_UNDO));
            }
        }
        render();
        return;
    }

    bool is_in_painting_mode = false;
    GLGizmoPainterBase *current_gizmo_painter = dynamic_cast<GLGizmoPainterBase *>(get_gizmos_manager().get_current());
    if (current_gizmo_painter != nullptr) {
        is_in_painting_mode = true;
    }

    //BBS: add orient deactivate logic
    if (keyCode == WXK_ESCAPE
        && (_deactivate_arrange_menu() || _deactivate_orient_menu() || _deactivate_layersediting_menu()))
        return;

    if (m_gizmos.on_char(evt))
        return;

    if (keyCode == WXK_ESCAPE && m_assembly_steps && m_canvas_type == CanvasAssembleView) {
        m_assembly_steps->on_escape_key();
        return;
    }

    if ((evt.GetModifiers() & ctrlMask) != 0) {
        if ((evt.GetModifiers() & shiftMask) != 0) {
            switch (keyCode) {
            case 'd':
            case 'D':
            case WXK_CONTROL_D: {
                post_event(SimpleEvent(EVT_GLTOOLBAR_DELETE_ALL));
                return;
            }
            case 'z':
            case 'Z':
            case WXK_CONTROL_Z: {
                if (m_canvas_type == CanvasView3D || m_canvas_type == CanvasAssembleView) {
                    post_event(SimpleEvent(EVT_GLCANVAS_REDO));
                }
                return;
            }
            }
        }
        // CTRL is pressed
        switch (keyCode) {
#ifdef __APPLE__
        case 'a':
        case 'A':
#else /* __APPLE__ */
        case WXK_CONTROL_A:
#endif /* __APPLE__ */
            if (!is_in_painting_mode && !m_layers_editing.is_enabled())
                post_event(SimpleEvent(EVT_GLCANVAS_SELECT_ALL));
        break;
#ifdef __APPLE__
        case 'c':
        case 'C':
#else /* __APPLE__ */
        case WXK_CONTROL_C:
#endif /* __APPLE__ */
            if (!is_in_painting_mode)
                post_event(SimpleEvent(EVT_GLTOOLBAR_COPY));
        break;
#ifdef __APPLE__
        case 'm':
        case 'M':
#else  /* __APPLE__ */
        case WXK_CONTROL_M:
#endif /* __APPLE__ */
        {
#ifdef _WIN32
            if (wxGetApp().app_config->get("use_legacy_3DConnexion") == "true") {
#endif //_WIN32
#ifdef __APPLE__
                // On OSX use Cmd+Shift+M to "Show/Hide 3Dconnexion devices settings dialog"
                if ((evt.GetModifiers() & shiftMask) != 0) {
#endif // __APPLE__
                    Mouse3DController &controller = wxGetApp().plater()->get_mouse3d_controller();
                    controller.show_settings_dialog(!controller.is_settings_dialog_shown());
                    m_dirty = true;
#ifdef __APPLE__
                } else
                    // and Cmd+M to minimize application
                    wxGetApp().mainframe->Iconize();
#endif // __APPLE__
#ifdef _WIN32
            }
#endif //_WIN32
            break;
        }
#ifdef __APPLE__
        case 'v':
        case 'V':
#else /* __APPLE__ */
        case WXK_CONTROL_V:
#endif /* __APPLE__ */
            if (!is_in_painting_mode)
                post_event(SimpleEvent(EVT_GLTOOLBAR_PASTE));
        break;

#ifdef __APPLE__
        case 'x':
        case 'X':
#else /* __APPLE__ */
        case WXK_CONTROL_X:
#endif /* __APPLE__ */
            if (!is_in_painting_mode)
                post_event(SimpleEvent(EVT_GLTOOLBAR_CUT));
        break;

#ifdef __APPLE__
        case 'f':
        case 'F':
#else /* __APPLE__ */
        case WXK_CONTROL_F:
#endif /* __APPLE__ */
            break;

#ifdef __APPLE__
        case 'l':
        case 'L':
#else  /* __APPLE__ */
        case WXK_CONTROL_L:
#endif /* __APPLE__ */
        {
            show_overhang(!is_overhang_shown());
            m_dirty = true;
            break;
        }

#ifdef __APPLE__
        case 'y':
        case 'Y':
#else /* __APPLE__ */
        case WXK_CONTROL_Y:
#endif /* __APPLE__ */
            if (m_canvas_type == CanvasView3D || m_canvas_type == CanvasAssembleView) {
                post_event(SimpleEvent(EVT_GLCANVAS_REDO));
            }
        break;
#ifdef __APPLE__
        case 'z':
        case 'Z':
#else /* __APPLE__ */
        case WXK_CONTROL_Z:
#endif /* __APPLE__ */
            // only support redu/undo in CanvasView3D
            if (m_canvas_type == CanvasView3D || m_canvas_type == CanvasAssembleView) {
                post_event(SimpleEvent(EVT_GLCANVAS_UNDO));
            }
        break;

        // BBS
#ifdef __APPLE__
        case 'E':
        case 'e':
#else /* __APPLE__ */
        case WXK_CONTROL_E:
#endif /* __APPLE__ */
        {
            m_labels.show_layer_labels(!m_labels.are_layer_labels_shown());
            m_dirty = true;
            break;
        }
#ifdef __APPLE__
        case 'W':
        case 'w':
#else  /* __APPLE__ */
        case WXK_CONTROL_W:
#endif /* __APPLE__ */
        {
            wxGetApp().plater()->reset_window_layout();
            break;
        }
        case '0': {
            select_view("plate");
            zoom_to_bed();
            break; }
        case '1': { select_view("top"); break; }
        case '2': { select_view("bottom"); break; }
        case '3': { select_view("front"); break; }
        case '4': { select_view("rear"); break; }
        case '5': { select_view("left"); break; }
        case '6': { select_view("right"); break; }
        case '7': { select_view("iso");break; }
#ifdef __APPLE__
        case 'k':
        case 'K':
#else /* __APPLE__ */
        case WXK_CONTROL_K:
#endif /* __APPLE__ */
            post_event(SimpleEvent(EVT_GLTOOLBAR_CLONE));
            break;
        default:            evt.Skip();
        }
    } else {
        auto obj_list = wxGetApp().obj_list();
        switch (keyCode)
        {
        //case WXK_BACK:
        case WXK_DELETE: { post_event(SimpleEvent(EVT_GLTOOLBAR_DELETE)); break; }
        // BBS
#ifdef __APPLE__
        case WXK_BACK: { post_event(SimpleEvent(EVT_GLTOOLBAR_DELETE)); break; }
#endif
        case WXK_ESCAPE: { deselect_all(); break; }
        //case WXK_F5: {
        //    if ((wxGetApp().is_editor() && !wxGetApp().plater()->model().objects.empty()) ||
        //        (wxGetApp().is_gcode_viewer() && !wxGetApp().plater()->get_last_loaded_gcode().empty()))
        //        post_event(SimpleEvent(EVT_GLCANVAS_RELOAD_FROM_DISK));
        //    break;
        //}

        // BBS: use keypad to change extruder
        case '0'://Color logic for material 10
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': {
            int digit = keyCode - '0';
            const bool starting_new_sequence = (m_color_input_value < 0 || !m_timer_set_color.IsRunning());
            if (starting_new_sequence && digit == 0) {
                // Map single zero key to filament #10 immediately
                if (m_timer_set_color.IsRunning())
                    m_timer_set_color.Stop();
                if (m_gizmos.get_current_type() != GLGizmosManager::MmuSegmentation) {
                    // Assembly view owns an independent model; route the shortcut there.
                    if (m_canvas_type == ECanvasType::CanvasAssembleView)
                        wxGetApp().plater()->change_extruder_for_assemble_selection(10);
                    else if (obj_list != nullptr)
                        obj_list->set_extruder_for_selected_items(10);
                }
                m_color_input_value = -1;
                break;
            }
            else if (starting_new_sequence) {
                m_color_input_value = digit;
            } else {
                m_color_input_value = m_color_input_value * 10 + digit;
            }
            if (m_timer_set_color.IsRunning()) m_timer_set_color.Stop();
            m_timer_set_color.StartOnce(500);
            break;
        }

        //case '+': {
        //    if (dynamic_cast<Preview*>(m_canvas->GetParent()) != nullptr)
        //        post_event(wxKeyEvent(EVT_GLCANVAS_EDIT_COLOR_CHANGE, evt));
        //    else
        //        post_event(Event<int>(EVT_GLCANVAS_INCREASE_INSTANCES, +1));
        //    break;
        //}
        //case '-': {
        //    if (dynamic_cast<Preview*>(m_canvas->GetParent()) != nullptr)
        //        post_event(wxKeyEvent(EVT_GLCANVAS_EDIT_COLOR_CHANGE, evt));
        //    else
        //        post_event(Event<int>(EVT_GLCANVAS_INCREASE_INSTANCES, -1));
        //    break;
        //}
        case '?': { post_event(SimpleEvent(EVT_GLCANVAS_QUESTION_MARK)); break; }
        case 'A':
        case 'a':
            {
                if ((evt.GetModifiers() & shiftMask) != 0)
                    post_event(SimpleEvent(EVT_GLCANVAS_ARRANGE_PARTPLATE));
                else if ((evt.GetModifiers() & altMask) != 0)
                    post_event(SimpleEvent(EVT_GLCANVAS_ARRANGE_OUTPLATE));
                else
                    post_event(SimpleEvent(EVT_GLCANVAS_ARRANGE));
                break;
            }
        case 'r':
        case 'R':
            {
                if ((evt.GetModifiers() & shiftMask) != 0)
                    post_event(SimpleEvent(EVT_GLCANVAS_ORIENT_PARTPLATE));
                else
                    post_event(SimpleEvent(EVT_GLCANVAS_ORIENT));
                break;
            }
        case 'e':
        case 'E':
            {
                if ((evt.GetModifiers() & shiftMask) != 0) {
                    m_labels.show_object_labels(!m_labels.are_object_labels_shown());
                    m_dirty = true;
                }
                break;
            }
#if !BBL_RELEASE_TO_PUBLIC
        case 'C':
        case 'c': {
            auto& t_gcode_viewer = get_gcode_viewer();
            t_gcode_viewer.toggle_gcode_window_visibility();
            m_dirty = true;
            request_extra_frame();
            break;
        }
#endif
        //case 'G':
        //case 'g': {
        //    if ((evt.GetModifiers() & shiftMask) != 0) {
        //        if (dynamic_cast<Preview*>(m_canvas->GetParent()) != nullptr)
        //            post_event(wxKeyEvent(EVT_GLCANVAS_JUMP_TO, evt));
        //    }
        //    break;
        //}
        //case 'I':
        //case 'i': { _update_camera_zoom(1.0); break; }

        //case 'L':
        //case 'l': {
            //if (!m_main_toolbar.is_enabled()) {
            //    m_gcode_viewer.enable_legend(!m_gcode_viewer.is_legend_enabled());
            //    m_dirty = true;
            //    wxGetApp().plater()->update_preview_bottom_toolbar();
            //}
            //break;
        //}
        //case 'O':
        //case 'o': { _update_camera_zoom(-1.0); break; }
#if ENABLE_RENDER_PICKING_PASS
        case 'T':
        case 't': {
            m_show_picking_texture = !m_show_picking_texture;
            m_dirty = true;
            break;
        }
#endif // ENABLE_RENDER_PICKING_PASS
        default:  { evt.Skip(); break; }
        }
    }
}

class TranslationProcessor
{
    using UpAction = std::function<void(void)>;
    using DownAction = std::function<void(const Vec3d&, bool, bool)>;

    UpAction m_up_action{ nullptr };
    DownAction m_down_action{ nullptr };

    bool m_running{ false };
    Vec3d m_direction{ Vec3d::UnitX() };

public:
    TranslationProcessor(UpAction up_action, DownAction down_action)
        : m_up_action(up_action), m_down_action(down_action)
    {
    }

    void process(wxKeyEvent& evt)
    {
        const int keyCode = evt.GetKeyCode();
        wxEventType type = evt.GetEventType();
        if (type == wxEVT_KEY_UP) {
            switch (keyCode)
            {
            case WXK_NUMPAD_LEFT:  case WXK_LEFT:
            case WXK_NUMPAD_RIGHT: case WXK_RIGHT:
            case WXK_NUMPAD_UP:    case WXK_UP:
            case WXK_NUMPAD_DOWN:  case WXK_DOWN:
            {
                m_running = false;
                m_up_action();
                break;
            }
            default: { break; }
            }
        }
        else if (type == wxEVT_KEY_DOWN) {
            bool apply = false;

            switch (keyCode)
            {
            case WXK_SHIFT:
            {
                if (m_running)
                    apply = true;

                break;
            }
            case WXK_NUMPAD_LEFT:
            case WXK_LEFT:
            {
                m_direction = -Vec3d::UnitX();
                apply = true;
                break;
            }
            case WXK_NUMPAD_RIGHT:
            case WXK_RIGHT:
            {
                m_direction = Vec3d::UnitX();
                apply = true;
                break;
            }
            case WXK_NUMPAD_UP:
            case WXK_UP:
            {
                m_direction = Vec3d::UnitY();
                apply = true;
                break;
            }
            case WXK_NUMPAD_DOWN:
            case WXK_DOWN:
            {
                m_direction = -Vec3d::UnitY();
                apply = true;
                break;
            }
            default: { break; }
            }

            if (apply) {
                m_running = true;
                m_down_action(m_direction, evt.ShiftDown(), evt.CmdDown());
            }
        }
    }
};

void GLCanvas3D::on_key(wxKeyEvent& evt)
{
    static GLCanvas3D const * thiz = nullptr;
    static TranslationProcessor translationProcessor(nullptr, nullptr);
    if (thiz != this) {
        thiz = this;
        translationProcessor = TranslationProcessor(
        [this]() {
            do_move(L("Tool Move"));
            m_gizmos.update_data();

            // BBS
            //wxGetApp().obj_manipul()->set_dirty();
            // Let the plater know that the dragging finished, so a delayed refresh
            // of the scene with the background processing data should be performed.
            post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
            // updates camera target constraints
            refresh_camera_scene_box();
            m_dirty = true;
        },
        [this](const Vec3d& direction, bool slow, bool camera_space) {
            if (m_gizmos.is_ban_move_glvolume()) {
                return;
            }
            m_selection.setup_cache();
            double multiplier = slow ? 1.0 : 10.0;

            Vec3d displacement;
            if (camera_space) {
                Eigen::Matrix<double, 3, 3, Eigen::DontAlign> inv_view_3x3 = get_active_camera().get_view_matrix().inverse().matrix().block(0, 0, 3, 3);
                displacement = multiplier * (inv_view_3x3 * direction);
                displacement.z() = 0.0;
            }
            else
                displacement = multiplier * direction;

            TransformationType trafo_type;
            trafo_type.set_relative();
            m_selection.translate(displacement, trafo_type);
            m_dirty = true;
        }
    );}

    const int keyCode = evt.GetKeyCode();

    auto imgui = wxGetApp().imgui();
    if (imgui->update_key_data(evt)) {
        render();
    }
    else
    {
        if (!m_gizmos.on_key(evt)) {
            if (evt.GetEventType() == wxEVT_KEY_UP) {
                if (evt.ShiftDown() && evt.ControlDown() && keyCode == WXK_SPACE) {
#if !BBL_RELEASE_TO_PUBLIC
                    wxGetApp().plater()->toggle_render_statistic_dialog();
                    m_dirty = true;
#endif
                } else if ((evt.ShiftDown() && evt.ControlDown() && keyCode == WXK_RETURN) ||
                    evt.ShiftDown() && evt.AltDown() && keyCode == WXK_RETURN) {
                    wxGetApp().plater()->toggle_show_wireframe();
                    m_dirty = true;
                } else if ((evt.ShiftDown() && evt.ControlDown() && keyCode == 'T')) {
                    wxGetApp().plater()->toggle_text_cs();
                    m_dirty = true;
                } else if ((evt.ShiftDown() && evt.ControlDown() && keyCode == 'L')) {
                    wxGetApp().plater()->toggle_non_manifold_edges();
                    m_dirty = true;
                }
                else if (m_tab_down && keyCode == WXK_TAB && !evt.HasAnyModifiers()) {
                    // Enable switching between 3D and Preview with Tab
                    // m_canvas->HandleAsNavigationKey(evt);   // XXX: Doesn't work in some cases / on Linux
                    post_event(SimpleEvent(EVT_GLCANVAS_TAB));
                }
                else if (keyCode == WXK_SHIFT) {
                    translationProcessor.process(evt);

                    if (m_picking_enabled && m_rectangle_selection.is_dragging()) {
                        _update_selection_from_hover();
                        m_rectangle_selection.stop_dragging();
                        m_mouse.ignore_left_up = true;
                        m_dirty = true;
                    }
//                    set_cursor(Standard);
                }
                else if (keyCode == WXK_ALT) {
                    if (m_picking_enabled && m_rectangle_selection.is_dragging()) {
                        _update_selection_from_hover();
                        m_rectangle_selection.stop_dragging();
                        m_mouse.ignore_left_up = true;
                        m_dirty = true;
                    }
//                    set_cursor(Standard);
                }
                else if (keyCode == WXK_CONTROL)
                    m_dirty = true;
                else if (m_gizmos.is_enabled() && !m_selection.is_empty() && m_canvas_type != CanvasAssembleView) {
                    translationProcessor.process(evt);

                    switch (keyCode)
                    {
                    case WXK_NUMPAD_PAGEUP:   case WXK_PAGEUP:
                    case WXK_NUMPAD_PAGEDOWN: case WXK_PAGEDOWN:
                    {
                        if (m_gizmos.get_gizmo_active_condition(GLGizmosManager::EType::Rotate)) {
                            do_rotate(L("Tool Rotate"));
                            m_gizmos.update_data();

                            // BBS
                            // wxGetApp().obj_manipul()->set_dirty();
                            // Let the plater know that the dragging finished, so a delayed refresh
                            // of the scene with the background processing data should be performed.
                            post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
                            // updates camera target constraints
                            refresh_camera_scene_box();
                            m_dirty = true;
                        }
                        break;
                    }
                    default: { break; }
                    }
                }

                // BBS: add select view logic
                if (evt.ControlDown()) {
                    switch (keyCode) {
                        case '0':
                        case WXK_NUMPAD0: //0 on numpad
                            { select_view("plate");
                              zoom_to_bed();
                            break;
                        }
                        case '1':
                        case WXK_NUMPAD1: //1 on numpad
                            { select_view("top"); break; }
                        case '2':
                        case WXK_NUMPAD2: //2 on numpad
                            { select_view("bottom"); break; }
                        case '3':
                        case WXK_NUMPAD3: //3 on numpad
                        {
                            select_view("front");
                            m_gizmos.update_paint_base_camera_rotate_rad();
                            break;
                        }
                        case '4':
                        case WXK_NUMPAD4: //4 on numpad
                        {
                            select_view("rear");
                            m_gizmos.update_paint_base_camera_rotate_rad();
                            break;
                        }
                        case '5':
                        case WXK_NUMPAD5: //5 on numpad
                        {
                            select_view("left");
                            m_gizmos.update_paint_base_camera_rotate_rad();
                            break;
                        }
                        case '6':
                        case WXK_NUMPAD6: //6 on numpad
                        {
                            select_view("right");
                            m_gizmos.update_paint_base_camera_rotate_rad();
                            break;
                        }
                        case '7':
                        case WXK_NUMPAD7: //7 on numpad
                        {
                            select_view("iso");
                            m_gizmos.update_paint_base_camera_rotate_rad();
                            break;
                        }
                        default: break;
                    }
                }
            }
            else if (evt.GetEventType() == wxEVT_KEY_DOWN) {
                m_tab_down = keyCode == WXK_TAB && !evt.HasAnyModifiers();
                if (keyCode == WXK_SHIFT) {
                    translationProcessor.process(evt);

                    if (m_picking_enabled && (m_gizmos.get_current_type() != GLGizmosManager::SlaSupports))
                    {
                        m_mouse.ignore_left_up = false;
//                        set_cursor(Cross);
                    }
                }
                else if (keyCode == WXK_ALT) {
                    if (m_picking_enabled && (m_gizmos.get_current_type() != GLGizmosManager::SlaSupports))
                    {
                        m_mouse.ignore_left_up = false;
//                        set_cursor(Cross);
                    }
                }
                else if (keyCode == WXK_CONTROL)
                    m_dirty = true;
                else if (keyCode == WXK_TAB && evt.ShiftDown() && !evt.ControlDown() && !wxGetApp().is_gcode_viewer()) {
                    // Collapse side-panel with Shift+Tab
                    post_event(SimpleEvent(EVT_GLCANVAS_COLLAPSE_SIDEBAR));
                } else if (m_gizmos.is_enabled() && !m_selection.is_empty() && m_canvas_type != CanvasAssembleView) {
                    auto _do_rotate = [this](double angle_z_rad) {
                        if (m_gizmos.is_ban_move_glvolume()) {
                            return;
                        }
                        if (!m_gizmos.get_gizmo_active_condition(GLGizmosManager::EType::Rotate)) {
                            return;
                        }
                        m_selection.setup_cache();
                        m_selection.rotate(Vec3d(0.0, 0.0, angle_z_rad), TransformationType(TransformationType::World_Relative_Joint));
                        m_dirty = true;
//                        wxGetApp().obj_manipul()->set_dirty();
                    };

                    translationProcessor.process(evt);

                    switch (keyCode)
                    {
                    case WXK_NUMPAD_PAGEUP:   case WXK_PAGEUP:   { _do_rotate(0.25 * M_PI); break; }
                    case WXK_NUMPAD_PAGEDOWN: case WXK_PAGEDOWN: { _do_rotate(-0.25 * M_PI); break; }
                    default: { break; }
                    }
                } else if (!m_gizmos.is_enabled()) {
                    // DoubleSlider navigation in Preview
                    if (m_canvas_type == CanvasPreview) {
                        IMSlider *m_layers_slider = get_gcode_viewer().get_layers_slider();
                        IMSlider *m_moves_slider  = get_gcode_viewer().get_moves_slider();
                        if (evt.CmdDown() || evt.ShiftDown()) {
                            if (evt.GetKeyCode() == 'G') {
                                m_layers_slider->show_go_to_layer(true);
                            }
                            IMSlider *m_layers_slider = get_gcode_viewer().get_layers_slider();
                            IMSlider *m_moves_slider  = get_gcode_viewer().get_moves_slider();
                            if (keyCode == WXK_UP || keyCode == WXK_DOWN) {
                                int new_pos;
                                if (m_layers_slider->GetSelection() == ssHigher) {
                                    new_pos = keyCode == WXK_UP ? m_layers_slider->GetHigherValue() + 5 : m_layers_slider->GetHigherValue() - 5;
                                    m_layers_slider->SetHigherValue(new_pos);
                                }
                                else if (m_layers_slider->GetSelection() == ssLower) {
                                    new_pos = keyCode == WXK_UP ? m_layers_slider->GetLowerValue() + 5 : m_layers_slider->GetLowerValue() - 5;
                                    m_layers_slider->SetLowerValue(new_pos);
                                }
                                if (m_layers_slider->is_one_layer()) m_layers_slider->SetLowerValue(m_layers_slider->GetHigherValue());
                                // BBS set as dirty, update in render_gcode()
                                m_layers_slider->set_as_dirty();
                            } else if (keyCode == WXK_LEFT || keyCode == WXK_RIGHT) {
                                const int new_pos = keyCode == WXK_RIGHT ? m_moves_slider->GetHigherValue() + 5 : m_moves_slider->GetHigherValue() - 5;
                                m_moves_slider->SetHigherValue(new_pos);
                                // BBS set as dirty, update in render_gcode()
                                m_moves_slider->set_as_dirty();
                            }
                        }
                        else if (keyCode == WXK_UP || keyCode == WXK_DOWN) {
                            int new_pos;
                            if (m_layers_slider->GetSelection() == ssHigher) {
                                new_pos = keyCode == WXK_UP ? m_layers_slider->GetHigherValue() + 1 : m_layers_slider->GetHigherValue() - 1;
                                m_layers_slider->SetHigherValue(new_pos);
                            }
                            else if (m_layers_slider->GetSelection() == ssLower) {
                                new_pos = keyCode == WXK_UP ? m_layers_slider->GetLowerValue() + 1 : m_layers_slider->GetLowerValue() - 1;
                                m_layers_slider->SetLowerValue(new_pos);
                            }
                            if (m_layers_slider->is_one_layer()) m_layers_slider->SetLowerValue(m_layers_slider->GetHigherValue());
                            // BBS set as dirty, update in render_gcode()
                            m_layers_slider->set_as_dirty();
                        } else if (keyCode == WXK_LEFT || keyCode == WXK_RIGHT) {
                            const int new_pos = keyCode == WXK_RIGHT ? m_moves_slider->GetHigherValue() + 1 : m_moves_slider->GetHigherValue() - 1;
                            m_moves_slider->SetHigherValue(new_pos);
                            // BBS set as dirty, update in render_gcode()
                            m_moves_slider->set_as_dirty();
                        }
                        m_dirty = true;
                    }
                }
            }
        }
        else return;
    }

    if (keyCode != WXK_TAB
        && keyCode != WXK_LEFT
        && keyCode != WXK_UP
        && keyCode != WXK_RIGHT
        && keyCode != WXK_DOWN) {
        evt.Skip();   // Needed to have EVT_CHAR generated as well
    }
}

static void pan_camera(Camera& camera, const Vec2d& delta_pixels)
{
    // get_inv_zoom() is world units per pixel at the orbit target. Using the
    // near plane for this conversion makes the pan slow down as it gets closer.
    camera.translate(camera.get_inv_zoom() *
        (delta_pixels.y() * camera.get_dir_up() - delta_pixels.x() * camera.get_dir_right()));
}

void GLCanvas3D::on_mouse_wheel(wxMouseEvent& evt)
{
#ifdef WIN32
    // Try to filter out spurious mouse wheel events comming from 3D mouse.
    if (wxGetApp().plater()->get_mouse3d_controller().process_mouse_wheel())
        return;
#endif

    if (!m_initialized)
        return;

    // Ignore empty wheel events and scrolling while the middle button is pressed.
    if (evt.MiddleIsDown() || evt.GetWheelRotation() == 0 || evt.GetWheelDelta() == 0)
        return;

#if ENABLE_RETINA_GL
    const float scale = m_retina_helper->get_scale_factor();
    evt.SetX(evt.GetX() * scale);
    evt.SetY(evt.GetY() * scale);
#endif

    if (wxGetApp().imgui()->update_mouse_data(evt)) {
        if (m_canvas_type == CanvasPreview) {
            IMSlider* m_layers_slider = get_gcode_viewer().get_layers_slider();
            IMSlider* m_moves_slider = get_gcode_viewer().get_moves_slider();
            m_layers_slider->on_mouse_wheel(evt);
            m_moves_slider->on_mouse_wheel(evt);
        }
        render();
        m_dirty = true;
        return;
    }

#ifdef __WXMSW__
	// For some reason the Idle event is not being generated after the mouse scroll event in case of scrolling with the two fingers on the touch pad,
	// if the event is not allowed to be passed further.
    // evt.Skip() used to trigger the needed screen refresh, but it does no more. wxWakeUpIdle() seem to work now.
    wxWakeUpIdle();
#endif /* __WXMSW__ */

    // Performs layers editing updates, if enabled
    if (is_layers_editing_enabled()) {
        int object_idx_selected = m_selection.get_object_idx();
        if (object_idx_selected != -1) {
            // A volume is selected. Test, whether hovering over a layer thickness bar.
            if (m_layers_editing.bar_rect_contains(*this, (float)evt.GetX(), (float)evt.GetY())) {
                // Adjust the width of the selection.
                m_layers_editing.band_width = std::max(std::min(m_layers_editing.band_width * (1.0f + 0.1f * (float)evt.GetWheelRotation() / (float)evt.GetWheelDelta()), 10.0f), 1.5f);
                if (m_canvas != nullptr)
                    m_canvas->Refresh();

                return;
            }
        }
    }

    // Inform gizmos about the event so they have the opportunity to react.
    if (m_gizmos.on_mouse_wheel(evt))
        return;

    // Shift + scroll wheel/touchpad: pan the camera instead of zooming.
    // This allows touchpad users to pan vertically/horizontally by holding Shift.
    // Note: Ctrl is not used because Windows touchpad drivers send Ctrl+Wheel for pinch-to-zoom.
#ifdef __WXMSW__
    if (evt.ShiftDown()) {
        const bool is_horizontal = (evt.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL);
        const double pixels = (double)evt.GetWheelRotation() / (double)evt.GetWheelDelta() * 20.0;
        pan_camera(get_active_camera(), is_horizontal ? Vec2d(-pixels, 0.0) : Vec2d(0.0, pixels));
        m_dirty = true;
        return;
    }
#endif // __WXMSW__

    double direction_factor = wxGetApp().app_config->get_bool("reverse_mouse_wheel_zoom") ? -1.0 : 1.0;
    auto delta = direction_factor * (double)evt.GetWheelRotation() / (double)evt.GetWheelDelta();
    _update_camera_zoom(get_active_camera().calc_zoom_from_delta(delta), { evt.GetX(), evt.GetY() }, /*dolly=*/true);
#if defined(__WXOSX__)
    // macOS: keep zoom responsive even if wxEVT_IDLE is starved by a busy
    // WKWebView tab (no-op elsewhere).
    _ensure_render_fallback_running();
#endif
}

void GLCanvas3D::on_timer(wxTimerEvent& evt)
{
    if (m_layers_editing.state == LayersEditing::Editing)
        _perform_layer_editing_action();
}

void GLCanvas3D::on_render_timer(wxTimerEvent& evt)
{
    // no need to wake up idle
    // right after this event, idle event is fired
    // m_dirty = true;
    // wxWakeUpIdle();
}

void GLCanvas3D::_ensure_render_fallback_running()
{
#if defined(__WXOSX__)
    // Root cause (STUDIO-18472): on macOS wxWidgets only emits wxEVT_IDLE from
    // the CFRunLoop's kCFRunLoopBeforeWaiting observer, i.e. only when the run
    // loop is about to sleep. After visiting the Filament Manager tab its
    // WKWebView (a live React app + bridge) keeps signalling the main run loop,
    // so it rarely reaches the "before waiting" phase and wxEVT_IDLE is starved.
    // The lightweight Home web page goes quiet, which is why it never triggers
    // this. Because the slicer drives its canvas render/picking from idle, a
    // starved idle freezes camera moves, drags and gizmo highlighting.
    //
    // A wxTimer is backed by a CFRunLoopTimer, which the run loop services every
    // iteration even while it is too busy to ever go idle. So we drive the same
    // work the idle handler does from this timer whenever the canvas is being
    // interacted with. on_idle() stops the timer as soon as real idle events
    // start flowing again, so there is no extra work on the normal (healthy)
    // path.
    m_render_fallback_quiet_ticks = 0;
    if (!m_render_fallback_timer.IsRunning())
        m_render_fallback_timer.Start(1000 / 60);
#endif
}

void GLCanvas3D::on_render_fallback_timer(wxTimerEvent& evt)
{
    if (!m_initialized)
        return;

    const bool wants_more_frames = _do_idle_work();
    // Stand the timer down once the scene has been quiet for a short while; the
    // next canvas interaction re-arms it (and a healthy wxEVT_IDLE stops it
    // immediately).
    if (wants_more_frames || m_dirty)
        m_render_fallback_quiet_ticks = 0;
    else if (++m_render_fallback_quiet_ticks >= 60)//Wait for a maximum of 60 frames to ensure the idle mechanism returns to normal
        m_render_fallback_timer.Stop();
}

void GLCanvas3D::on_set_color_timer(wxTimerEvent& evt)
{
    auto obj_list = wxGetApp().obj_list();
    if (m_gizmos.get_current_type() != GLGizmosManager::MmuSegmentation && m_color_input_value > 0) {
        // Assembly view owns an independent model; route the shortcut to it instead of the prepare-side list.
        if (m_canvas_type == ECanvasType::CanvasAssembleView)
            wxGetApp().plater()->change_extruder_for_assemble_selection(m_color_input_value);
        else
            obj_list->set_extruder_for_selected_items(m_color_input_value);
    }
    m_color_input_value = -1;
    m_timer_set_color.Stop();
}


void GLCanvas3D::schedule_extra_frame(int miliseconds)
{
    // Schedule idle event right now
    if (miliseconds == 0)
    {
        // We want to wakeup idle evnt but most likely this is call inside render cycle so we need to wait
        if (m_in_render)
            miliseconds = 33;
        else {
            m_dirty = true;
            wxWakeUpIdle();
            return;
        }
    }
    int remaining_time = m_render_timer.GetInterval();
    // Timer is not running
    if (!m_render_timer.IsRunning()) {
        m_render_timer.StartOnce(miliseconds);
    // Timer is running - restart only if new period is shorter than remaning period
    } else {
        if (miliseconds + 20 < remaining_time) {
            m_render_timer.Stop();
            m_render_timer.StartOnce(miliseconds);
        }
    }
}

int GLCanvas3D::get_main_toolbar_item_id(const std::string& name) const
{
    if (!m_main_toolbar) {
        return -1;
    }
    return m_main_toolbar->get_item_id(name);
}

void GLCanvas3D::force_main_toolbar_left_action(int item_id)
{
    if (!m_main_toolbar) {
        return;
    }

    m_dirty |= m_main_toolbar->update_items_state();
    m_main_toolbar->force_left_action(item_id, *this);
}

void GLCanvas3D::force_main_toolbar_right_action(int item_id)
{
    m_main_toolbar->force_right_action(item_id, *this);
}

#ifndef NDEBUG
// #define SLIC3R_DEBUG_MOUSE_EVENTS
#endif

#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
std::string format_mouse_event_debug_message(const wxMouseEvent &evt)
{
	static int idx = 0;
	char buf[2048];
	std::string out;
	sprintf(buf, "Mouse Event %d - ", idx ++);
	out = buf;

	if (evt.Entering())
		out += "Entering ";
	if (evt.Leaving())
		out += "Leaving ";
	if (evt.Dragging())
		out += "Dragging ";
	if (evt.Moving())
		out += "Moving ";
	if (evt.Magnify())
		out += "Magnify ";
	if (evt.LeftDown())
		out += "LeftDown ";
	if (evt.LeftUp())
		out += "LeftUp ";
	if (evt.LeftDClick())
		out += "LeftDClick ";
	if (evt.MiddleDown())
		out += "MiddleDown ";
	if (evt.MiddleUp())
		out += "MiddleUp ";
	if (evt.MiddleDClick())
		out += "MiddleDClick ";
	if (evt.RightDown())
		out += "RightDown ";
	if (evt.RightUp())
		out += "RightUp ";
	if (evt.RightDClick())
		out += "RightDClick ";

	sprintf(buf, "(%d, %d)", evt.GetX(), evt.GetY());
	out += buf;
	return out;
}
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */

void GLCanvas3D::on_gesture(wxGestureEvent &evt)
{
    if (!m_initialized || !_set_current(true))
        return;

    auto & camera = get_active_camera();
    if (evt.GetEventType() == wxEVT_GESTURE_PAN) {
        const auto delta = static_cast<wxPanGestureEvent&>(evt).GetDelta();
        Vec2d delta_pixels(delta.x, delta.y);
#if ENABLE_RETINA_GL
        delta_pixels *= m_retina_helper->get_scale_factor();
#endif
        pan_camera(camera, delta_pixels);
    } else if (evt.GetEventType() == wxEVT_GESTURE_ZOOM) {
        static float zoom_start = 1;
        if (evt.IsGestureStart())
            zoom_start = camera.get_zoom();
        float factor = static_cast<wxZoomGestureEvent&>(evt).GetZoomFactor();
        // Match the mouse-wheel preferences on Mac trackpad pinch.
        if (wxGetApp().app_config->get_bool("reverse_mouse_wheel_zoom"))
            factor = 1.f / std::max(factor, 1e-3f);
        const double mx = m_mouse.position.x();
        const double my = m_mouse.position.y();
        const Size cnv_size = get_canvas_size();
        if (mx < 0.f || my < 0.f || mx >= cnv_size.get_width() || my >= cnv_size.get_height())
            return;
        _update_camera_zoom(zoom_start * factor, { (int)mx, (int)my });
    } else if (evt.GetEventType() == wxEVT_GESTURE_ROTATE) {
        bool rotate_limit = current_printer_technology() != ptSLA;
        static double last_rotate = 0;
        if (evt.IsGestureStart())
            last_rotate = 0;
        auto rotate = static_cast<wxRotateGestureEvent&>(evt).GetRotationAngle() - last_rotate;
        last_rotate += rotate;
        camera.rotate_on_sphere_with_target(-rotate, 0, rotate_limit, _get_camera_orbit_target().value_or(camera.get_target()));
    }
    m_dirty = true;
}

void GLCanvas3D::on_mouse(wxMouseEvent& evt)
{
    if (!m_initialized || !_set_current(true))
        return;

#if defined(__WXOSX__)
    // macOS: keep the canvas redrawing during interaction even if wxEVT_IDLE is
    // currently starved by a busy WKWebView tab (no-op elsewhere).
    _ensure_render_fallback_running();
#endif
    // BBS: single snapshot
    Plater::SingleSnapshot single(wxGetApp().plater());

#if ENABLE_RETINA_GL
    const float scale = m_retina_helper->get_scale_factor();
    evt.SetX(evt.GetX() * scale);
    evt.SetY(evt.GetY() * scale);
#endif

    Point pos(evt.GetX(), evt.GetY());

    if (evt.LeftDown()) {
        m_mouse.drag.orbit_start.reset();
        m_mouse.drag.orbit_target.reset();
    }

    ImGuiWrapper* imgui = wxGetApp().imgui();
    if (m_tooltip.is_in_imgui() && evt.LeftUp())
        // ignore left up events coming from imgui windows and not processed by them
        m_mouse.ignore_left_up = true;
    m_tooltip.set_in_imgui(false);
    if (imgui->update_mouse_data(evt)) {
        if (evt.LeftDown() && m_canvas != nullptr) {
            m_canvas->SetFocus();
            // SetFocus may no-op when the canvas already has focus (no SET_FOCUS
            // event). Always bind the IME HWND/NSView here so CJK candidate UI
            // can follow the ImGui caret on the first click into InputText.
            ImGui::GetIO().ImeWindowHandle = m_canvas->GetHandle();
        }
        m_mouse.position = evt.Leaving() ? Vec2d(-1.0, -1.0) : pos.cast<double>();
        m_tooltip.set_in_imgui(true);
        render();
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
        printf((format_mouse_event_debug_message(evt) + " - Consumed by ImGUI\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
        m_dirty = true;
        // do not return if dragging or tooltip not empty to allow for tooltip update
        // also, do not return if the mouse is moving and also is inside MM gizmo to allow update seed fill selection
        if (!m_mouse.dragging && m_tooltip.is_empty() && (m_gizmos.get_current_type() != GLGizmosManager::MmuSegmentation || !evt.Moving()))
            return;
    }

#ifdef __WXMSW__
	bool on_enter_workaround = false;
    if (! evt.Entering() && ! evt.Leaving() && m_mouse.position.x() == -1.0) {
        // Workaround for SPE-832: There seems to be a mouse event sent to the window before evt.Entering()
        m_mouse.position = pos.cast<double>();
        render();
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
		printf((format_mouse_event_debug_message(evt) + " - OnEnter workaround\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
		on_enter_workaround = true;
    } else
#endif /* __WXMSW__ */
    {
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
		printf((format_mouse_event_debug_message(evt) + " - other\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
	}

    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        if (p_main_toolbar->on_mouse(evt, *this)) {
            if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
                mouse_up_cleanup();
            m_mouse.set_start_position_3D_as_invalid();
            return;
        }
    }

    if (wxGetApp().plater()->get_collapse_toolbar().on_mouse(evt, *this)) {
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }

    // BBS
#if 0
    if (wxGetApp().plater()->get_view_toolbar().on_mouse(evt, *this)) {
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }
#endif

    for (GLVolume* volume : m_volumes.volumes) {
        volume->force_sinking_contours = false;
    }

    auto show_sinking_contours = [this]() {
        const Selection::IndicesList& idxs = m_selection.get_volume_idxs();
        for (unsigned int idx : idxs) {
            m_volumes.volumes[idx]->force_sinking_contours = true;
        }
        m_dirty = true;
    };

    if (m_gizmos.on_mouse(evt)) {
        if (m_gizmos.is_running()) {
            _deactivate_arrange_menu();
            _deactivate_orient_menu();
            _deactivate_layersediting_menu();
        }
        if (wxWindow::FindFocus() != m_canvas)
            // Grab keyboard focus for input in gizmo dialogs.
            m_canvas->SetFocus();

        if (evt.LeftDown()) {
            // Clear hover state in main toolbar
            wxMouseEvent evt2 = evt;
            evt2.SetEventType(wxEVT_MOTION);
            evt2.SetLeftDown(false);
            const auto& p_main_toolbar = get_main_toolbar();
            if (p_main_toolbar) {
                p_main_toolbar->on_mouse(evt2, *this);
            }
        }

        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();

        m_mouse.set_start_position_3D_as_invalid();
        m_mouse.position = pos.cast<double>();

        if (evt.Dragging() && current_printer_technology() == ptFFF && (fff_print()->config().print_sequence == PrintSequence::ByObject)) {
            if (can_sequential_clearance_show_in_gizmo()) {
                update_sequential_clearance();
            }
        }
        else if (evt.Dragging() && current_printer_technology() == ptFFF && can_sequential_clearance_show_in_gizmo()) {
            update_compacted_wipe_tower_clearance();
            show_sinking_contours();
        }
        else if (evt.Dragging()) {
            switch (m_gizmos.get_current_type())
            {
            case GLGizmosManager::EType::Move:
            case GLGizmosManager::EType::Scale:
            case GLGizmosManager::EType::Rotate:
            {
                show_sinking_contours();
                break;
            }
            default: { break; }
            }
        }
        else if (evt.LeftUp() &&
            m_gizmos.get_current_type() == GLGizmosManager::EType::Scale &&
            m_gizmos.get_current()->get_state() == GLGizmoBase::EState::On) {
            wxGetApp().obj_list()->selection_changed();
        }

        return;
    }

    bool any_gizmo_active = m_gizmos.get_current() != nullptr;

    const auto& app_config = *wxGetApp().app_config;
    const bool at_mouse_orbit = (evt.LeftDown() || evt.LeftUp() || (evt.Dragging() && evt.LeftIsDown()))
        && m_canvas_type != ECanvasType::CanvasAssembleView && !m_gizmos.is_paint_gizmo()
        && get_viewport_orbit_mode(app_config) == ViewportOrbitMode::AtMouse;
    const bool orbit_requires_alt = at_mouse_orbit && app_config.get_bool("viewport_orbit_at_mouse_alt_only");

    int selected_object_idx = m_selection.get_object_idx();
    int layer_editing_object_idx = is_layers_editing_enabled() ? selected_object_idx : -1;


    if (m_mouse.drag.move_requires_threshold && m_mouse.is_move_start_threshold_position_2D_defined() && m_mouse.is_move_threshold_met(pos)) {
        m_mouse.drag.move_requires_threshold = false;
        m_mouse.set_move_start_threshold_position_2D_as_invalid();
    }

    if (evt.ButtonDown() && wxWindow::FindFocus() != m_canvas)
        // Grab keyboard focus on any mouse click event.
        m_canvas->SetFocus();

    if (evt.Entering()) {
//#if defined(__WXMSW__) || defined(__linux__)
//        // On Windows and Linux needs focus in order to catch key events
        // Set focus in order to remove it from sidebar fields
        if (m_canvas != nullptr) {
            // Only set focus, if the top level window of this canvas is active.
            auto p = dynamic_cast<wxWindow*>(evt.GetEventObject());
            while (p->GetParent())
                p = p->GetParent();
            auto *top_level_wnd = dynamic_cast<wxTopLevelWindow*>(p);
            if (top_level_wnd && top_level_wnd->IsActive() && !wxGetApp().get_side_menu_popup_status()) {
                // m_canvas->SetFocus();
            }
            m_mouse.position = pos.cast<double>();
            m_tooltip_enabled = false;
            // 1) forces a frame render to ensure that m_hover_volume_idxs is updated even when the user right clicks while
            // the context menu is shown, ensuring it to disappear if the mouse is outside any volume and to
            // change the volume hover state if any is under the mouse
            // 2) when switching between 3d view and preview the size of the canvas changes if the side panels are visible,
            // so forces a resize to avoid multiple renders with different sizes (seen as flickering)
            _refresh_if_shown_on_screen();
            m_tooltip_enabled = true;
        }
        m_mouse.set_start_position_2D_as_invalid();
//#endif
    }
    else if (evt.Leaving()) {
        // to remove hover on objects when the mouse goes out of this canvas
        m_mouse.position = Vec2d(-1.0, -1.0);
        m_dirty = true;
    }
    else if (evt.LeftDClick()) {
        // Double-clicking a blank area deselects everything in both the assembly
        // and prepare views. Exiting the assembly-step editing state is now done
        // through the dedicated exit button in the assembly structure panel, so
        // the double-click no longer calls clear_when_no_selection() here.
        if (m_hover_volume_idxs.empty() && !m_selection.is_empty()) {
            deselect_all();
            // Mirror the now-empty canvas selection onto the assembly tree view
            // rows (clears their highlight) while that tree view is open.
            if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps)
                m_assembly_steps->sync_tree_ui_selection_from_canvas();
            m_dirty = true;
            return;
        }

        // switch to object panel if double click on object, otherwise switch to global panel if double click on background
        if (selected_object_idx >= 0)
            post_event(SimpleEvent(EVT_GLCANVAS_SWITCH_TO_OBJECT));
        else
            post_event(SimpleEvent(EVT_GLCANVAS_SWITCH_TO_GLOBAL));
    }
    else if (evt.LeftDown() || evt.RightDown() || evt.MiddleDown()) {
        m_show_assembly_view_preview_menu = false;
        //BBS: add orient deactivate logic
        if (!m_gizmos.on_mouse(evt)) {
            if (_deactivate_arrange_menu() || _deactivate_orient_menu())
                return;
        }

        // If user pressed left or right button we first check whether this happened on a volume or not.
        m_layers_editing.state = LayersEditing::Unknown;
        if (layer_editing_object_idx != -1 && m_layers_editing.bar_rect_contains(*this, pos(0), pos(1))) {
            // A volume is selected and the mouse is inside the layer thickness bar.
            // Start editing the layer height.
            m_layers_editing.state = LayersEditing::Editing;
            _perform_layer_editing_action(&evt);
        }

        else {
            if (evt.LeftDown() && at_mouse_orbit && evt.GetModifiers() == (orbit_requires_alt ? wxMOD_ALT : wxMOD_NONE)) {
                m_mouse.drag.orbit_start = pos;
                m_mouse.drag.start_position_3D = Vec3d(pos.x(), pos.y(), 0.0);
                if (orbit_requires_alt)
                    return; // Alt begins an orbit gesture before it can select a model part.
            }
            // BBS: define Alt key to enable volume selection mode
            m_selection.set_volume_selection_mode(evt.AltDown() ? Selection::Volume : Selection::Instance);
            if (evt.LeftDown() && evt.ShiftDown() && m_picking_enabled && m_layers_editing.state != LayersEditing::Editing) {
                if (m_gizmos.get_current_type() != GLGizmosManager::SlaSupports
                    && !m_gizmos.is_paint_gizmo()) {
                    m_rectangle_selection.start_dragging(m_mouse.position, evt.ShiftDown() ? GLSelectionRectangle::Select : GLSelectionRectangle::Deselect);
                    m_dirty = true;
                }
            }
            else {
                // Select volume in this 3D canvas.
                // Don't deselect a volume if layer editing is enabled or any gizmo is active. We want the object to stay selected
                // during the scene manipulation.

                if (m_canvas_type == ECanvasType::CanvasAssembleView && evt.LeftDown() && m_assembly_steps) {
                    m_assembly_steps->set_selection_origin(
                        !m_hover_volume_idxs.empty() ? SelectionOrigin::GLVolume : SelectionOrigin::None);
                }

                if (m_picking_enabled && (m_gizmos.is_allow_multi_select_parts_or_objects() || !evt.CmdDown()) && (!m_hover_volume_idxs.empty())) {
                    if (evt.LeftDown() && !m_hover_volume_idxs.empty()) {
                        if (m_canvas_type == ECanvasType::CanvasAssembleView)
                            m_assembly_steps->set_selection_origin(SelectionOrigin::GLVolume);
                        int volume_idx = get_first_hover_volume_idx();
                        bool already_selected = m_selection.contains_volume(volume_idx);
                        bool ctrl_down = evt.CmdDown();
                        if (ctrl_down) {
                            m_selection.set_mode(Selection::Instance);
                        }
                        bool alt_down  = evt.AltDown();
                        Selection::IndicesList curr_idxs = m_selection.get_volume_idxs();
                        if (already_selected && ctrl_down)
                            m_selection.remove(volume_idx);
                        else if (alt_down) {//support  select multi parts
                            if (m_selection.is_single_full_object()) {
                                m_selection.clear();
                                curr_idxs.clear();
                            }
                            Selection::EMode mode = Selection::Volume;
                            std::vector<int> volume_idxs;
                            for (auto idx : curr_idxs) {
                                volume_idxs.emplace_back(idx);
                            }
                            if (already_selected) {
                                if (!is_in_same_model_object(volume_idxs)) {
                                    m_selection.clear();
                                    m_selection.add_volumes(mode, {(unsigned int) volume_idx}, false);
                                } else {
                                    m_selection.remove_volumes(mode, {(unsigned int) volume_idx});
                                }
                            } else {
                                volume_idxs.emplace_back(volume_idx);
                                if (!is_in_same_model_object(volume_idxs)) {
                                    m_selection.clear();
                                }
                                m_selection.add_volumes(mode, {(unsigned int) volume_idx}, false);
                            }
                        }
                        else {
                            bool change_another_part = false;
                            auto cur_selection_mode = m_selection.get_mode();
                            if (cur_selection_mode == Selection::Volume && !alt_down && !already_selected && curr_idxs.size() > 0) {
                                std::vector<int> volume_idxs;
                                for (auto idx : curr_idxs) { volume_idxs.emplace_back(idx); }
                                auto temp_gl_volume        = m_selection.get_volume(volume_idx);
                                auto new_select_object_idx = temp_gl_volume->object_idx();
                                auto first_gl_volume       = m_selection.get_volume(volume_idxs[0]);
                                if (first_gl_volume->object_idx() == new_select_object_idx) {
                                    Selection::EMode mode = Selection::Volume;
                                    m_selection.clear();
                                    m_selection.add_volumes(mode, {(unsigned int) volume_idx}, false);
                                    change_another_part = true;
                                }
                            }
                            if (!change_another_part) {
                                m_selection.add(volume_idx, !ctrl_down, true);
                                m_mouse.drag.move_requires_threshold = !already_selected;
                                if (already_selected)
                                    m_mouse.set_move_start_threshold_position_2D_as_invalid();
                                else
                                    m_mouse.drag.move_start_threshold_position_2D = pos;
                            }
                        }

                        // Mirror the freshly-updated canvas selection onto the
                        // assembly tree view rows while that tree view is open.
                        if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps)
                            m_assembly_steps->sync_tree_ui_selection_from_canvas();

                        // propagate event through callback
                        if (curr_idxs != m_selection.get_volume_idxs()) {
                            if (m_selection.is_empty())
                                m_gizmos.reset_all_states();
                            else
                                m_gizmos.refresh_on_off_state();

                            m_gizmos.update_data();
                            post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
                            m_dirty = true;
                        }
                    }
                }

                if (!m_hover_volume_idxs.empty()) {
                    // Alt turns the click into a part-picking gesture. disable move until Alt released
                    const bool can_drag_model = !m_mouse.drag.orbit_start || m_gizmos.get_current_type() == GLGizmosManager::Move;
                    if (evt.LeftDown() && !evt.AltDown() && can_drag_model && m_moving_enabled && m_mouse.drag.move_volume_idx == -1 && _allow_canvas_drag_move()) {
                        // Only accept the initial position, if it is inside the volume bounding box.
                        if (!any_gizmo_active || !evt.CmdDown()) {
                            int volume_idx = get_first_hover_volume_idx();
                            BoundingBoxf3 volume_bbox = m_volumes.volumes[volume_idx]->transformed_bounding_box();
                            volume_bbox.offset(1.0);
                            const Camera& camera = wxGetApp().plater()->get_picking_camera();
                            m_mouse.scene_position = _mouse_to_3d(camera, { 0, 1 }, nullptr, OpenGLManager::s_picking_frame);
                            if (volume_bbox.contains(m_mouse.scene_position) && !m_selection.is_any_connector()) {
                                m_volumes.volumes[volume_idx]->hover = GLVolume::HS_None;
                                // The dragging operation is initiated.
                                m_mouse.drag.orbit_start.reset();
                                m_mouse.drag.move_volume_idx = volume_idx;
                                m_selection.start_dragging();
                                m_mouse.drag.start_position_3D = m_mouse.scene_position;
                                m_sequential_print_clearance_first_displacement = true;
                                m_moving = true;
                            }
                        }
                    }
                }
            }
        }
    }
    else if (evt.Dragging() && evt.LeftIsDown() && m_mouse.drag.move_volume_idx != -1 && m_layers_editing.state == LayersEditing::Unknown) {
        if (m_canvas_type != ECanvasType::CanvasAssembleView && m_gizmos.is_allow_drag_volume()) {
            if (!m_mouse.drag.move_requires_threshold) {
                m_mouse.dragging = true;
                Vec3d cur_pos = m_mouse.drag.start_position_3D;
                // we do not want to translate objects if the user just clicked on an object while pressing shift to remove it from the selection and then drag
                if (m_selection.contains_volume(get_first_hover_volume_idx())) {
                    const Camera& camera = get_active_camera();
                    auto          camera_up_down_rad_limit = abs(asin(camera.get_dir_forward()(2) / 1.0f));
                    if (camera_up_down_rad_limit < PI/20.0f) {
                        // side view -> move selected volumes orthogonally to camera view direction
                        Linef3 ray = mouse_ray(pos);
                        Vec3d dir = ray.unit_vector();
                        // finds the intersection of the mouse ray with the plane parallel to the camera viewport and passing throught the starting position
                        // use ray-plane intersection see i.e. https://en.wikipedia.org/wiki/Line%E2%80%93plane_intersection algebric form
                        // in our case plane normal and ray direction are the same (orthogonal view)
                        // when moving to perspective camera the negative z unit axis of the camera needs to be transformed in world space and used as plane normal
                        Vec3d inters = ray.a + (m_mouse.drag.start_position_3D - ray.a).dot(dir) / dir.squaredNorm() * dir;
                        // vector from the starting position to the found intersection
                        Vec3d inters_vec = inters - m_mouse.drag.start_position_3D;

                        Vec3d camera_right = camera.get_dir_right();
                        Vec3d camera_up = camera.get_dir_up();

                        // finds projection of the vector along the camera axes
                        double projection_x = inters_vec.dot(camera_right);
                        double projection_z = inters_vec.dot(camera_up);

                        // apply offset
                        cur_pos = m_mouse.drag.start_position_3D + projection_x * camera_right + projection_z * camera_up;
                        cur_pos[2] = m_mouse.drag.start_position_3D(2);
                    }
                    else {
                        // Generic view
                        // Get new position at the same Z of the initial click point.
                        float z0 = 0.0f;
                        float z1 = 1.0f;
                        cur_pos = Linef3(_mouse_to_3d(camera, pos, &z0), _mouse_to_3d(camera, pos, &z1)).intersect_plane(m_mouse.drag.start_position_3D(2));
                    }
                }
                TransformationType trafo_type;
                trafo_type.set_relative();
                m_selection.translate(cur_pos - m_mouse.drag.start_position_3D, trafo_type);
                if (current_printer_technology() == ptFFF) {
                    if (fff_print()->config().print_sequence == PrintSequence::ByObject)
                        update_sequential_clearance();
                    else
                        update_compacted_wipe_tower_clearance();
                }
                // BBS
                //wxGetApp().obj_manipul()->set_dirty();
                m_dirty = true;
            }
        }
    }
    else if (evt.Dragging() && evt.LeftIsDown() && m_picking_enabled && m_rectangle_selection.is_dragging()) {
        //BBS not in assemble view
        if (m_canvas_type != ECanvasType::CanvasAssembleView) {
            m_rectangle_selection.dragging(pos.cast<double>());
            m_dirty = true;
        }
    }
    else if (evt.Dragging()) {
        m_mouse.dragging = true;

        if (m_layers_editing.state != LayersEditing::Unknown && layer_editing_object_idx != -1) {
            if (m_layers_editing.state == LayersEditing::Editing) {
                _perform_layer_editing_action(&evt);
                m_mouse.position = pos.cast<double>();
            }
        }
        // do not process the dragging if the left mouse was set down in another canvas
        else if (evt.LeftIsDown()) {
            const auto& orbit_start = m_mouse.drag.orbit_start;
            if (orbit_requires_alt && (!orbit_start || !evt.AltDown())) {
                // Discard movement while Alt is released so resuming the orbit does not jump.
                if (orbit_start)
                    m_mouse.drag.start_position_3D = Vec3d(pos.x(), pos.y(), 0.0);
                return;
            }
            if (orbit_start && !m_mouse.rotating && (pos - *orbit_start).cwiseAbs().maxCoeff() <= Mouse::Drag::MoveThresholdPx)
                return;
            if ((orbit_start || any_gizmo_active || m_hover_volume_idxs.empty()) && m_mouse.is_start_position_3D_defined()) {
                const double rad_per_px = get_rotate_rad_per_px(get_window_pixel_scale(get_scale()));
                const Vec3d rot = (Vec3d(pos.x(), pos.y(), 0.) - m_mouse.drag.start_position_3D) * rad_per_px;
                if (this->m_canvas_type == ECanvasType::CanvasAssembleView || m_gizmos.is_paint_gizmo()) {
                    //BBS rotate around target
                    Camera& camera = get_active_camera();
                    // Inside a step card the orbit center follows that step's own
                    // objects, so rotating does not swing around unrelated geometry.
                    const Vec3d rotate_target = _get_camera_orbit_target().value_or(Vec3d::Zero());
                    //BBS do not limit rotate in assemble view
                    camera.rotate_local_with_target(Vec3d(rot.y(), rot.x(), 0.), rotate_target);
                    //camera.rotate_on_sphere_with_target(rot.x(), rot.y(), false, rotate_target);
                }
                else {
                    Camera& camera = get_active_camera();
                    if (orbit_start && !m_mouse.drag.orbit_target) {
                        render(); // Read the depth at the original press before applying the first rotation.
                        if (!m_mouse.drag.orbit_target)
                            m_mouse.drag.orbit_target = camera.get_target();
                    }
#ifdef SUPPORT_FEEE_CAMERA
                    if (wxGetApp().app_config->get("use_free_camera") == "1") {
                        // Virtual track ball (similar to the 3DConnexion mouse).
                        const Vec3d pivot = m_mouse.drag.orbit_target ? *m_mouse.drag.orbit_target : _get_camera_orbit_target().value_or(camera.get_target());
                        camera.rotate_local_with_target(Vec3d(rot.y(), rot.x(), 0.), pivot);
                    } else {
#endif
                        // Forces camera right vector to be parallel to XY plane in case it has been misaligned using the 3D mouse free rotation.
                        // It is cheaper to call this function right away instead of testing wxGetApp().plater()->get_mouse3d_controller().connected(),
                        // which checks an atomics (flushes CPU caches).
                        // See GH issue #3816.
                        bool rotate_limit = current_printer_technology() != ptSLA;

                        camera.recover_from_free_camera();
                        //BBS modify rotation
                        if (!orbit_start && (evt.ControlDown() || evt.CmdDown())) {
                            if ((m_rotation_center.x() == 0.f) && (m_rotation_center.y() == 0.f) && (m_rotation_center.z() == 0.f)) {
                                auto canvas_w = float(get_canvas_size().get_width());
                                auto canvas_h = float(get_canvas_size().get_height());
                                Point screen_center(canvas_w/2, canvas_h/2);
                                m_rotation_center = _mouse_to_3d(camera, screen_center);
                                m_rotation_center(2) = 0.f;
                            }
                            camera.rotate_on_sphere_with_target(rot.x(), rot.y(), rotate_limit, m_rotation_center);
                        } else {
                            const Vec3d pivot = m_mouse.drag.orbit_target ? *m_mouse.drag.orbit_target : _get_camera_orbit_target().value_or(camera.get_target());
                            camera.rotate_on_sphere_with_target(rot.x(), rot.y(), rotate_limit, pivot);
                        }
#ifdef SUPPORT_FEEE_CAMERA
                    }
#endif
                }

                m_dirty = true;
            }
            if (orbit_start || m_mouse.is_move_threshold_met(pos)) {
                m_mouse.rotating = true;
            }
            m_mouse.drag.start_position_3D = Vec3d((double)pos(0), (double)pos(1), 0.0);
            m_mouse.drag.move_start_threshold_position_2D = pos;
        }
        else if (evt.MiddleIsDown() || evt.RightIsDown()) {
            // If dragging over blank area with right button, pan.
            if (m_mouse.is_start_position_2D_defined()) {
                Camera& camera = get_active_camera();
#ifdef SUPPORT_FREE_CAMERA
                if (this->m_canvas_type != ECanvasType::CanvasAssembleView) {
                    if (wxGetApp().app_config->get("use_free_camera") != "1")
                        // Forces camera right vector to be parallel to XY plane in case it has been misaligned using the 3D mouse free rotation.
                        // It is cheaper to call this function right away instead of testing wxGetApp().plater()->get_mouse3d_controller().connected(),
                        // which checks an atomics (flushes CPU caches).
                        // See GH issue #3816.
                        camera.recover_from_free_camera();
                }
#endif

                pan_camera(camera, (pos - m_mouse.drag.start_position_2D).cast<double>());
                m_dirty = true;
                m_mouse.ignore_right_up = true;
            }
            if (m_mouse.is_move_threshold_met(pos)) {
                m_mouse.panning = true;
            }
            m_mouse.drag.start_position_2D = pos;
            m_mouse.drag.move_start_threshold_position_2D = pos;
        }
    }
    else if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp()) {

        if (evt.LeftUp()) {
            m_selection.stop_dragging();
            m_rotation_center(0) = m_rotation_center(1) = m_rotation_center(2) = 0.f;
            if (orbit_requires_alt && m_mouse.drag.orbit_start) {
                mouse_up_cleanup();
                return;
            }
        }

        const bool left_click_on_blank = evt.LeftUp() && !m_mouse.ignore_left_up && !m_mouse.dragging
            && m_hover_volume_idxs.empty() && m_hover_plate_idxs.empty() && !is_layers_editing_enabled();
        if (left_click_on_blank && m_assembly_steps && m_assembly_steps->has_selected_node() && m_assembly_steps->is_note_edit_controls_visible()) {
            m_assembly_steps->set_note_edit_controls_visible(false);
            m_assembly_steps->set_note_selection(AssemblyNoteSelectionType::None, -1);
            m_dirty = true;
        }

        if (m_layers_editing.state != LayersEditing::Unknown) {
            m_layers_editing.state = LayersEditing::Unknown;
            _stop_timer();
            m_layers_editing.accept_changes(*this);
        }
        else if (m_mouse.drag.move_volume_idx != -1 && m_mouse.dragging) {
            do_move(L("Move Object"));
            // BBS
            //wxGetApp().obj_manipul()->set_dirty();
            // Let the plater know that the dragging finished, so a delayed refresh
            // of the scene with the background processing data should be performed.
            post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
        } else if (evt.LeftUp() && m_hover_volume_idxs.empty() && m_gizmos.is_gizmo_click_empty_not_exit()) {
            // Click on blank and not exit the gizmo tool
        }
        else if (evt.LeftUp() && m_picking_enabled && m_rectangle_selection.is_dragging() && m_layers_editing.state != LayersEditing::Editing) {
            //BBS: don't use alt as de-select
            //if (evt.ShiftDown() || evt.AltDown())
            if (evt.ShiftDown())
                _update_selection_from_hover();

            m_rectangle_selection.stop_dragging();
        }
        else if (left_click_on_blank) {
            // Deselect on blank canvas click (prepare view and assembly view).
            // ImGui panels are already filtered out by WantCaptureMouse / toolbar
            // hit-testing before we reach this path.
            if (!evt.ShiftDown() && (!any_gizmo_active || !evt.CmdDown()) && m_picking_enabled) {
                deselect_all();
                // Keep the assembly tree row highlight in sync with the empty canvas selection.
                if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps)
                    m_assembly_steps->sync_tree_ui_selection_from_canvas();
            }
        }
        //BBS Select plate in this 3D canvas.
        else if (evt.LeftUp() && !m_mouse.rotating && !m_mouse.panning && m_picking_enabled && !m_hover_plate_idxs.empty() && (m_canvas_type == CanvasView3D) && !is_layers_editing_enabled())
        {
                int hover_idx = m_hover_plate_idxs.front();
                wxGetApp().plater()->select_plate_by_hover_id(hover_idx);
                //wxGetApp().plater()->get_partplate_list().select_plate_view();
                //deselect all the objects
                if (m_gizmos.get_current_type() != GLGizmosManager::MeshBoolean && m_hover_volume_idxs.empty()) {
                    bool ignore = false;

                    auto mo                 = get_selected_model_object(*this);
                    auto cur_selection_mode = m_selection.get_mode();
                    ignore                  = cur_selection_mode == Selection::Volume && mo && m_gizmos.is_allow_multi_select_parts_or_objects() &&
                        is_mouse_in_screen_convex_hull(Vec2i(evt.GetX(), evt.GetY()), mo->bounding_box());

                    if (!ignore) {
                        deselect_all();
                    }
                }
        }
        else if (evt.RightUp() && !is_layers_editing_enabled()) {
            m_mouse.position = pos.cast<double>();
            // forces a frame render to ensure that m_hover_volume_idxs is updated even when the user right clicks while
            // the context menu is already shown
            render();
            // a right-drag that panned the camera must not change the selection
            if (!m_mouse.ignore_right_up && !m_hover_volume_idxs.empty()) {
                // if right clicking on volume, propagate event through callback (shows context menu)
                int volume_idx = get_first_hover_volume_idx();
                if (!m_volumes.volumes[volume_idx]->is_wipe_tower // no context menu for the wipe tower
                    && m_gizmos.get_current_type() != GLGizmosManager::SlaSupports)  // disable context menu when the gizmo is open
                {
                    // forces the selection of the volume
                    /* m_selection.add(volume_idx); // #et_FIXME_if_needed
                     * To avoid extra "Add-Selection" snapshots,
                     * call add() with check_for_already_contained=true
                     * */
                    m_selection.add(volume_idx, true, true);
                    m_gizmos.refresh_on_off_state();
                    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
                    m_gizmos.update_data();
                    // BBS
                    //wxGetApp().obj_manipul()->set_dirty();
                    // forces a frame render to update the view before the context menu is shown
                    render();
                }
            }

            //BBS change plate selection
            if (!m_hover_plate_idxs.empty() && (m_canvas_type == CanvasView3D) && !m_mouse.dragging) {
                int hover_idx = m_hover_plate_idxs.front();
                wxGetApp().plater()->select_plate_by_hover_id(hover_idx, true);
                if (m_hover_volume_idxs.empty())
                    deselect_all();
                render();
            }

            Vec2d logical_pos = pos.cast<double>();
#if ENABLE_RETINA_GL
            const float factor = m_retina_helper->get_scale_factor();
            logical_pos = logical_pos.cwiseQuotient(Vec2d(factor, factor));
#endif // ENABLE_RETINA_GL

            if (!m_mouse.ignore_right_up && m_gizmos.get_current_type() == GLGizmosManager::EType::Undefined) {
                //BBS post right click event
                if (!m_hover_plate_idxs.empty()) {
                    post_event(RBtnPlateEvent(EVT_GLCANVAS_PLATE_RIGHT_CLICK, { logical_pos, m_hover_plate_idxs.front() }));
                }
                else {
                    // do not post the event if the user is panning the scene
                    // or if right click was done over the wipe tower
                    bool post_right_click_event = m_hover_volume_idxs.empty() || !m_volumes.volumes[get_first_hover_volume_idx()]->is_wipe_tower;
                    if (post_right_click_event)
                        post_event(RBtnEvent(EVT_GLCANVAS_RIGHT_CLICK, { logical_pos, m_hover_volume_idxs.empty() }));
                }
            }
        }

        mouse_up_cleanup();
    }
    else if (evt.Moving()) {
        m_mouse.position = pos.cast<double>();

        // updates gizmos overlay
        if (m_selection.is_empty())
            m_gizmos.reset_all_states();

        m_dirty = true;
    }
    else
        evt.Skip();

            // Detection of doubleclick on text to open emboss edit window
    auto type = m_gizmos.get_current_type();
    if (evt.LeftDClick() && !m_hover_volume_idxs.empty()) {
        bool for_text_or_svg =  type == GLGizmosManager::EType::Undefined || type == GLGizmosManager::EType::Text || type == GLGizmosManager::EType::Svg;
        if (m_canvas_type == ECanvasType::CanvasAssembleView) {
            for_text_or_svg = false;
        }
        for (int hover_volume_id : m_hover_volume_idxs) {
            const GLVolume &hover_gl_volume = *m_volumes.volumes[hover_volume_id];
            int             object_idx      = hover_gl_volume.object_idx();
            if (object_idx < 0 || static_cast<size_t>(object_idx) >= m_model->objects.size())
                continue;
            const ModelObject *hover_object     = m_model->objects[object_idx];
            int                hover_volume_idx = hover_gl_volume.volume_idx();
            if (hover_volume_idx < 0 || static_cast<size_t>(hover_volume_idx) >= hover_object->volumes.size())
                continue;
            const ModelVolume *hover_volume = hover_object->volumes[hover_volume_idx];

            if (for_text_or_svg && hover_volume->is_text()) {
                m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                if (type == GLGizmosManager::EType::Text)
                    m_gizmos.open_gizmo(GLGizmosManager::EType::Text); // close text
                wxGetApp().obj_list()->update_selections();
                Plater::TakeSnapshot snapshot(wxGetApp().plater(), "Edit existed text by double click");
                m_gizmos.open_gizmo(GLGizmosManager::EType::Text);
                return;
            }
           /* else if (hover_volume->text_configuration.has_value()) {
                m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                if (type != GLGizmosManager::EType::Emboss) m_gizmos.open_gizmo(GLGizmosManager::EType::Emboss);
                wxGetApp().obj_list()->update_selections();
                return;
            }*/
            else if (for_text_or_svg && hover_volume->emboss_shape.has_value()) {
                m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                wxGetApp().obj_list()->update_selections();
                if (m_main_toolbar) {
                    const auto svg_item_name = GLGizmosManager::convert_gizmo_type_to_string(GLGizmosManager::EType::Svg);
                    if (!m_main_toolbar->is_item_pressed(svg_item_name)) {
                        force_main_toolbar_left_action(get_main_toolbar_item_id(svg_item_name));
                    }
                }
                return;
            }
        }

        if (m_hover_volume_idxs.size() == 1 ) {
            const int hover_volume_id = get_first_hover_volume_idx();
            if (hover_volume_id >= 0 && static_cast<size_t>(hover_volume_id) < m_volumes.volumes.size()) {
                const GLVolume &hover_gl_volume = *m_volumes.volumes[hover_volume_id];
                const int       object_idx      = hover_gl_volume.object_idx();
                if (object_idx >= 0 && static_cast<size_t>(object_idx) < m_model->objects.size()) {
                    const ModelObject *hover_object     = m_model->objects[object_idx];
                    const int          hover_volume_idx = hover_gl_volume.volume_idx();
                    if (hover_volume_idx >= 0 && static_cast<size_t>(hover_volume_idx) < hover_object->volumes.size()) {
                        int model_part_count = 0;
                        for (const ModelVolume *volume : hover_object->volumes) {
                            if (m_canvas_type == ECanvasType::CanvasAssembleView && volume->is_model_part()) {
                                ++model_part_count;
                            } else {
                                ++model_part_count;
                            }
                        }
                        if (!(model_part_count == 1 && m_selection.is_single_full_object())) {
                            m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                            if (model_part_count >= 2) {
                                m_selection.unlock_volume_selection_mode();
                                m_selection.set_volume_selection_mode(Selection::Volume);
                                if (m_canvas_type == ECanvasType::CanvasAssembleView) { m_selection.lock_volume_selection_mode(); }
                            }

                            m_gizmos.refresh_on_off_state();
                            m_gizmos.update_data();
                            post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
                            m_dirty = true;
                            return;
                        }
                    }
                }
            }
        }
    }

    if (m_moving)
        show_sinking_contours();

#ifdef __WXMSW__
	if (on_enter_workaround)
		m_mouse.position = Vec2d(-1., -1.);
#endif /* __WXMSW__ */
}

void GLCanvas3D::on_paint(wxPaintEvent& evt)
{
    if (m_initialized)
        m_dirty = true;
    else
        // Call render directly, so it gets initialized immediately, not from On Idle handler.
        this->render();
}

void GLCanvas3D::on_kill_focus(wxFocusEvent &evt)
{
    // Drop the IME target if it points at this canvas so the OS IME is not left
    // anchored to a stale HWND/NSView (Windows Imm* / macOS NSTextInputClient).
    if (m_canvas != nullptr && ImGui::GetIO().ImeWindowHandle == m_canvas->GetHandle()) {
#ifdef __APPLE__
        mac_ime_sync_active(m_canvas->GetHandle(), false);
#endif
        ImGui::GetIO().ImeWindowHandle = nullptr;
    }
    ImGui::SetWindowFocus(nullptr);
    render();
    evt.Skip();
}

void GLCanvas3D::force_set_focus() {
    m_canvas->SetFocus();
};

void GLCanvas3D::on_set_focus(wxFocusEvent& evt)
{
    // Route imgui IME caret position to this canvas' native handle.
    // Required on Windows so ImmSetCompositionWindow/ImmSetCandidateWindow can
    // place the CJK candidate UI near the InputText caret (was Apple-only before).
    if (m_canvas != nullptr) {
#ifdef __APPLE__
        // Enable CJK IME composition over this canvas (wxWidgets ships only stub
        // NSTextInputClient methods for custom views, which blocks IME on macOS).
        mac_ime_install(m_canvas->GetHandle(), []() { return ImGui::GetIO().WantTextInput; });
#endif
        ImGui::GetIO().ImeWindowHandle = m_canvas->GetHandle();
    }
    m_tooltip_enabled = false;
    _refresh_if_shown_on_screen();
    m_tooltip_enabled = true;
}

void GLCanvas3D::on_back_slice_begin() {
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.reset_curr_plate_thermal_options();
}

Size GLCanvas3D::get_canvas_size() const
{
    int w = 0;
    int h = 0;

    if (m_canvas != nullptr)
        m_canvas->GetSize(&w, &h);

#if ENABLE_RETINA_GL
    const float factor = m_retina_helper->get_scale_factor();
    w *= factor;
    h *= factor;
#else
    const float factor = 1.0f;
#endif

    return Size(w, h, factor);
}

Vec2d GLCanvas3D::get_local_mouse_position() const
{
    if (m_canvas == nullptr)
		return Vec2d::Zero();

    wxPoint mouse_pos = m_canvas->ScreenToClient(wxGetMousePosition());
    const double factor =
#if ENABLE_RETINA_GL
        m_retina_helper->get_scale_factor();
#else
        1.0;
#endif
    return Vec2d(factor * mouse_pos.x, factor * mouse_pos.y);
}

void GLCanvas3D::set_tooltip(const std::string& tooltip)
{
    if (m_canvas != nullptr)
        m_tooltip.set_text(tooltip);
}

void GLCanvas3D::do_move(const std::string &snapshot_type,bool force_volume_move)
{
    if (m_model == nullptr)
        return;

    if (!_allow_sync_in_assemble_view())
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    std::set<std::pair<int, int>> done;  // keeps track of modified instances
    bool object_moved = false;

    // BBS: support wipe-tower for multi-plates
    int n_plates = wxGetApp().plater()->get_partplate_list().get_plate_count();
    std::vector<Vec3d> wipe_tower_origins(n_plates, Vec3d::Zero());

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        std::pair<int, int> done_id(object_idx, instance_idx);

        if (0 <= object_idx && object_idx < (int)m_model->objects.size()) {
            done.insert(done_id);

            // Move instances/volumes
            ModelObject* model_object = m_model->objects[object_idx];
            if (model_object != nullptr) {
                if (force_volume_move || selection_mode == Selection::Volume) {
                    auto cur_mv = model_object->volumes[volume_idx];
                    if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                        // BBS: assembly view writes only the per-volume assemble transformation so the base volume matrix (m_transformation) used by slicing/preview stays untouched.
                        const Geometry::Transformation &new_assemble = v->get_volume_transformation();
                        if (!cur_mv->is_assemble_initialized()
                            || cur_mv->get_assemble_transformation().get_offset() != new_assemble.get_offset()) {
                            cur_mv->set_assemble_transformation(new_assemble);
                            Slic3r::save_object_mesh(*model_object);
                        }
                    } else if (cur_mv->get_offset() != v->get_volume_offset()) {
                        cur_mv->set_transformation(v->get_volume_transformation());
                        // BBS: backup
                        Slic3r::save_object_mesh(*model_object);
                    }
                }
                else if (selection_mode == Selection::Instance) {
                    if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                        if ((model_object->instances[instance_idx]->get_assemble_offset() - v->get_instance_offset()).norm() > 1e-2) {
                            model_object->instances[instance_idx]->set_assemble_offset(v->get_instance_offset());
                        }
                    } else {
                        model_object->instances[instance_idx]->set_offset(v->get_instance_offset());
                    }
                }

                object_moved = true;
                model_object->invalidate_bounding_box();
            }
        }
        else if (object_idx >= 1000 && object_idx < 1000 + n_plates) {
            // Move a wipe tower proxy.
            wipe_tower_origins[object_idx - 1000] = v->get_volume_offset();
        }
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, 0);

    // Fixes flying instances
    for (const std::pair<int, int>& i : done) {
        ModelObject* m = m_model->objects[i.first];
        const double shift_z = m->get_instance_min_z(i.second);
        //BBS: don't call translate if the z is zero
        // Sub-micron residuals come from the limited precision of the transforms stored in the 3mf.
        // Re-dropping for those would rewrite Z with an equivalent but different float value, which
        // is enough to flip float32 slicing decisions on faces that sit on a slicing plane.
        if ((current_printer_technology() == ptSLA || shift_z > SINKING_Z_THRESHOLD) && std::abs(shift_z) > EPSILON) {
            const Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            m->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
    }
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    if (object_moved)
        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_MOVED));

    // BBS: support wipe-tower for multi-plates
    for (int plate_id = 0; plate_id < wipe_tower_origins.size(); plate_id++) {
        Vec3d& wipe_tower_origin = wipe_tower_origins[plate_id];
        if (wipe_tower_origin == Vec3d::Zero())
            continue;

        PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
        DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
        Vec3d plate_origin = ppl.get_plate(plate_id)->get_origin();
        ConfigOptionFloat wipe_tower_x(wipe_tower_origin(0) - plate_origin(0));
        ConfigOptionFloat wipe_tower_y(wipe_tower_origin(1) - plate_origin(1));

        ConfigOptionFloats* wipe_tower_x_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_x", true);
        ConfigOptionFloats* wipe_tower_y_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_y", true);
        wipe_tower_x_opt->set_at(&wipe_tower_x, plate_id, 0);
        wipe_tower_y_opt->set_at(&wipe_tower_y, plate_id, 0);
    }

    reset_sequential_print_clearance();

    _try_update_selected_keyframe();

    m_dirty = true;
}

void GLCanvas3D::do_rotate(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;
    if (!_allow_sync_in_assemble_view())
        return;
    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
        const ModelObject* obj = m_model->objects[i];
        for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
            if (snapshot_type.empty() && m_selection.get_object_idx() == i) {
                // This means we are flattening this object. In that case pretend
                // that it is not sinking (even if it is), so it is placed on bed
                // later on (whatever is sinking will be left sinking).
                min_zs[{ i, j }] = SINKING_Z_THRESHOLD;
            } else
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();

        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Rotate instances/volumes.
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object != nullptr) {
            if (selection_mode == Selection::Instance) {
                if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                    model_object->instances[instance_idx]->set_assemble_from_transform(v->get_instance_transformation().get_matrix());
                } else {
                    model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
                }
            }
            else if (selection_mode == Selection::Volume) {
                auto cur_mv = model_object->volumes[volume_idx];
                if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                    // BBS: assembly view writes only the per-volume assemble transformation to keep the base volume matrix used by slicing untouched.
                    const Geometry::Transformation &new_assemble = v->get_volume_transformation();
                    if (!cur_mv->is_assemble_initialized()
                        || cur_mv->get_assemble_transformation().get_rotation() != new_assemble.get_rotation()) {
                        cur_mv->set_assemble_transformation(new_assemble);
                        Slic3r::save_object_mesh(*model_object);
                    }
                } else if (cur_mv->get_rotation() != v->get_volume_rotation()) {
                    cur_mv->set_transformation(v->get_volume_transformation());
                    // BBS: backup
                    Slic3r::save_object_mesh(*model_object);
                }
            }
            model_object->invalidate_bounding_box();
        }
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);
    if (m_canvas_type != CanvasAssembleView) {
        // Fixes sinking/flying instances
        for (const std::pair<int, int> &i : done) {
            ModelObject *m = m_model->objects[i.first];

            // BBS: don't call translate if the z is zero
            const double shift_z = m->get_instance_min_z(i.second);
            // leave sinking instances as sinking
            if ((min_zs.find({i.first, i.second})->second >= SINKING_Z_THRESHOLD || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
                const Vec3d shift(0.0, 0.0, -shift_z);
                m_selection.translate(i.first, i.second, shift);
                m->translate_instance(i.second, shift);
                // BBS: notify instance updates to part plater list
                m_selection.notify_instance_update(i.first, i.second);
            }

            wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
        }
    }
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    if (!done.empty())
        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_ROTATED));

    _try_update_selected_keyframe();

    m_dirty = true;
}

void GLCanvas3D::do_scale(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    if (!snapshot_type.empty()) {
        for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
            const ModelObject* obj = m_model->objects[i];
            for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();
            }
        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Rotate instances/volumes
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object != nullptr) {
            if (selection_mode == Selection::Instance) {
                model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
            }
            else if (selection_mode == Selection::Volume) {
                auto cur_mv = model_object->volumes[volume_idx];
                // NOTE: the assembly view has no scale tool, so do_scale only runs on the prepare view.
                // Keeping the prepare-side behavior; the assembly volume's size is kept in sync separately
                // (prepare -> assemble scale sync), so a prepare-side scale still shows up in the assembly view.
                if (cur_mv->get_scaling_factor() != v->get_volume_scaling_factor()) {
                    model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
                    cur_mv->set_transformation(v->get_volume_transformation());
                    // BBS: backup
                    Slic3r::save_object_mesh(*model_object);
                }
            }
            model_object->invalidate_bounding_box();
        }
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);

    // Fixes sinking/flying instances
    for (const std::pair<int, int>& i : done) {
        ModelObject* m = m_model->objects[i.first];

        //BBS: don't call translate if the z is zero
        double shift_z = m->get_instance_min_z(i.second);
        // leave sinking instances as sinking
        const auto min_z_it = min_zs.find({ i.first, i.second });
        const bool was_on_bed = (min_z_it != min_zs.end()) && (min_z_it->second >= SINKING_Z_THRESHOLD);
        if ((was_on_bed || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
            Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            m->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
    }
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();
    //BBS: notify object info update
    wxGetApp().plater()->show_object_info();

    if (!done.empty())
        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_SCALED));

    _try_update_selected_keyframe();

    m_dirty = true;
}

void GLCanvas3D::do_flatten(const Vec3d& normal, const std::string& snapshot_type)
{
    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    m_selection.flattening_rotate(normal);
    do_rotate(""); // avoid taking another snapshot
}

void GLCanvas3D::do_center()
{
    if (m_model == nullptr)
        return;

    m_selection.center();
}

void GLCanvas3D::do_center_plate(const int plate_idx) {
    if (m_model == nullptr)
        return;

    m_selection.center_plate(plate_idx);
}

void GLCanvas3D::do_mirror(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    if (!snapshot_type.empty()) {
        for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
            const ModelObject* obj = m_model->objects[i];
            for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();
            }
        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Mirror instances/volumes
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object != nullptr) {
            if (selection_mode == Selection::Instance)
                model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
            else if (selection_mode == Selection::Volume) {
                if (model_object->volumes[volume_idx]->get_transformation() != v->get_volume_transformation()) {
                    model_object->volumes[volume_idx]->set_transformation(v->get_volume_transformation());
                    // BBS: backup
                    Slic3r::save_object_mesh(*model_object);
                }
            }

            model_object->invalidate_bounding_box();
        }
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);

    // Fixes sinking/flying instances
    for (const std::pair<int, int>& i : done) {
        ModelObject* m = m_model->objects[i.first];

        //BBS: don't call translate if the z is zero
        double shift_z = m->get_instance_min_z(i.second);
        // leave sinking instances as sinking
        if ((min_zs.empty() || min_zs.find({ i.first, i.second })->second >= SINKING_Z_THRESHOLD || shift_z > SINKING_Z_THRESHOLD)&&(shift_z != 0.0f)) {
            Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            m->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));

        //BBS: notify instance updates to part plater list
        PartPlateList &plate_list = wxGetApp().plater()->get_partplate_list();
        plate_list.notify_instance_update(i.first, i.second);

        //BBS: nofity object list to update
        wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();
    }
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));

    m_dirty = true;
}

void GLCanvas3D::update_gizmos_on_off_state()
{
    set_as_dirty();
    m_gizmos.update_data();
    m_gizmos.refresh_on_off_state();
}

void GLCanvas3D::handle_sidebar_focus_event(const std::string& opt_key, bool focus_on)
{
    m_sidebar_field = focus_on ? opt_key : "";

    //BBS: this event was sent from gizmo now, no need to clear gizmo
    //if (!m_sidebar_field.empty())
    //    m_gizmos.reset_all_states();

    m_dirty = true;
}

void GLCanvas3D::handle_layers_data_focus_event(const t_layer_height_range range, const EditorType type)
{
    std::string field = "layer_" + std::to_string(type) + "_" + std::to_string(range.first) + "_" + std::to_string(range.second);
    m_gizmos.reset_all_states();
    handle_sidebar_focus_event(field, true);
}

void GLCanvas3D::update_ui_from_settings()
{
    m_dirty = true;

#if __APPLE__
    // Update OpenGL scaling on OSX after the user toggled the "use_retina_opengl" settings in Preferences dialog.
    const float orig_scaling = m_retina_helper->get_scale_factor();

    const bool use_retina = true;
    BOOST_LOG_TRIVIAL(debug) << "GLCanvas3D: Use Retina OpenGL: " << use_retina;
    m_retina_helper->set_use_retina(use_retina);
    const float new_scaling = m_retina_helper->get_scale_factor();

    if (new_scaling != orig_scaling) {
        BOOST_LOG_TRIVIAL(debug) << "GLCanvas3D: Scaling factor: " << new_scaling;

        Camera& camera = get_active_camera();
        camera.set_zoom(camera.get_zoom() * new_scaling / orig_scaling);
        _refresh_if_shown_on_screen();
    }
#endif // ENABLE_RETINA_GL
}

// BBS: add partplate logic
GLCanvas3D::WipeTowerInfo GLCanvas3D::get_wipe_tower_info(int plate_idx) const
{
    WipeTowerInfo wti;

    for (const GLVolume* vol : m_volumes.volumes) {
        if (vol->is_wipe_tower && vol->object_idx() - 1000 == plate_idx) {
            DynamicPrintConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
            wti.m_pos = Vec2d(proj_cfg.opt<ConfigOptionFloats>("wipe_tower_x")->get_at(plate_idx),
                              proj_cfg.opt<ConfigOptionFloats>("wipe_tower_y")->get_at(plate_idx));
            // BBS: don't support rotation
            //wti.m_rotation = (M_PI/180.) * proj_cfg->opt_float("wipe_tower_rotation_angle");

            auto& preset = wxGetApp().preset_bundle->prints.get_edited_preset();
            float wt_brim_width = preset.config.opt_float("prime_tower_brim_width");

            const BoundingBoxf3& bb = vol->bounding_box();
            if (wt_brim_width < 0) wt_brim_width = WipeTower::get_auto_brim_by_height((float)bb.max.z());
            // Use the same footprint helper as the no-GLVolume estimate path, so both
            // agree on the tower's occupied geometry for a given wall size + brim.
            const Vec2d wall_size = to_2d(bb.max) - to_2d(bb.min);
            wti.m_bb = wipe_tower_nest_footprint(wall_size.x(), wall_size.y(), (double) wt_brim_width);
            wti.m_bb.translate(to_2d(bb.min));

            // BBS: the wipe tower pos might be outside bed
            PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);
            Vec2d plate_size = plate->get_size();
            wti.m_pos.x() = std::clamp(wti.m_pos.x(), 0.0, plate_size(0) - wti.m_bb.size().x());
            wti.m_pos.y() = std::clamp(wti.m_pos.y(), 0.0, plate_size(1) - wti.m_bb.size().y());

            // BBS: add partplate logic
            wti.m_plate_idx = plate_idx;
            break;
        }
    }

    return wti;
}

Linef3 GLCanvas3D::mouse_ray(const Point& mouse_pos)
{
    float z0 = 0.0f;
    float z1 = 1.0f;
    const Camera& camera = get_active_camera();
    return Linef3(_mouse_to_3d(camera, mouse_pos, &z0), _mouse_to_3d(camera, mouse_pos, &z1));
}

double GLCanvas3D::get_size_proportional_to_max_bed_size(double factor) const
{
    const BoundingBoxf& bbox = m_bed.build_volume().bounding_volume2d();
    return factor * std::max(bbox.size()[0], bbox.size()[1]);
}

//BBS
std::vector<Vec2f> GLCanvas3D::get_empty_cells(const Vec2f start_point, const Vec2f step)
{
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    BoundingBoxf3 build_volume = plate->get_build_volume();
    Vec2d vmin(build_volume.min.x(), build_volume.min.y()), vmax(build_volume.max.x(), build_volume.max.y());
    BoundingBoxf bbox(vmin, vmax);
    std::vector<Vec2f> cells;
    auto min_x = start_point.x() - step(0) * int((start_point.x() - bbox.min.x()) / step(0));
    auto min_y = start_point.y() - step(1) * int((start_point.y() - bbox.min.y()) / step(1));
    for (float x = min_x; x < bbox.max.x() - step(0) / 2; x += step(0))
        for (float y = min_y; y < bbox.max.y() - step(1) / 2; y += step(1))
        {
            cells.emplace_back(x, y);
        }
    for (size_t i = 0; i < m_model->objects.size(); ++i) {
        ModelObject* model_object = m_model->objects[i];
        auto id = model_object->id().id;
        ModelInstance* model_instance0 = model_object->instances.front();
        Geometry::Transformation temp(model_instance0->get_transformation());
        temp.set_offset(Vec3d(0.0, 0.0, model_instance0->get_offset().z()));
        Polygon hull_2d = model_object->convex_hull_2d(temp.get_matrix());
        if (hull_2d.empty())
            continue;

        const auto& instances = model_object->instances;
        double rotation_z0 = instances.front()->get_rotation().z();
        for (const auto& instance : instances) {
            Geometry::Transformation transformation;
            const Vec3d& offset = instance->get_offset();
            transformation.set_offset({ scale_(offset.x()), scale_(offset.y()), 0.0 });
            transformation.set_rotation({0, 0, instance->get_rotation().z() - rotation_z0});
            const Transform3d& trafo = transformation.get_matrix();
            Polygon inst_hull_2d = hull_2d.transform(trafo);

            for (auto it = cells.begin(); it != cells.end(); )
            {
                if (inst_hull_2d.contains(Point(scale_(it->x()), scale_(it->y()))))
                    it = cells.erase(it);
                else
                    it++;
            }
        }
    }

    Vec2f start = start_point;
    if (start_point(0) < 0 && start_point(1) < 0) {
        start(0) = bbox.center()(0);
        start(1) = bbox.center()(1);
    }
    std::sort(cells.begin(), cells.end(), [start](const Vec2f& cell1, const Vec2f& cell2) {return (cell1 - start).norm() < (cell2 - start).norm(); });
    return cells;
}

Vec2f GLCanvas3D::get_nearest_empty_cell(const Vec2f start_point, const Vec2f step)
{
    std::vector<Vec2f> empty_cells = get_empty_cells(start_point, step);
    if (!empty_cells.empty())
        return empty_cells.front();
    else {
        double offset = get_size_proportional_to_max_bed_size(0.05);
        return { start_point(0) + offset, start_point(1) + offset };
    }
}

void GLCanvas3D::set_cursor(ECursorType type)
{
    if ((m_canvas != nullptr) && (m_cursor_type != type))
    {
        switch (type)
        {
        case Standard: { m_canvas->SetCursor(*wxSTANDARD_CURSOR); break; }
        case Cross: { m_canvas->SetCursor(*wxCROSS_CURSOR); break; }
        case Hand: { m_canvas->SetCursor(wxCursor(wxCURSOR_HAND)); break; }
        case Move: { m_canvas->SetCursor(wxCursor(wxCURSOR_SIZING)); break; }
        case ResizeNWSE: { m_canvas->SetCursor(wxCursor(wxCURSOR_SIZENWSE)); break; }
        case ResizeNESW: { m_canvas->SetCursor(wxCursor(wxCURSOR_SIZENESW)); break; }
        }

        m_cursor_type = type;
    }
}

void GLCanvas3D::msw_rescale()
{
}

bool GLCanvas3D::has_toolpaths_to_export() const
{
    const auto& t_gcode_viewer = get_gcode_viewer();
    return t_gcode_viewer.can_export_toolpaths();
}

void GLCanvas3D::export_toolpaths_to_obj(const char* filename) const
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.export_toolpaths_to_obj(filename);
}

void GLCanvas3D::mouse_up_cleanup()
{
    m_moving = false;
    m_mouse.drag.move_volume_idx = -1;
    m_mouse.set_start_position_3D_as_invalid();
    m_mouse.set_start_position_2D_as_invalid();
    m_mouse.drag.orbit_start.reset();
    m_mouse.drag.orbit_target.reset();
    m_mouse.dragging = false;
    m_mouse.rotating = false;
    m_mouse.panning = false;
    m_mouse.ignore_left_up = false;
    m_mouse.ignore_right_up = false;
    m_dirty = true;

    if (m_canvas->HasCapture())
        m_canvas->ReleaseMouse();
}

bool GLCanvas3D::can_sequential_clearance_show_in_gizmo() {
    switch (m_gizmos.get_current_type()) {
    case GLGizmosManager::EType::Move:
    case GLGizmosManager::EType::Scale:
    case GLGizmosManager::EType::Rotate: {
        return true;
    }
    }
    return false;
}

void GLCanvas3D::update_sequential_clearance()
{
    if (current_printer_technology() != ptFFF || (fff_print()->config().print_sequence == PrintSequence::ByLayer))
        return;

    if (m_gizmos.is_dragging())
        return;

    // collects instance transformations from volumes
    // first define temporary cache
    unsigned int instances_count = 0;
    std::vector<std::vector<std::optional<Geometry::Transformation>>> instance_transforms;
    for (size_t obj = 0; obj < m_model->objects.size(); ++obj) {
        instance_transforms.emplace_back(std::vector<std::optional<Geometry::Transformation>>());
        const ModelObject* model_object = m_model->objects[obj];
        for (size_t i = 0; i < model_object->instances.size(); ++i) {
            instance_transforms[obj].emplace_back(std::optional<Geometry::Transformation>());
            ++instances_count;
        }
    }

    //if (instances_count == 1)
    //    return;

    // second fill temporary cache with data from volumes
    for (const GLVolume* v : m_volumes.volumes) {
        if (v->is_modifier || v->is_wipe_tower)
            continue;

        auto& transform = instance_transforms[v->object_idx()][v->instance_idx()];
        if (!transform.has_value())
            transform = v->get_instance_transformation();
    }

    // calculates objects 2d hulls (see also: Print::sequential_print_horizontal_clearance_valid())
    // this is done only the first time this method is called while moving the mouse,
    // the results are then cached for following displacements
    if (m_sequential_print_clearance_first_displacement) {
        m_sequential_print_clearance.m_hull_2d_cache.clear();
        bool all_objects_are_short = fff_print()->is_all_objects_are_short();
        float shrink_factor;
        if (all_objects_are_short)
            shrink_factor = scale_(0.5 * MAX_OUTER_NOZZLE_RADIUS - 0.1);
        else
            shrink_factor = static_cast<float>(scale_(0.5 * fff_print()->config().extruder_clearance_max_radius.value - EPSILON));

        if (fff_print()->is_sequential_print()) {
            float skirt_extra = get_real_skirt_dist(fff_print()->config(), fff_print()->skirt_flow());
            shrink_factor += scale_(0.5f * skirt_extra);
            shrink_factor = std::max(shrink_factor, static_cast<float>(scale_(skirt_extra)));
        }

        double mitter_limit = scale_(0.1);
        m_sequential_print_clearance.m_hull_2d_cache.reserve(m_model->objects.size());
        for (size_t i = 0; i < m_model->objects.size(); ++i) {
            ModelObject* model_object = m_model->objects[i];
            ModelInstance* model_instance0 = model_object->instances.front();
            Geometry::Transformation temp(model_instance0->get_transformation());
            temp.set_offset(Vec3d(0.0, 0.0, model_instance0->get_offset().z()));
            Polygon hull_no_offset = model_object->convex_hull_2d(temp.get_matrix());
            auto tmp = offset(hull_no_offset,
                // Shrink the extruder_clearance_max_radius a tiny bit, so that if the object arrangement algorithm placed the objects
                // exactly by satisfying the extruder_clearance_max_radius, this test will not trigger collision.
                shrink_factor,
                jtRound, mitter_limit);
            Polygon hull_2d = !tmp.empty() ? tmp.front() : hull_no_offset;// tmp may be empty due to clipper's bug, see STUDIO-2452

            Pointf3s& cache_hull_2d = m_sequential_print_clearance.m_hull_2d_cache.emplace_back(Pointf3s());
            cache_hull_2d.reserve(hull_2d.points.size());
            for (const Point& p : hull_2d.points) {
                cache_hull_2d.emplace_back(unscale<double>(p.x()), unscale<double>(p.y()), 0.0);
            }
        }
        m_sequential_print_clearance_first_displacement = false;
    }

    // calculates instances 2d hulls (see also: Print::sequential_print_horizontal_clearance_valid())
    //BBS: add the height logic
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    Polygons polygons;
    std::vector<std::pair<Polygon, float>> height_polygons;
    polygons.reserve(instances_count);
    height_polygons.reserve(instances_count);
    std::vector<struct height_info> convex_and_bounding_boxes;
    struct height_info
    {
        double         instance_height;
        BoundingBox    bounding_box;
        Polygon        hull_polygon;
    };
    for (size_t i = 0; i < instance_transforms.size(); ++i) {
        const auto& instances = instance_transforms[i];
        double rotation_z0 = instances.front()->get_rotation().z();
        int index = 0;
        for (const auto& instance : instances) {
            Geometry::Transformation transformation;
            const Vec3d& offset = instance->get_offset();
            transformation.set_offset({ offset.x(), offset.y(), 0.0 });
            transformation.set_rotation({0, 0, instance->get_rotation().z() - rotation_z0});
            const Transform3d& trafo = transformation.get_matrix();
            const Pointf3s& hull_2d = m_sequential_print_clearance.m_hull_2d_cache[i];
            Points inst_pts;
            inst_pts.reserve(hull_2d.size());
            for (size_t j = 0; j < hull_2d.size(); ++j) {
                const Vec3d p = trafo * hull_2d[j];
                inst_pts.emplace_back(scaled<double>(p.x()), scaled<double>(p.y()));
            }
            Polygon convex_hull(std::move(inst_pts));
            BoundingBox bouding_box = convex_hull.bounding_box();
            BoundingBox plate_bb = plate->get_bounding_box_crd();
            double instance_height = m_model->objects[i]->get_instance_max_z(index++);
            //skip the object for not current plate
            if (!plate_bb.overlap(bouding_box))
                continue;
            convex_and_bounding_boxes.push_back({instance_height, bouding_box, convex_hull});
            polygons.emplace_back(std::move(convex_hull));
        }
    }

    //sort the print instance
    std::sort(convex_and_bounding_boxes.begin(), convex_and_bounding_boxes.end(),
        [](auto &l, auto &r) {
            auto ly1 = l.bounding_box.min.y();
            auto ly2 = l.bounding_box.max.y();
            auto ry1 = r.bounding_box.min.y();
            auto ry2 = r.bounding_box.max.y();
            auto inter_min = std::max(ly1, ry1);
            auto inter_max = std::min(ly2, ry2);
            auto lx = l.bounding_box.min.x();
            auto rx = r.bounding_box.min.x();
            if (inter_max - inter_min > 0)
                return (lx < rx) || ((lx == rx)&&(ly1 < ry1));
            else
                return (ly1 < ry1);
        });

    /*bool has_interlaced_objects = false;
    for (int k = 0; k < bounding_box_count; k++)
    {
        Polygon& convex = convex_and_bounding_boxes[k].hull_polygon;
        BoundingBox& bbox = convex_and_bounding_boxes[k].bounding_box;
        auto iy1 = bbox.min.y();
        auto iy2 = bbox.max.y();

        for (int i = k+1; i < bounding_box_count; i++)
        {
            Polygon&     next_convex = convex_and_bounding_boxes[i].hull_polygon;
            BoundingBox& next_bbox   = convex_and_bounding_boxes[i].bounding_box;
            auto py1 = next_bbox.min.y();
            auto py2 = next_bbox.max.y();
            auto inter_min = std::max(iy1, py1); // min y of intersection
            auto inter_max = std::min(iy2, py2); // max y of intersection. length=max_y-min_y>0 means intersection exists
            if (inter_max - inter_min > 0) {
                has_interlaced_objects = true;
                break;
            }
        }
        if (has_interlaced_objects)
            break;
    }*/

    int bounding_box_count = convex_and_bounding_boxes.size();
    double printable_height = fff_print()->config().printable_height;
    double hc1 = fff_print()->config().extruder_clearance_height_to_lid;
    double hc2 = fff_print()->config().extruder_clearance_height_to_rod;
    for (int k = 0; k < bounding_box_count; k++)
    {
        Polygon& convex = convex_and_bounding_boxes[k].hull_polygon;
        BoundingBox& bbox = convex_and_bounding_boxes[k].bounding_box;
        auto iy1 = bbox.min.y();
        auto iy2 = bbox.max.y();
        double height = (k == (bounding_box_count - 1))?printable_height:hc1;

        /*if (has_interlaced_objects) {
            if ((k < (bounding_box_count - 1)) && (convex_and_bounding_boxes[k].instance_height > hc2)) {
                height_polygons.emplace_back(std::make_pair(convex, hc2));
            }
        }
        else {
            if ((k < (bounding_box_count - 1)) && (convex_and_bounding_boxes[k].instance_height > hc1)) {
                height_polygons.emplace_back(std::make_pair(convex, hc1));
            }
        }*/

        for (int i = k+1; i < bounding_box_count; i++)
        {
            Polygon&     next_convex = convex_and_bounding_boxes[i].hull_polygon;
            BoundingBox& next_bbox   = convex_and_bounding_boxes[i].bounding_box;
            auto py1 = next_bbox.min.y();
            auto py2 = next_bbox.max.y();
            auto inter_min = std::max(iy1, py1); // min y of intersection
            auto inter_max = std::min(iy2, py2); // max y of intersection. length=max_y-min_y>0 means intersection exists
            if (inter_max - inter_min > 0) {
                height = hc2;
                break;
            }
        }
        if (height < convex_and_bounding_boxes[k].instance_height)
            height_polygons.emplace_back(std::make_pair(convex, height));
    }

    // sends instances 2d hulls to be rendered
    set_sequential_print_clearance_visible(true);
    set_sequential_print_clearance_render_fill(false);
    set_sequential_print_clearance_polygons(polygons, height_polygons);
}

// Live preview of the compacted prime tower clearance, the by-layer counterpart of
// update_sequential_clearance(). Called while the user drags a volume / gizmo; idle visibility
// matches sequential print (hidden when valid, filled when Print::validate reports a collision).
// Print::compacted_wipe_tower_clearance_valid() answers the same question authoritatively, but it
// reads the tower position from the config, which only catches up once do_move() writes it back on
// mouse release. Recomputing from the volumes here is what makes the keep-out zone follow the tower
// while it is still under the cursor.
void GLCanvas3D::update_compacted_wipe_tower_clearance()
{
    if (current_printer_technology() != ptFFF)
        return;
    const Print *print = fff_print();
    if (print == nullptr)
        return;
    const PrintConfig &config = print->config();
    if (config.print_sequence != PrintSequence::ByLayer || ! wipe_tower_sparse_layers_skipped(config) || ! print->has_wipe_tower())
        return;

    PartPlateList &plate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate     *plate      = plate_list.get_curr_plate();
    if (plate == nullptr)
        return;
    const int plate_id = plate_list.get_curr_plate_index();

    // Once the tower has been generated the scene shows its real mesh with the brim merged in
    // (load_real_wipe_tower_preview), otherwise it is a bare estimated cube with no brim at all
    // (load_wipe_tower_preview). Only the latter needs the brim added here. reload_scene picks between
    // the two on exactly this condition. The brim width comes from WipeTowerData, the same source
    // load_wipe_tower_preview() sizes the box from, so the zone cannot be padded against a brim the
    // preview was not built with.
    const bool   preview_carries_brim = print->is_step_done(psWipeTower) && print->wipe_tower_data().wipe_tower_mesh_data.has_value();
    const double brim                 = preview_carries_brim ? 0. : double(print->wipe_tower_data(print->extruders().size()).brim_width);
    const double padding              = compacted_tower_footprint_padding(config, brim);

    // Tower footprint straight from the volume the user sees, so that dragging either the tower or an
    // object updates the zone on the very next frame.
    Polygon tower_footprint;
    for (const GLVolume *v : m_volumes.volumes) {
        if (! v->is_wipe_tower || v->object_idx() - 1000 != plate_id)
            continue;
        const BoundingBoxf3 bbox = v->transformed_convex_hull_bounding_box();
        tower_footprint = Polygon({ Point(scale_(bbox.min.x() - padding), scale_(bbox.min.y() - padding)),
                                    Point(scale_(bbox.max.x() + padding), scale_(bbox.min.y() - padding)),
                                    Point(scale_(bbox.max.x() + padding), scale_(bbox.max.y() + padding)),
                                    Point(scale_(bbox.min.x() - padding), scale_(bbox.max.y() + padding)) });
        break;
    }

    const CompactedTowerZone zone = compacted_wipe_tower_zone(config, tower_footprint);
    if (zone.empty()) {
        reset_sequential_print_clearance();
        return;
    }

    // While dragging, outline every on-plate instance next to the tower ring, the way sequential print
    // outlines every object. Both carry half of the clearance, so the two outlines meeting is precisely
    // the moment that object goes over its limit - which is what makes the pair worth drawing at all.
    // The tier is per object, so a short object gets the narrow nozzle outline rather than the wide
    // body one it is not subject to; without that, a 3 mm object parked beside the tower would be drawn
    // deep inside the keep-out ring while passing the check. Only the instances that already exceed
    // allowed_rise also get a height limit plane.
    Polygons                               outlines;
    std::vector<std::pair<Polygon, float>> height_polygons;
    bool                                   body_tier_used = false;
    const BoundingBox                      plate_bb       = plate->get_bounding_box_crd();
    for (const ModelObject *model_object : m_model->objects) {
        for (size_t i = 0; i < model_object->instances.size(); ++i) {
            Geometry::Transformation trafo(model_object->instances[i]->get_transformation());
            const Vec3d              offset = trafo.get_offset();
            trafo.set_offset(Vec3d(offset.x(), offset.y(), 0.0));
            const Polygon inst_hull = model_object->convex_hull_2d(trafo.get_matrix());
            if (inst_hull.points.empty() || ! plate_bb.overlap(inst_hull.bounding_box()))
                continue;

            // Same tiers and the same rise measured from the plate as
            // Print::compacted_wipe_tower_clearance_valid(), so that the preview and the validation
            // that follows it 500 ms later never contradict each other.
            const double                  object_top = model_object->get_instance_max_z(i);
            const CompactedTowerClearance clearance  = compacted_wipe_tower_clearance(config, zone, inst_hull, object_top);
            body_tier_used                           = body_tier_used || compacted_tower_body_tier(clearance);

            const Polygon outline = compacted_wipe_tower_offender_outline(inst_hull, clearance.body_clearance);
            outlines.emplace_back(outline);
            if (object_top <= clearance.allowed_rise + EPSILON)
                continue;
            height_polygons.emplace_back(outline, float(clearance.allowed_rise));
        }
    }

    Polygons polygons = compacted_wipe_tower_rings(zone, body_tier_used);
    append(polygons, outlines);

    set_sequential_print_clearance_visible(true);
    set_sequential_print_clearance_render_fill(false);
    set_sequential_print_clearance_polygons(polygons, height_polygons);
}

bool GLCanvas3D::is_object_sinking(int object_idx) const
{
    for (const GLVolume* v : m_volumes.volumes) {
        if (v->object_idx() == object_idx && (v->is_sinking() || (!v->is_modifier && v->is_below_printbed())))
            return true;
    }
    return false;
}

void GLCanvas3D::apply_retina_scale(Vec2d &screen_coordinate) const
{
#if ENABLE_RETINA_GL
    double scale = static_cast<double>(m_retina_helper->get_scale_factor());
    screen_coordinate *= scale;
#endif // ENABLE_RETINA_GL}
}

bool GLCanvas3D::_is_shown_on_screen() const
{
    return (m_canvas != nullptr) ? m_canvas->IsShownOnScreen() : false;
}

// Getter for the const char*[]
static bool string_getter(const bool is_undo, int idx, const char** out_text)
{
    return wxGetApp().plater()->undo_redo_string_getter(is_undo, idx, out_text);
}

// Getter for the const char*[] for the search list
static bool search_string_getter(int idx, const char** label, const char** tooltip)
{
    return wxGetApp().plater()->search_string_getter(idx, label, tooltip);
}

//BBS: GUI refactor: adjust main toolbar position
bool GLCanvas3D::_render_orient_menu(float left, float right, float bottom, float top)
{
    ImGuiWrapper* imgui = wxGetApp().imgui();

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());
    //BBS: GUI refactor: move main toolbar to the right
    //original use center as {0.0}, and top is (canvas_h/2), bottom is (-canvas_h/2), also plus inv_camera
    //now change to left_up as {0,0}, and top is 0, bottom is canvas_h
#if BBS_TOOLBAR_ON_TOP
    const float x = left * float(get_active_camera().get_zoom()) + 0.5f * canvas_w;
    ImGuiWrapper::push_toolbar_style(get_scale());
    float main_toolbar_height = 0.0f;
    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        main_toolbar_height = p_main_toolbar->get_height();
    }
    imgui->set_next_window_pos(x, main_toolbar_height, ImGuiCond_Always, 0.5f, 0.0f);
#else
    float main_toolbar_width = 0.0f;
    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        main_toolbar_width = p_main_toolbar->get_width();
    }
    const float x = canvas_w - main_toolbar_width;
    const float y = 0.5f * canvas_h - top * float(get_active_camera().get_zoom());
    imgui->set_next_window_pos(x, y, ImGuiCond_Always, 1.0f, 0.0f);
#endif

    imgui->begin(_L("Auto Orientation options"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);

    OrientSettings settings = get_orient_settings();
    OrientSettings& settings_out = get_orient_settings();

    auto& appcfg = wxGetApp().app_config;
    PrinterTechnology ptech = current_printer_technology();

    bool settings_changed = false;
    float angle_min = 45.f;
    std::string angle_key = "overhang_angle", rot_key = "enable_rotation";
    std::string key_min_area = "min_area";
    std::string postfix = "_fff";

    if (ptech == ptSLA) {
        angle_min = 45.f;
        postfix = "_sla";
    }


    angle_key += postfix;
    rot_key += postfix;

    //if (imgui->slider_float(_L("Overhang Angle"), &settings.overhang_angle, angle_min, 90.0f, "%5.2f") || angle_min > settings.overhang_angle) {
    //    settings.overhang_angle = std::max(angle_min, settings.overhang_angle);
    //    settings_out.overhang_angle = settings.overhang_angle;
    //    appcfg->set("orient", angle_key, std::to_string(settings_out.overhang_angle));
    //    settings_changed = true;
    //}

    if (imgui->checkbox(_L("Enable rotation"), settings.enable_rotation)) {
        settings_out.enable_rotation = settings.enable_rotation;
        appcfg->set("orient", rot_key, settings_out.enable_rotation ? "1" : "0");
        settings_changed = true;
    }

    if (imgui->checkbox(_L("Optimize support interface area"), settings.min_area)) {
        settings_out.min_area = settings.min_area;
        appcfg->set("orient", key_min_area, settings_out.min_area ? "1" : "0");
        settings_changed = true;
    }

    ImGui::Separator();

    if (imgui->button(_L("Orient"))) {
        wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
        wxGetApp().plater()->orient();
    }

    ImGui::SameLine();

    if (imgui->button(_L("Reset"))) {
        settings_out = OrientSettings{};
        settings_out.overhang_angle = 60.f;
        appcfg->set("orient", angle_key, std::to_string(settings_out.overhang_angle));
        appcfg->set("orient", rot_key, settings_out.enable_rotation ? "1" : "0");
        appcfg->set("orient", key_min_area, settings_out.min_area? "1" : "0");
        settings_changed = true;
    }

    imgui->end();
    ImGuiWrapper::pop_toolbar_style();
    return settings_changed;
}

//BBS: GUI refactor: adjust main toolbar position
bool GLCanvas3D::_render_arrange_menu(float left, float toolbar_height)
{
    ImGuiWrapper *imgui = wxGetApp().imgui();

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());
    //BBS: GUI refactor: move main toolbar to the right
    //original use center as {0.0}, and top is (canvas_h/2), bottom is (-canvas_h/2), also plus inv_camera
    //now change to left_up as {0,0}, and top is 0, bottom is canvas_h
#if BBS_TOOLBAR_ON_TOP
    float zoom = (float)get_active_camera().get_zoom();
    const float x = 0.5 * canvas_w + left * zoom;
    imgui->set_next_window_pos(x, toolbar_height, ImGuiCond_Always, 0.0f, 0.0f);

#else
    float main_toolbar_width = 0.0f;
    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        main_toolbar_width = p_main_toolbar->get_width();
    }
    const float x = canvas_w - main_toolbar_width;
    const float y = 0.5f * canvas_h - top * float(get_active_camera().get_zoom());
    imgui->set_next_window_pos(x, y, ImGuiCond_Always, 1.0f, 0.0f);
#endif

    //BBS
    ImGuiWrapper::push_toolbar_style(get_scale());

    imgui->begin(_L("Arrange options"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    ArrangeSettings settings = get_arrange_settings();
    ArrangeSettings &settings_out = get_arrange_settings();
    const float slider_icon_width = imgui->get_slider_icon_size().x;
    const float cursor_slider_left = imgui->calc_text_size(_L("Spacing")).x + imgui->scaled(1.5f);
    const float minimal_slider_width = imgui->scaled(4.f);
    float window_width  = minimal_slider_width + 2 * slider_icon_width;
    auto &appcfg = wxGetApp().app_config;
    PrinterTechnology ptech = current_printer_technology();

    bool settings_changed = false;
    float dist_min = 0.f;  // 0 means auto
    std::string dist_key = "min_object_distance", rot_key = "enable_rotation";
    std::string bed_shrink_x_key = "bed_shrink_x", bed_shrink_y_key = "bed_shrink_y";
    std::string multi_material_key = "allow_multi_materials_on_same_plate";
    std::string avoid_extrusion_key = "avoid_extrusion_cali_region";
    std::string align_to_y_axis_key = "align_to_y_axis";
    std::string save_svg_key        = "save_svg";
    std::string postfix             = settings.postfix;
    //BBS:
    bool seq_print = settings.is_seq_print;

    dist_key += postfix;
    rot_key  += postfix;
    bed_shrink_x_key += postfix;
    bed_shrink_y_key += postfix;

    ImGui::AlignTextToFramePadding();
    imgui->text(_L("Spacing"));
    ImGui::SameLine(1.2 * cursor_slider_left);
    ImGui::PushItemWidth(window_width - slider_icon_width);
    bool b_Spacing = imgui->bbl_slider_float_style("##Spacing", &settings.distance, dist_min, 100.0f, "%5.2f") || dist_min > settings.distance;
    ImGui::SameLine(window_width - slider_icon_width + 1.3 * cursor_slider_left);
    ImGui::PushItemWidth(1.5 * slider_icon_width);
    bool b_spacing_input = ImGui::BBLDragFloat("##spacing_input", &settings.distance, 0.05f, 0.0f, 0.0f, "%.2f");
    if (b_Spacing || b_spacing_input)
    {
        settings.distance = std::max(dist_min, settings.distance);
        settings_out.distance = settings.distance;
        appcfg->set("arrange", dist_key.c_str(), float_to_string_decimal_point(settings_out.distance));
        settings_changed = true;
    }
    imgui->text(_L("0 means auto spacing."));

    ImGui::Separator();
#if !BBL_RELEASE_TO_PUBLIC
    if (imgui->bbl_checkbox(_L("Save SVG"), settings.save_svg)) {
        settings_out.save_svg = settings.save_svg;
        appcfg->set("arrange", save_svg_key.c_str(), settings_out.save_svg ? "1" : "0");
        settings_changed = true;
    }
#endif
    if (imgui->bbl_checkbox(_L("Auto rotate for arrangement"), settings.enable_rotation)) {
        settings_out.enable_rotation = settings.enable_rotation;
        appcfg->set("arrange", rot_key.c_str(), settings_out.enable_rotation? "1" : "0");
        settings_changed = true;
    }

    if (imgui->bbl_checkbox(_L("Allow multiple materials on same plate"), settings.allow_multi_materials_on_same_plate)) {
        settings_out.allow_multi_materials_on_same_plate = settings.allow_multi_materials_on_same_plate;
        appcfg->set("arrange", multi_material_key.c_str(), settings_out.allow_multi_materials_on_same_plate ? "1" : "0");
        settings_changed = true;
    }

    // only show this option if the printer has micro Lidar and can do first layer scan
    DynamicPrintConfig &current_config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto                op             = current_config.option("scan_first_layer");
    if (op && op->getBool()) {
        if (imgui->bbl_checkbox(_L("Avoid extrusion calibration region"), settings.avoid_extrusion_cali_region)) {
            settings_out.avoid_extrusion_cali_region = settings.avoid_extrusion_cali_region;
            appcfg->set("arrange", avoid_extrusion_key.c_str(), settings_out.avoid_extrusion_cali_region ? "1" : "0");
            settings_changed = true;
        }
    } else {
        settings_out.avoid_extrusion_cali_region = false;
    }

    // Align to Y axis. Only enable this option when auto rotation not enabled
    {
        if (settings_out.enable_rotation) {  // do not allow align to Y axis if rotation is enabled
            imgui->disabled_begin(true);
            settings_out.align_to_y_axis = false;
        }

        if (imgui->bbl_checkbox(_L("Align to Y axis"), settings.align_to_y_axis)) {
            settings_out.align_to_y_axis = settings.align_to_y_axis;
            appcfg->set("arrange", align_to_y_axis_key, settings_out.align_to_y_axis ? "1" : "0");
            settings_changed = true;
        }

        if (settings_out.enable_rotation == true) { imgui->disabled_end(); }
    }

    ImGui::Separator();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(15.0f, 10.0f));
    if (imgui->button(_L("Arrange"))) {
        wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
        wxGetApp().plater()->arrange();
    }

    ImGui::SameLine();

    if (imgui->button(_L("Reset"))) {
        settings_out.reset();
        //BBS: add specific arrange settings
        if (seq_print) settings_out.is_seq_print = true;

        if (auto printer_structure_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnum<PrinterStructure>>("printer_structure")) {
            settings_out.align_to_y_axis = (printer_structure_opt->value == PrinterStructure::psI3);
        }
        else
            settings_out.align_to_y_axis = false;

        appcfg->set("arrange", dist_key, float_to_string_decimal_point(settings_out.distance));
        appcfg->set("arrange", rot_key, settings_out.enable_rotation ? "1" : "0");
        appcfg->set("arrange", align_to_y_axis_key, settings_out.align_to_y_axis ? "1" : "0");
        settings_changed = true;
    }
    ImGui::PopStyleVar(1);
    imgui->end();

    //BBS
    ImGuiWrapper::pop_toolbar_style();

    return settings_changed;
}

static float       identityMatrix[16]   = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f};
static const float cameraProjection[16] = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f};
void GLCanvas3D::_render_3d_navigator()
{
    const bool is_assembly_nav = (m_canvas_type == ECanvasType::CanvasAssembleView) && m_assembly_steps;
    // During play/export the navigator is hidden, but keep the last published
    // rect. Clearing it here would leave nav_h=0 for the first frame after
    // pause (assembly UI renders before the navigator republishes), letting
    // the Assembly Structure panel grow over the play bar — seen on macOS 26.
    if (is_assembly_play_or_export_mode())
        return;
    if (is_assembly_nav)
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::Navigator, ImVec2(0, 0), ImVec2(0, 0));
    if (!wxGetApp().show_3d_navigator()) {
        return;
    }
    if (!can_show_3d_navigator()) {
        return;
    }
    ImGuizmo::BeginFrame();
    ImGuizmo::AllowAxisFlip(false);

    auto &style                                = ImGuizmo::GetStyle();
    style.Colors[ImGuizmo::COLOR::DIRECTION_X] = ImGuiWrapper::to_ImVec4(ColorRGBA::Y());
    style.Colors[ImGuizmo::COLOR::DIRECTION_Y] = ImGuiWrapper::to_ImVec4(ColorRGBA::Z());
    style.Colors[ImGuizmo::COLOR::DIRECTION_Z] = ImGuiWrapper::to_ImVec4(ColorRGBA::X());
    style.Colors[ImGuizmo::COLOR::TEXT]        = m_is_dark ? ImVec4(224 / 255.f, 224 / 255.f, 224 / 255.f, 1.f) : ImVec4(.2f, .2f, .2f, 1.0f);
    style.Colors[ImGuizmo::COLOR::FACE]        = m_is_dark ? ImVec4(0.23f, 0.23f, 0.23f, 1.f) : ImVec4(0.77f, 0.77f, 0.77f, 1);
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_X], "y");
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_Y], "z");
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_Z], "x");
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_FRONT], _utf8("Front").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_BACK], _utf8("Back").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_TOP], _utf8("Top").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_BOTTOM], _utf8("Bottom").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_LEFT], _CTX_utf8(L_CONTEXT("Left", "Camera"), "Camera").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_RIGHT], _CTX_utf8(L_CONTEXT("Right", "Camera"), "Camera").c_str());

    float sc = get_scale();
#ifdef WIN32
    const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
    sc *= (float) dpi / (float) DPI_DEFAULT;
#endif // WIN32
    style.ViewCubeRotateRadPerPx = get_rotate_rad_per_px(sc);

    const ImGuiIO &io                 = ImGui::GetIO();
    const float    viewManipulateLeft = 0;
    const float    viewManipulateTop  = io.DisplaySize.y;
    const float    camDistance        = 8.f;
    ImGuizmo::SetID(0);

    Camera &    camera           = get_active_camera();
    Transform3d m                = Transform3d::Identity();
    m.matrix().block(0, 0, 3, 3) = camera.get_view_rotation().toRotationMatrix();
    // Rotate along X and Z axis for 90 degrees to have Y-up
    const auto coord_mapping_transform = Geometry::rotation_transform(Vec3d(0.5 * PI, 0, 0.5 * PI));
    m                                  = m * coord_mapping_transform;
    float cameraView[16];
    for (unsigned int c = 0; c < 4; ++c) {
        for (unsigned int r = 0; r < 4; ++r) { cameraView[c * 4 + r] = m(r, c); }
    }

    const float size  = 128 * sc;
    m_fit_camrea_button_pos[0] = size - 10;
    m_sc                       = sc;

    if (is_assembly_nav)
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::Navigator,
            ImVec2(viewManipulateLeft, viewManipulateTop - size), ImVec2(viewManipulateLeft + size, viewManipulateTop));
    const bool  dirty = ImGuizmo::ViewManipulate(cameraView, cameraProjection, ImGuizmo::OPERATION::ROTATE, ImGuizmo::MODE::WORLD, identityMatrix, camDistance,
                                                ImVec2(viewManipulateLeft, viewManipulateTop - size), ImVec2(size, size), 0x00101010);

    if (dirty) {
        for (unsigned int c = 0; c < 4; ++c) {
            for (unsigned int r = 0; r < 4; ++r) { m(r, c) = cameraView[c * 4 + r]; }
        }
        // Rotate back
        m = m * (coord_mapping_transform.inverse());
        camera.set_rotation(m, _get_camera_orbit_target().value_or(camera.get_target()));

        request_extra_frame();
    }

    _render_fit_camera_toolbar();
}

bool GLCanvas3D::can_show_3d_navigator() {
    if (m_canvas_type == ECanvasType::CanvasPreview) {
        return m_can_show_navigator;
    }
    return true;
}
#define ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT 0
#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
static void debug_output_thumbnail(const ThumbnailData& thumbnail_data)
{
    // debug export of generated image
    wxImage image(thumbnail_data.width, thumbnail_data.height);
    image.InitAlpha();

    for (unsigned int r = 0; r < thumbnail_data.height; ++r)
    {
        unsigned int rr = (thumbnail_data.height - 1 - r) * thumbnail_data.width;
        for (unsigned int c = 0; c < thumbnail_data.width; ++c)
        {
            unsigned char* px = (unsigned char*)thumbnail_data.pixels.data() + 4 * (rr + c);
            image.SetRGB((int)c, (int)r, px[0], px[1], px[2]);
            image.SetAlpha((int)c, (int)r, px[3]);
        }
    }

    image.SaveFile("test.png", wxBITMAP_TYPE_PNG);
}
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT

void GLCanvas3D::render_thumbnail_framebuffer(const std::shared_ptr<OpenGLManager> &  p_ogl_manager,
                                              ThumbnailData &                         thumbnail_data,
                                              unsigned int                            w,
                                              unsigned int                            h,
                                              const ThumbnailsParams &                thumbnail_params,
                                              PartPlateList &                         partplate_list,
                                              ModelObjectPtrs &                       model_objects,
                                              const GLVolumeCollection &              volumes,
                                              std::vector<std::array<float, 4>> &     extruder_colors,
                                              const std::shared_ptr<GLShaderProgram> &shader,
                                              Camera::EType                           camera_type,
                                              Camera::ViewAngleType                   camera_view_angle_type,
                                              bool                                    for_picking,
                                              bool                                    ban_light,
                                              const ExtraThumbData&                   extra_thumb_data)
{
    thumbnail_data.set(w, h);
    if (!thumbnail_data.is_valid())
        return;
    if (!p_ogl_manager) {
        return;
    }

    std::string thumbnail_fb_name{ "" };
    const auto fb_type = Slic3r::GUI::OpenGLManager::get_framebuffers_type();
    BOOST_LOG_TRIVIAL(info) << boost::format("framebuffer_type: %1%") % Slic3r::GUI::OpenGLManager::framebuffer_type_to_string(fb_type).c_str();
    EMSAAType msaa_type = EMSAAType::Disabled;
    const bool b_need_msaa = !for_picking && !thumbnail_params.disable_msaa;
    uint32_t samples = 0;
    if (fb_type != OpenGLManager::EFramebufferType::Unknown) {
        thumbnail_fb_name = "thumbnail_fb";
        if (b_need_msaa) {
            GLint max_samples;
            glsafe(::glGetIntegerv(GL_MAX_SAMPLES, &max_samples));
            if (max_samples >= 4) {
                msaa_type = EMSAAType::X4;
                samples = 4;
                BOOST_LOG_TRIVIAL(info) << boost::format("framebuffer msaa type: %1%") % "X4";
            }
            else if (max_samples == 2) {
                msaa_type = EMSAAType::X2;
                samples = 2;
                BOOST_LOG_TRIVIAL(info) << boost::format("framebuffer msaa type: %1%") % "X2";
            }
            else {
                BOOST_LOG_TRIVIAL(info) << boost::format("framebuffer msaa type: %1%") % "Disabled";
            }
        }
    }
    else if (p_ogl_manager->is_legacy_framebuffer_enabled()) {
        thumbnail_fb_name = OpenGLManager::s_back_frame;
    }

    if (thumbnail_fb_name.empty()) {
        return;
    }

    {
        OpenGLManager::FrameBufferModifier thumbnail_fb(*p_ogl_manager, thumbnail_fb_name, msaa_type);
        thumbnail_fb.set_width(w);
        thumbnail_fb.set_height(h);
    }
    if (extra_thumb_data.render_type != ThumbnailRenderRype::GLVolumes) {
        _render_custom_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type,
                                          for_picking, ban_light, extra_thumb_data);
    } else if (extra_thumb_data.canvas_type == ECanvasType::CanvasAssembleView) {
        _render_assembly_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type,
                                            for_picking, ban_light, extra_thumb_data);
    } else {
        _render_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type,
                                   for_picking, ban_light, extra_thumb_data);
    }

    std::string write_to_framebuffer_name = thumbnail_fb_name;
    if (thumbnail_params.post_processing_enabled) {
         // fxaa pass
        write_to_framebuffer_name = "thumbnail_fb_aa";
        _rebuild_postprocessing_pipeline(p_ogl_manager, thumbnail_fb_name, write_to_framebuffer_name, w, h);
         // end fxaa pass
    }

    p_ogl_manager->read_pixel(write_to_framebuffer_name, 0, 0, w, h, EPixelFormat::RGBA, EPixelDataType::UByte, (void*)thumbnail_data.pixels.data());

    const auto& p_fb = p_ogl_manager->get_frame_buffer(thumbnail_fb_name);
    int fb_id = 0;
    if (p_fb) {
        fb_id = p_fb->get_gl_id();
    }

    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail prepare: w %1%, h %2%, samples  %3%, render_fbo %4%") % w % h % samples % fb_id;

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
    debug_output_thumbnail(thumbnail_data);
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT

    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail prepare: finished");
}

//BBS: GUI refractor

void GLCanvas3D::_update_slice_error_status()
{
    _set_warning_notification_if_needed(EWarning::ToolHeightOutside);
    _set_warning_notification_if_needed(EWarning::ToolpathOutside);
    _set_warning_notification_if_needed(EWarning::GCodeConflict);
    _set_warning_notification_if_needed(EWarning::MultiExtruderPrintableError);
    _set_warning_notification_if_needed(EWarning::MultiExtruderHeightOutside);
    _set_warning_notification_if_needed(EWarning::FilamentUnPrintableOnFirstLayer);
    _set_warning_notification_if_needed(EWarning::PrintedWeightOverLimitWarn);
}

void GLCanvas3D::_switch_toolbars_icon_filename()
{
    BackgroundTexture::Metadata background_data;
    background_data.filename = m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png";
    background_data.left = 16;
    background_data.top = 16;
    background_data.right = 16;
    background_data.bottom = 16;

    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        p_main_toolbar->init(background_data);
        p_main_toolbar->set_dark_mode_enabled(m_is_dark);
    }

    wxGetApp().plater()->get_collapse_toolbar().init(background_data);

}
bool GLCanvas3D::_init_toolbars()
{
    if (!_init_main_toolbar())
        return false;

    if (!_init_return_toolbar())
        return false;

    if (!_init_select_plate_toolbar())
        return false;

    if (!_init_assembly_view_thumbnail())
        return false;

#if 0
    if (!_init_view_toolbar())
        return false;
#endif

    if (!_init_collapse_toolbar())
        return false;

    return true;
}

//BBS: GUI refactor: GLToolbar
bool GLCanvas3D::_init_main_toolbar()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return false;
    }
    if (!p_main_toolbar->is_enabled())
        return true;

    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        m_main_toolbar->set_position_mode(ToolbarLayout::EPositionMode::Custom);
    }
    else {
        m_main_toolbar->set_position_mode(ToolbarLayout::EPositionMode::TopMiddle);
    }
    m_main_toolbar->set_collapsed_offset(8); // by design from UX

    BackgroundTexture::Metadata background_data;
    background_data.filename = m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png";
    background_data.left = 16;
    background_data.top = 16;
    background_data.right = 16;
    background_data.bottom = 16;

    if (!p_main_toolbar->init(background_data))
    {
        // unable to init the toolbar texture, disable it
        p_main_toolbar->set_enabled(false);
        return true;
    }

    p_main_toolbar->set_dark_mode_enabled(m_is_dark);

    // init arrow
    BackgroundTexture::Metadata arrow_data;
    arrow_data.filename = "toolbar_arrow.svg";
    arrow_data.left = 0;
    arrow_data.top = 0;
    arrow_data.right = 0;
    arrow_data.bottom = 0;
    if (!p_main_toolbar->init_arrow(arrow_data))
    {
        BOOST_LOG_TRIVIAL(error) << "Main toolbar failed to load arrow texture.";
    }

    p_main_toolbar->set_layout_type(ToolbarLayout::EType::Horizontal);
    //BBS: main toolbar is at the top and left, we don't need the rounded-corner effect at the right side and the top side
    p_main_toolbar->set_horizontal_orientation(ToolbarLayout::HO_Right);
    p_main_toolbar->set_vertical_orientation(ToolbarLayout::VO_Top);
    p_main_toolbar->set_border(5.0f);
    p_main_toolbar->set_separator_size(5);
    p_main_toolbar->set_gap_size(4);

    p_main_toolbar->del_all_item();

    uint8_t sprite_id = 0;
    GLToolbarItem::Data item;

    if (m_canvas_type == ECanvasType::CanvasView3D) {
        item.name = "add";
        item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "toolbar_open_dark.svg" : "toolbar_open.svg";
            };
        item.tooltip = _utf8(L("Add")) + " [" + GUI::shortkey_ctrl_prefix() + "I]";
        item.sprite_id = sprite_id++;
        item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_ADD)); };
        item.enabling_callback = []()->bool {return wxGetApp().plater()->can_add_model(); };
        if (!p_main_toolbar->add_item(item))
            return false;

        item.name = "addplate";
        item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "toolbar_add_plate_dark.svg" : "toolbar_add_plate.svg";
            };
        item.tooltip = _utf8(L("Add plate"));
        item.sprite_id = sprite_id++;
        item.continuous_click = true;
        item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_ADD_PLATE)); };
        item.enabling_callback = []()->bool {return wxGetApp().plater()->can_add_plate(); };
        if (!p_main_toolbar->add_item(item))
            return false;

        item.name = "orient";
        item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "toolbar_orient_dark.svg" : "toolbar_orient.svg";
            };
        item.tooltip = _utf8(L("Auto orient"));
        item.sprite_id = sprite_id++;
        item.left.render_callback = nullptr;
        item.enabling_callback = []()->bool { return wxGetApp().plater()->can_do_ui_job(); };
        item.left.toggable = false;  // allow right mouse click
        //BBS: GUI refactor: adjust the main toolbar position
        item.left.action_callback = [this]() {
            if (m_canvas != nullptr)
            {
                wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
                wxGetApp().plater()->orient();
                //BBS do not show orient menu
                //_render_orient_menu(left, right, bottom, top);
                NetworkAgent* agent = GUI::wxGetApp().getAgent();
                if (agent) agent->track_update_property("auto_orient", std::to_string(++auto_orient_count));
            }
            };
        if (!p_main_toolbar->add_item(item))
            return false;

        item.name = "arrange";
        item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "toolbar_arrange_dark.svg" : "toolbar_arrange.svg";
            };
        item.tooltip = _utf8(L("Arrange all objects")) + " [A]\n" + _utf8(L("Arrange objects on selected plates")) + " [Shift+A]";
        item.sprite_id = sprite_id++;
        item.left.action_callback = [this]() {
            if (m_canvas != nullptr) {
                NetworkAgent* agent = GUI::wxGetApp().getAgent();
                if (agent) agent->track_update_property("auto_arrange", std::to_string(++auto_arrange_count));
            }
            };
        item.enabling_callback = []()->bool { return wxGetApp().plater()->can_do_ui_job(); };
        item.left.toggable = true;
        //BBS: GUI refactor: adjust the main toolbar position
        item.left.render_callback = [this](float left, float right, float bottom, float top, float toolbar_height) {
            if (m_canvas != nullptr)
            {
                _render_arrange_menu(left, toolbar_height);
                //_render_arrange_menu(0.5f * (left + right));
            }
            };
        if (!p_main_toolbar->add_item(item))
            return false;

        GLToolbarItem::Data layers_editing_item;
        layers_editing_item.name = "layersediting";
        layers_editing_item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "toolbar_variable_layer_height_dark.svg" : "toolbar_variable_layer_height.svg";
            };
        layers_editing_item.tooltip = _utf8(L("Variable layer height"));
        layers_editing_item.additional_tooltip = _u8L("Please select single object.");
        layers_editing_item.sprite_id = sprite_id++;
        layers_editing_item.left.action_callback = [this]()->void{
            if (m_canvas != nullptr) {
                wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_LAYERSEDITING));
                NetworkAgent* agent = GUI::wxGetApp().getAgent();
                if (agent) agent->track_update_property("custom_height", std::to_string(++custom_height_count));
            }
        };
        layers_editing_item.right.action_callback = [this]()->void {
            enable_layers_editing(false);
        };
        layers_editing_item.visibility_callback = [this, &p_main_toolbar]()->bool {
            bool res = current_printer_technology() == ptFFF;
            // turns off if changing printer technology
            if (!res && p_main_toolbar->is_item_visible("layersediting") && p_main_toolbar->is_item_pressed("layersediting"))
                force_main_toolbar_left_action(get_main_toolbar_item_id("layersediting"));

            return res;
            };
        layers_editing_item.enabling_callback = []()->bool { return wxGetApp().plater()->can_layers_editing(); };
        layers_editing_item.left.toggable = true;
        if (!p_main_toolbar->add_item(layers_editing_item))
            return false;

        {
            GLToolbarItem::Data sperate_item;
            sperate_item.name = "seperator2";
            sperate_item.icon_filename_callback = [](bool is_dark_mode)->std::string {
                return "seperator.svg";
                };
            sperate_item.sprite_id = sprite_id++;
            sperate_item.left.action_callback = [this]() {};
            sperate_item.visibility_callback = []()->bool { return true; };
            sperate_item.enabling_callback = []()->bool { return true; };
            if (!p_main_toolbar->add_item(sperate_item, GLToolbarItem::EType::SeparatorLine))
                return false;
        }
    }

    const auto do_add_other_items = [this](uint8_t& sprite_id)->void {
        if (m_canvas_type == ECanvasType::CanvasView3D) {
            const auto& p_main_toolbar = get_main_toolbar();
            if (!p_main_toolbar) {
                return;
            }
            GLToolbarItem::Data item;
            item.name = "splitobjects";
            item.icon_filename_callback = [](bool is_dark_mode)->std::string {
                return is_dark_mode ? "split_objects_dark.svg" : "split_objects.svg";
                };
            item.tooltip = _utf8(L("Split to objects"));
            item.additional_tooltip = _u8L("Please select single object.") + "\n" +
                _u8L("And it is valid when there are at least two parts in object or stl has at least two meshes.");
            item.sprite_id = sprite_id++;
            item.left.render_callback = nullptr;
            item.left.action_callback = [this]() {
                if (m_canvas != nullptr) {
                    wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_SPLIT_OBJECTS));
                    NetworkAgent* agent = GUI::wxGetApp().getAgent();
                    if (agent) agent->track_update_property("split_to_objects", std::to_string(++split_to_objects_count));
                }
                };
            item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
            item.left.toggable = false;
            item.enabling_callback = []()->bool { return wxGetApp().plater()->can_split_to_objects(); };
            p_main_toolbar->add_item(item);

            item.name = "splitvolumes";
            item.icon_filename_callback = [](bool is_dark_mode)->std::string {
                return is_dark_mode ? "split_parts_dark.svg" : "split_parts.svg";
                };
            item.tooltip = _utf8(L("Split to parts"));
            item.additional_tooltip = _u8L("Please select single object.") + "\n" +
                _u8L("And it is valid when importing an stl with at least two meshes.");
            item.sprite_id = sprite_id++;
            item.left.action_callback = [this]() {
                if (m_canvas != nullptr) {
                    wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_SPLIT_VOLUMES));
                    NetworkAgent* agent = GUI::wxGetApp().getAgent();
                    if (agent) agent->track_update_property("split_to_part", std::to_string(++split_to_part_count));
                }
                };
            item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
            item.enabling_callback = []()->bool { return wxGetApp().plater()->can_split_to_volumes(); };
            p_main_toolbar->add_item(item);
        }
    };

    if (m_gizmos.is_enabled()) {
        m_gizmos.add_toolbar_items(p_main_toolbar, sprite_id, do_add_other_items);
    }
    else if (m_canvas_type == ECanvasType::CanvasView3D) {
        do_add_other_items(sprite_id);
    }

    if (m_canvas_type == ECanvasType::CanvasView3D) {

        GLToolbarItem::Data more_item;
        more_item.name = "More";
        more_item.icon_filename_callback = [](bool is_dark_mode)->std::string {
            return is_dark_mode ? "more_dark.svg" : "more.svg";
            };
        more_item.tooltip = _utf8(L("Click to Extend"));
        more_item.on_hover = [this]()->std::string {
            if (m_main_toolbar) {
                if (m_main_toolbar->is_collapsed()) {
                    return _utf8(L("Click to Extend"));
                }
                else {
                    return _utf8(L("Click to Collapse"));
                }
            }
            return "";
        };
        more_item.sprite_id = sprite_id++;
        more_item.visible = false;
        more_item.left.action_callback = [this]()->void{};
        more_item.visibility_callback = [this]()->bool {
            if (m_main_toolbar) {
                return m_main_toolbar->needs_collapsed();
            }
            return false;
        };
        more_item.enabling_callback = []()->bool { return true; };
        more_item.b_collapsible = false;
        more_item.b_collapse_button = true;
        more_item.continuous_click = true;
        if (!p_main_toolbar->add_item(more_item))
            return false;

        {
            GLToolbarItem::Data sperate_item;
            sperate_item.name = "seperator1";
            sperate_item.icon_filename_callback = [](bool is_dark_mode)->std::string {
                return "seperator.svg";
                };
            sperate_item.sprite_id = sprite_id++;
            sperate_item.left.action_callback = [this]() {};
            sperate_item.visibility_callback = []()->bool { return true; };
            sperate_item.enabling_callback = []()->bool { return true; };
            sperate_item.b_collapsible = false;
            if (!p_main_toolbar->add_item(sperate_item, GLToolbarItem::EType::SeparatorLine))
                return false;
        }

        {
            GLToolbarItem::Data item;
            item.name = "assembly_view";
            item.icon_filename_callback = [](bool is_dark_mode)->std::string {
                return is_dark_mode ? "toolbar_assemble_dark.svg" : "toolbar_assemble.svg";
                };
            item.tooltip = _utf8(L("Overview"));
            item.sprite_id = sprite_id++;
            item.left.toggable = false;
            item.left.action_callback = [this]() {
                open_assembly_view();
                };
            item.left.render_callback = GLToolbarItem::Default_Render_Callback;
            item.visible = true;
            item.visibility_callback = [this]()->bool { return true; };
            item.enabling_callback = [this]()->bool {
                return wxGetApp().plater()->has_assmeble_view();
                };
            item.b_collapsible = false;
            if (!p_main_toolbar->add_item(item))
                return false;
        }
    }

    p_main_toolbar->update_items_state();
    return true;
}

//BBS: GUI refactor: GLToolbar
bool GLCanvas3D::_init_select_plate_toolbar()
{
    std::string path = resources_dir() + "/images/";
    IMToolbarItem* item = new IMToolbarItem();
    bool result = item->image_texture.load_from_svg_file(path + "im_all_plates_stats.svg", false, false, false, 128);
    result = result && item->image_texture_transparent.load_from_svg_file(path + "im_all_plates_stats_transparent.svg", false, false, false, 128);
    m_sel_plate_toolbar.m_all_plates_stats_item = item;
    return result;
}

bool GLCanvas3D::_init_assembly_view_thumbnail()
{
    m_assembly_view_thumbnail.set_enabled(true);
    return true;
}

void GLCanvas3D::_update_select_plate_toolbar_stats_item(bool force_selected) {
    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    if (plate_list.get_nonempty_plate_list().size() > 1)
        m_sel_plate_toolbar.show_stats_item = true;
    else
        m_sel_plate_toolbar.show_stats_item = false;

    if (force_selected && m_sel_plate_toolbar.show_stats_item)
        m_sel_plate_toolbar.m_all_plates_stats_item->selected = true;
}

bool GLCanvas3D::_update_imgui_select_plate_toolbar()
{
    bool result = true;
    if (!m_sel_plate_toolbar.is_enabled()) {
        return false;
    }

    const auto& p_plater = wxGetApp().plater();
    if (!p_plater) {
        return false;
    }

    if (!p_plater->is_plate_toolbar_image_dirty()) {
        return false;
    }

    if (!p_plater->is_gcode_3mf()) {
        p_plater->update_all_plate_thumbnails(true);
    }

    _update_select_plate_toolbar_stats_item();

    m_sel_plate_toolbar.del_all_item();

    PartPlateList& plate_list = p_plater->get_partplate_list();
    for (int i = 0; i < plate_list.get_plate_count(); i++) {
        IMToolbarItem* item = new IMToolbarItem();
        PartPlate* plate = plate_list.get_plate(i);
        if (plate && plate->thumbnail_data.is_valid()) {
            PartPlate* plate = plate_list.get_plate(i);
            item->image_data = plate->thumbnail_data.pixels;
            item->image_width = plate->thumbnail_data.width;
            item->image_height = plate->thumbnail_data.height;
            result = item->generate_texture();
        }
        m_sel_plate_toolbar.m_items.push_back(item);
    }
    p_plater->clear_plate_toolbar_image_dirty();
    m_sel_plate_toolbar.is_display_scrollbar = false;
    return result;
}

bool GLCanvas3D::_update_assembly_view_thumbnail()
{
    if (!m_assembly_view_thumbnail.is_enabled()) { return false; }
    Plater *plater = wxGetApp().plater();
    if (!plater) { return false; }

    PartPlateList &partplate_list               = plater->get_partplate_list();
    auto           curr_plate                   = partplate_list.get_curr_plate();
    ThumbnailData &thumbnail_assembly_view_data = partplate_list.get_thumbnail_assembly_view_data();
    const size_t   volume_count                 = m_volumes.volumes.size();
    if (m_assembly_view_thumbnail_volume_count != volume_count) {
        partplate_list.reset_thumbnail_assembly_view_data();
        m_assembly_view_thumbnail_volume_count = volume_count;
    }

    if (volume_count > 1) {
        // load_files derives the assembly model only after every object is loaded, then drops this
        // thumbnail. A progress-dialog Yield can paint before that. Do not derive here: a partial
        // object list would set m_assemble_model_valid and the load-site restore would never run.
        const Model &prepare = plater->model();
        const bool persisted_assembly = !prepare.get_assembly_model_json_str().empty()
            || !prepare.get_assembly_steps_json_str().empty();
        if (persisted_assembly && plater->assemble_model().objects.empty())
            return false;
        if (thumbnail_assembly_view_data.is_valid()) {
            return false;
        }

        const auto thumbnail_render_begin = std::chrono::steady_clock::now();
        const auto &p_ogl_manager  = wxGetApp().get_opengl_manager();
        bool        b_fxaa_enabled = false;
        if (p_ogl_manager) { b_fxaa_enabled = p_ogl_manager->is_fxaa_enabled(); }

        ThumbnailsParams thumbnail_params        = {{}, false, true, true, true};
        thumbnail_params.use_plate_box           = false;
        thumbnail_params.background_color        = Vec4f(0.0f, 0.0f, 0.0f, 0.0f);
        thumbnail_params.post_processing_enabled = b_fxaa_enabled;
        GLint prev_fbo = 0;
        GLint prev_viewport[4] = {};
        glsafe(::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo));
        glsafe(::glGetIntegerv(GL_VIEWPORT, prev_viewport));

        // Feed assemble_model objects when available so assemble poses come from there;
        // GLVolumes stay on this (prepare) canvas — meshes are shared.
        Model &am = plater->assemble_model();
        ModelObjectPtrs &model_objects = !am.objects.empty() ? am.objects : plater->model().objects;
        std::vector<std::array<float, 4>> colors = plater->get_extruders_colors();

        const auto render_thumbnail_begin = std::chrono::steady_clock::now();
        render_thumbnail(thumbnail_assembly_view_data, colors, curr_plate->plate_thumbnail_width, curr_plate->plate_thumbnail_height,
                         thumbnail_params, model_objects, m_volumes, Camera::EType::Ortho, m_assembly_view_preview_angle, false, false,
                         {ThumbnailRenderRype::GLVolumes, ECanvasType::CanvasAssembleView, true});
        const auto render_thumbnail_end = std::chrono::steady_clock::now();

        glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, prev_fbo));
        glsafe(::glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]));
        //debug_output_thumbnail(thumbnail_assembly_view_data, "D:/thumbnail_assembly_view_data.png");

        const bool create_new_item = m_assembly_view_thumbnail.m_items.empty();
        IMToolbarItem *item = create_new_item ? new IMToolbarItem() : m_assembly_view_thumbnail.m_items.front();
        item->image_data    = thumbnail_assembly_view_data.pixels;
        item->image_width   = thumbnail_assembly_view_data.width;
        item->image_height  = thumbnail_assembly_view_data.height;
        const auto generate_texture_begin = std::chrono::steady_clock::now();
        auto result = item->generate_texture();
        const auto generate_texture_end = std::chrono::steady_clock::now();
        if (result) {
            if (create_new_item) {
                m_assembly_view_thumbnail.m_items.push_back(item);
            }
        } else {
            if (create_new_item) {
                delete item;
            }
        }

        s_assemble_ratio = s_assemble_candidate_volumes_size == 0 ? 0 : 100 - (int) (s_isolated_volumes.size() * 100 / s_assemble_candidate_volumes_size);

        const auto thumbnail_render_end = std::chrono::steady_clock::now();
        BOOST_LOG_TRIVIAL(info) << (boost::format(
            "assembly thumbnail timing: s_assemble_ratio=%1%, s_assemble_volume_ratio=%2%, total=%3%ms, render_thumbnail=%4%ms, generate_texture=%5%ms")
            % s_assemble_ratio
            % s_assemble_volume_ratio
            % std::chrono::duration_cast<std::chrono::milliseconds>(thumbnail_render_end - thumbnail_render_begin).count()
            % std::chrono::duration_cast<std::chrono::milliseconds>(render_thumbnail_end - render_thumbnail_begin).count()
            % std::chrono::duration_cast<std::chrono::milliseconds>(generate_texture_end - generate_texture_begin).count()).str();

        return result;
    }
    return false;
}

bool GLCanvas3D::_init_return_toolbar()
{
    if (!m_return_toolbar.is_enabled())
        return true;

    return m_return_toolbar.init();
}

// BBS
#if 0
bool GLCanvas3D::_init_view_toolbar()
{
    return wxGetApp().plater()->init_view_toolbar();
}
#endif

bool GLCanvas3D::_init_collapse_toolbar()
{
    return wxGetApp().plater()->init_collapse_toolbar();
}

bool GLCanvas3D::_set_current(bool force_update)
{
    if (!m_context || !m_canvas) {
        return false;
    }
    if (m_dirty_context || force_update) {
        const auto rt = m_canvas->SetCurrent(*m_context);
        if (rt) {
            m_dirty_context = false;
        }
        return rt;
    }
    return true;
}

void GLCanvas3D::_resize(unsigned int w, unsigned int h)
{
    if (m_canvas == nullptr && m_context == nullptr)
        return;

    const std::array<unsigned int, 2> new_size = { w, h };
    if (m_old_size == new_size)
        return;

    m_old_size = new_size;

    auto* imgui = wxGetApp().imgui();
    imgui->set_display_size(static_cast<float>(w), static_cast<float>(h));

    //BBS reduce render
    if (m_last_w == w && m_last_h == h) {
        return;
    }

    m_last_w = w;
    m_last_h = h;

    float font_size = wxGetApp().em_unit();

#ifdef _WIN32
    // On Windows, if manually scaled here, rendering issues can occur when the system's Display
    // scaling is greater than 300% as the font's size gets to be to large. So, use imgui font
    // scaling instead (see: ImGuiWrapper::init_font() and issue #3401)
    font_size *= (font_size > 30.0f) ? 1.0f : 1.5f;
#else
    font_size *= 1.5f;
#endif

#if ENABLE_RETINA_GL
    imgui->set_scaling(font_size, 1.0f, m_retina_helper->get_scale_factor());
#else
    imgui->set_scaling(font_size, m_canvas->GetContentScaleFactor(), 1.0f);
#endif

    this->request_extra_frame();

    // ensures that this canvas is current
    _set_current(true);
}

BoundingBoxf3 GLCanvas3D::_max_bounding_box(bool include_gizmos, bool include_bed_model, bool include_plates, bool volumes_limit_to_expand_plate) const
{
    BoundingBoxf3 bb = volumes_bounding_box(volumes_limit_to_expand_plate);

    // The following is a workaround for gizmos not being taken in account when calculating the tight camera frustrum
    // A better solution would ask the gizmo manager for the bounding box of the current active gizmo, if any
    if (include_gizmos && m_gizmos.is_running())
    {
        const auto& t_aabb = m_gizmos.get_bounding_box();
        bb.merge(t_aabb);
    }

    bb.merge(include_bed_model ? m_bed.extended_bounding_box() : m_bed.build_volume().bounding_volume());
    if (include_plates) {
        bb.merge(wxGetApp().plater()->get_partplate_list().get_bounding_box());
    }

    if (m_canvas_type == CanvasPreview) {
        const auto& t_gcode_viewer = get_gcode_viewer();
        const BoundingBoxf3& toolpath_bb = t_gcode_viewer.get_max_bounding_box();
        if (toolpath_bb.max_size() > 0.f)
            bb.merge(toolpath_bb);
        else
            bb.merge(t_gcode_viewer.get_shell_bounding_box());
    }

    // The limit box stands 141.5 mm off the plate on a P2S and is therefore the geometry closest to a
    // downward looking camera. calc_tight_frustrum_zs_around() puts the near plane 10 mm in front of
    // this box, so leaving the lid height out of it clips the top ring away. That has to happen
    // wherever the lines are drawn, not only in sequential printing.
    const Print *print = fff_print();
    if ((m_canvas_type == CanvasView3D) && print != nullptr && should_show_height_limit_lines(*print)) {
        float height_to_lid, height_to_rod;
        wxGetApp().plater()->get_partplate_list().get_height_limits(height_to_lid, height_to_rod);
        bb.max.z() = std::max(bb.max.z(), (double)height_to_lid);
    }

    return bb;
}

void GLCanvas3D::_zoom_to_box(const BoundingBoxf3& box, double margin_factor)
{
    get_active_camera().zoom_to_box(box, margin_factor);
    m_dirty = true;
}

void GLCanvas3D::_update_camera_zoom(double target_zoom, const Point& anchor, bool dolly)
{
    Camera& camera = get_active_camera();
    const bool perspective_dolly = camera.get_type() == Camera::EType::Perspective && (dolly || camera.has_fixed_focal_length());
    const double origin_zoom = camera.get_zoom();
    Vec3d offset = Vec3d::Zero();
    if (wxGetApp().app_config->get_bool("zoom_to_mouse")) {
        if (perspective_dolly) {
            // Use the cursor ray at the orbit target's depth.
            const auto& viewport = camera.get_viewport();
            const double dx = anchor.x() - 0.5 * viewport[2];
            const double dy = 0.5 * viewport[3] - anchor.y();
            offset = (dx * camera.get_dir_right() + dy * camera.get_dir_up()) / origin_zoom;
        } else {
            const auto cnv_size = get_canvas_size();
            const Vec3d center = _mouse_to_3d(camera, { cnv_size.get_width() * 0.5, cnv_size.get_height() * 0.5 });
            offset = _mouse_to_3d(camera, anchor) - center;
        }
    } else if (m_canvas_type == CanvasPreview) {
        if (PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate()) {
            Vec3d plate_center = plate->get_bounding_box().center();
            plate_center.z() = 0.0;
            const Vec3d forward = camera.get_dir_forward();
            offset = plate_center - camera.get_target();
            const double depth_offset = offset.dot(forward);
            offset -= depth_offset * forward;
            if (perspective_dolly) {
                // Scale the offset by the plate center's depth to keep it pinned on screen.
                const double distance = camera.get_distance();
                const double depth = distance + depth_offset;
                offset *= depth > camera.get_near_z() ? distance / depth : 0.0;
            }
        }
    }
    camera.set_zoom(target_zoom, perspective_dolly);
    camera.translate(offset * (1.0 - origin_zoom / camera.get_zoom()));
    m_dirty = true;
}

std::optional<Vec3d> GLCanvas3D::_get_camera_orbit_target() const
{
    // Assembly and painting use the selection, current step, or model as their pivot.
    if (m_canvas_type == ECanvasType::CanvasAssembleView || m_gizmos.is_paint_gizmo()) {
        if (!m_selection.is_empty())
            return m_selection.get_bounding_box().center();
        const BoundingBoxf3 step_box = assembly_current_step_bounding_box();
        if (step_box.defined)
            return step_box.center();
        return volumes_bounding_box(is_volumes_limit_to_expand_plate()).center();
    }

    if (get_viewport_orbit_mode(*wxGetApp().app_config) == ViewportOrbitMode::PlateCenter && wxGetApp().plater() != nullptr) {
        if (PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate())
            return plate->get_bounding_box().center();
    }

    return std::nullopt;
}

bool GLCanvas3D::_allow_canvas_drag_move() const
{
    if (wxGetApp().app_config->get_bool("canvas_drag_to_move"))
        return true;
    return m_gizmos.get_current_type() == GLGizmosManager::EType::Move;
}

Camera &GLCanvas3D::get_active_camera()
{
    /*if (m_canvas_type == CanvasThumbnailView) {
        return wxGetApp().plater()->get_thumbnail_camera();
    } else {*/
        return wxGetApp().plater()->get_camera(); // global camera
    //}
}

const Camera &GLCanvas3D::get_active_camera() const
{
    /*if (m_canvas_type == CanvasThumbnailView) {
        return wxGetApp().plater()->get_thumbnail_camera();
    } else {*/
    return wxGetApp().plater()->get_camera(); // global camera
    //}
}

std::vector<std::array<float, 4>> GLCanvas3D::get_active_colors() {
    return GUI::wxGetApp().plater()->get_extruders_colors();
}

GLCanvas3D::AssemblyViewButtonInfo GLCanvas3D::get_assembly_view_button_info() const
{
    AssemblyViewButtonInfo info = { 0.0f, 0.0f, 0.0f, 0.0f };

    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar && p_main_toolbar->is_enabled()) {
        std::shared_ptr<GLToolbarItem> assembly_item = p_main_toolbar->get_item("assembly_view");
        if (assembly_item) {
            // Get canvas size
            Size cnv_size = get_canvas_size();
            auto canvas_w = float(cnv_size.get_width());
            auto canvas_h = float(cnv_size.get_height());

            // Get camera zoom
            const auto& t_camera = get_active_camera();
            float zoom = (float)t_camera.get_zoom();

            // Convert from OpenGL coordinates to screen coordinates
            info.x = 0.5f * canvas_w + assembly_item->render_rect[0] * zoom;
            info.y = 0.5f * canvas_h - assembly_item->render_rect[3] * zoom;
            info.width = (assembly_item->render_rect[1] - assembly_item->render_rect[0]) * zoom;
            info.height = (assembly_item->render_rect[3] - assembly_item->render_rect[2]) * zoom;
        }
    }

    return info;
}

void GLCanvas3D::open_assembly_view()
{
    if (m_canvas == nullptr)
        return;

    wxPostEvent(m_canvas, SimpleEvent(EVT_GLVIEWTOOLBAR_ASSEMBLE));
    m_gizmos.reset_all_states();
    wxGetApp().plater()->get_assmeble_canvas3D()->get_gizmos_manager().reset_all_states();
    NetworkAgent* agent = GUI::wxGetApp().getAgent();
    if (agent)
        agent->track_update_property("assembly_view", std::to_string(++assembly_view_count));
}

void GLCanvas3D::_refresh_if_shown_on_screen()
{
    if (_is_shown_on_screen()) {
        const Size& cnv_size = get_canvas_size();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());

        // Because of performance problems on macOS, where PaintEvents are not delivered
        // frequently enough, we call render() here directly when we can.
        render();
    }
}

void GLCanvas3D::_picking_pass()
{
    m_hover_volume_idx_before_gizmo = -1;
    if (m_picking_enabled && !m_mouse.dragging && m_mouse.position != Vec2d(DBL_MAX, DBL_MAX)) {

        // Render the object for picking.
        const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
        {
            OpenGLManager::FrameBufferModifier picking_frame(*p_ogl_manager, "pickingframe", EMSAAType::Disabled);
        }

        auto& picking_camera = wxGetApp().plater()->get_picking_camera();
        picking_camera.set_type(Camera::EType::Ortho);
        picking_camera.apply_viewport(0, 0, 1, 1);

        float pick_eye_z = 0.0f;
        const Camera& camera = get_active_camera();
        Vec3d pick_eye = _mouse_to_3d(camera, { m_mouse.position(0), m_mouse.position(1) }, &pick_eye_z);

        float pick_target_z = 1.0f;
        Vec3d pick_target = _mouse_to_3d(camera, { m_mouse.position(0), m_mouse.position(1) }, &pick_target_z);
        picking_camera.look_at(pick_eye, pick_target, camera.get_dir_up());
        picking_camera.apply_projection(_max_bounding_box(true, true, true,false));//need full volumes boundingbox,not limit_to_expand_plate

        picking_camera.update_frustum();

        glsafe(::glDisable(GL_BLEND));
        glsafe(::glEnable(GL_DEPTH_TEST));

        glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));

        //BBS: only render plate in view 3D
        if (m_canvas_type == ECanvasType::CanvasView3D && !m_gizmos.is_paint_gizmo()) {
            _render_plates_for_picking();
        }

        m_camera_clipping_plane = m_gizmos.get_clipping_plane();
        _render_volumes_for_picking();

        // Preserve the volume hit before gizmo rendering overwrites the picking pixel.
        if (m_gizmos.get_current_type() == GLGizmosManager::Cut && !m_tooltip.is_in_imgui()) {
            GLubyte color[4] = { 0, 0, 0, 0 };
            p_ogl_manager->read_pixel(OpenGLManager::s_picking_frame, 0, 0, 1, 1, EPixelFormat::RGBA, EPixelDataType::UByte, (void *) color);
            if (picking_checksum_alpha_channel(color[0], color[1], color[2]) == color[3]) {
                const int volume_id = color[0] + (color[1] << 8) + (color[2] << 16);
                if (0 <= volume_id && volume_id < int(m_volumes.volumes.size()))
                    m_hover_volume_idx_before_gizmo = volume_id;
            }
        }

        //BBS: remove the bed picking logic
        //_render_bed_for_picking(!get_active_camera().is_looking_downward());

        m_gizmos.render_current_gizmo_for_picking_pass();

        const auto gpu_picking_callback = [this]()->void {
            std::vector<int>* hover_volume_idxs = const_cast<std::vector<int>*>(&m_hover_volume_idxs);
            std::vector<int>* hover_plate_idxs = const_cast<std::vector<int>*>(&m_hover_plate_idxs);

            hover_volume_idxs->clear();
            hover_plate_idxs->clear();
            if (m_tooltip.is_in_imgui()) {
                return;
            }
            // Render the object for picking.
            const Size& cnv_size = get_canvas_size();

            const auto& p_ogl_manager = wxGetApp().get_opengl_manager();

            int volume_id = -1;
            int gizmo_id = -1;

            GLubyte color[4] = { 0, 0, 0, 0 };
            bool inside = 0 <= m_mouse.position(0) && m_mouse.position(0) < cnv_size.get_width() && 0 <= m_mouse.position(1) && m_mouse.position(1) < cnv_size.get_height();
            if (inside) {
                p_ogl_manager->read_pixel(OpenGLManager::s_picking_frame, 0, 0, 1, 1, EPixelFormat::RGBA, EPixelDataType::UByte, (void*)color);
                if (picking_checksum_alpha_channel(color[0], color[1], color[2]) == color[3]) {
                    // Only non-interpolated colors are valid, those have their lowest three bits zeroed.
                    // we reserve color = (0,0,0) for occluders (as the printbed)
                    // volumes' id are shifted by 1
                    // see: _render_volumes_for_picking()
                    //BBS: remove the bed picking logic
                    //volume_id = color[0] + (color[1] << 8) + (color[2] << 16) - 1;
                    volume_id = color[0] + (color[1] << 8) + (color[2] << 16);
                    // gizmos' id are instead properly encoded by the color
                    gizmo_id = color[0] + (color[1] << 8) + (color[2] << 16);
                }
            }
            else
                m_gizmos.set_hover_id(inside && (unsigned int)gizmo_id <= GLGizmoBase::BASE_ID ? ((int)GLGizmoBase::BASE_ID - gizmo_id) : -1);

            //BBS: add plate picking logic
            int plate_hover_id = PartPlate::PLATE_BASE_ID - volume_id;
            if (plate_hover_id >= 0 && plate_hover_id < PartPlateList::MAX_PLATES_COUNT * PartPlate::GRABBER_COUNT) {
                wxGetApp().plater()->get_partplate_list().set_hover_id(plate_hover_id);
                hover_plate_idxs->emplace_back(plate_hover_id);
                const_cast<GLGizmosManager*>(&m_gizmos)->set_hover_id(-1);
            }
            else {
                wxGetApp().plater()->get_partplate_list().reset_hover_id();
                if (0 <= volume_id && volume_id < (int)m_volumes.volumes.size()) {
                    // do not add the volume id if any gizmo is active and CTRL is pressed
                    if (m_gizmos.is_allow_multi_select_parts_or_objects() || !wxGetKeyState(WXK_CONTROL)) {
                        hover_volume_idxs->emplace_back(volume_id);
                    }
                    const_cast<GLGizmosManager*>(&m_gizmos)->set_hover_id(-1);
                }
                else
                    const_cast<GLGizmosManager*>(&m_gizmos)->set_hover_id(inside && (unsigned int)volume_id <= GLGizmoBase::BASE_ID ? ((int)GLGizmoBase::BASE_ID - volume_id) : -1);
            }
            _update_volumes_hover_state();
        };

        _append_to_frame_callback(gpu_picking_callback);
    }
}

void GLCanvas3D::_rectangular_selection_picking_pass()
{
    m_gizmos.set_hover_id(-1);

    int viewport_width = 0;
    int viewport_height = 0;
    if (m_picking_enabled) {

        Vec2f center;
        center.x() = (m_rectangle_selection.get_left() + m_rectangle_selection.get_right()) * 0.5f;
        center.y() = (m_rectangle_selection.get_bottom() + m_rectangle_selection.get_top()) * 0.5f;

        const int viewport_x = static_cast<int>(m_rectangle_selection.get_left());
        const int viewport_y = static_cast<int>(get_canvas_size().get_height() - m_rectangle_selection.get_top());
        viewport_width = static_cast<int>(m_rectangle_selection.get_width());
        viewport_width = viewport_width > 1 ? viewport_width : 1;
        viewport_width = viewport_width;
        viewport_height = static_cast<int>(m_rectangle_selection.get_height());
        viewport_height = viewport_height > 1 ? viewport_height : 1;
        viewport_height = viewport_height;

        const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
        {
            OpenGLManager::FrameBufferModifier picking_frame(*p_ogl_manager, "rectangular_selection_pickingframe", EMSAAType::Disabled);
        }

        const auto& camera = get_active_camera();
        const auto main_camera_type = camera.get_type();

        auto& picking_camera = wxGetApp().plater()->get_picking_camera();
        if (main_camera_type == Camera::EType::Ortho) {

            picking_camera.set_zoom(camera.get_zoom());

            float pick_eye_z = 0.0f;
            Vec3d pick_eye = _mouse_to_3d(camera, { center.x(), center.y() }, &pick_eye_z);
            float pick_target_z = 1.0f;
            Vec3d pick_target = _mouse_to_3d(camera, { center.x(), center.y() }, &pick_target_z);
            picking_camera.look_at(pick_eye, pick_target, camera.get_dir_up());

            picking_camera.apply_viewport(viewport_x, viewport_y, viewport_width, viewport_height);
            picking_camera.set_type(Camera::EType::Ortho);

            picking_camera.apply_projection(_max_bounding_box(true, true, true,false));//need full volumes boundingbox,not limit_to_expand_plate
            picking_camera.update_frustum();
        }
        else {
            picking_camera = camera;
            picking_camera.enable_update_config_on_type_change(false);
        }

        glsafe(::glEnable(GL_SCISSOR_TEST));
        glsafe(::glScissor(viewport_x, viewport_y, viewport_width, viewport_height));

        glsafe(::glDisable(GL_BLEND));
        glsafe(::glEnable(GL_DEPTH_TEST));

        glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));

        _render_volumes_for_picking();
        //BBS: remove the bed picking logic
        //_render_bed_for_picking(!get_active_camera().is_looking_downward());

        glsafe(::glDisable(GL_SCISSOR_TEST));
    }

    const auto gpu_picking_callback = [this, viewport_width, viewport_height]()->void {
        std::set<int> idxs;

        if (m_picking_enabled) {
            int px_count = viewport_width * viewport_height;

            int left = (int)m_rectangle_selection.get_left();
            int top = get_canvas_size().get_height() - (int)m_rectangle_selection.get_top();
            if (left >= 0 && top >= 0 && px_count) {
#define USE_PARALLEL 1
#if USE_PARALLEL
                struct Pixel
                {
                    std::array<GLubyte, 4> data;
                    // Only non-interpolated colors are valid, those have their lowest three bits zeroed.
                    bool valid() const { return picking_checksum_alpha_channel(data[0], data[1], data[2]) == data[3]; }
                    // we reserve color = (0,0,0) for occluders (as the printbed)
                    // volumes' id are shifted by 1
                    // see: _render_volumes_for_picking()
                    //BBS: remove the bed picking logic
                    int id() const { return data[0] + (data[1] << 8) + (data[2] << 16); }
                    //int id() const { return data[0] + (data[1] << 8) + (data[2] << 16) - 1; }
                };

                std::vector<Pixel> frame(px_count);
                const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
                p_ogl_manager->read_pixel("rectangular_selection_pickingframe", left, top, viewport_width, viewport_height, EPixelFormat::RGBA, EPixelDataType::UByte, (void*)frame.data());
                tbb::spin_mutex mutex;
                tbb::parallel_for(tbb::blocked_range<size_t>(0, frame.size(), (size_t)viewport_width),
                    [this, &frame, &idxs, &mutex](const tbb::blocked_range<size_t>& range) {
                        for (size_t i = range.begin(); i < range.end(); ++i)
                            if (frame[i].valid()) {
                                int volume_id = frame[i].id();
                                if (0 <= volume_id && volume_id < (int)m_volumes.volumes.size()) {
                                    mutex.lock();
                                    idxs.insert(volume_id);
                                    mutex.unlock();
                                }
                            }
                    });
#else
                std::vector<GLubyte> frame(4 * px_count);
                p_ogl_manager->read_pixel(left, top, viewport_width, viewport_height, EPixelFormat::RGBA, EPixelDataType::UByte, (void*)frame.data());

                for (int i = 0; i < px_count; ++i)
                {
                    int px_id = 4 * i;
                    int volume_id = frame[px_id] + (frame[px_id + 1] << 8) + (frame[px_id + 2] << 16);
                    if (0 <= volume_id && volume_id < (int)m_volumes.volumes.size())
                        idxs.insert(volume_id);
                }
#endif // USE_PARALLEL
            }
        }

        m_hover_volume_idxs.assign(idxs.begin(), idxs.end());
        _update_volumes_hover_state();
    };

    _append_to_frame_callback(gpu_picking_callback);
}

void GLCanvas3D::_render_background() const
{
    bool use_error_color = false;
    if (wxGetApp().is_editor()) {
        use_error_color = m_dynamic_background_enabled &&
        (current_printer_technology() != ptSLA || !m_volumes.empty());

        if (!m_volumes.empty())
            use_error_color &= _is_any_volume_outside();
        else {
            //BBS: use current plater's bounding box
            //BoundingBoxf3 test_volume = (m_config != nullptr) ? print_volume(*m_config) : BoundingBoxf3();
            BoundingBoxf3 test_volume = (const_cast<GLCanvas3D*>(this))->_get_current_partplate_print_volume();
            const auto& t_gcode_viewer = get_gcode_viewer();
            const BoundingBoxf3& path_bounding_box = t_gcode_viewer.get_paths_bounding_box();
            if (empty(path_bounding_box))
                use_error_color = false;
            else
                //BBS: use previous result
                use_error_color = (test_volume.radius() > 0.0) ? m_toolpath_outside : false;
            //use_error_color &= (test_volume.radius() > 0.0) ? !test_volume.contains(path_bounding_box) : false;
        }
    }

    // Draws a bottom to top gradient over the complete screen.
    glsafe(::glDisable(GL_DEPTH_TEST));

    _init_fullscreen_mesh();

    float* background_color = m_is_dark ? DEFAULT_BG_LIGHT_COLOR_DARK : DEFAULT_BG_LIGHT_COLOR;
    float* error_background_color = m_is_dark ? ERROR_BG_LIGHT_COLOR_DARK : ERROR_BG_LIGHT_COLOR;

    const auto final_bg_color = use_error_color ? error_background_color : background_color;

    const auto& p_background_shader = wxGetApp().get_shader("background");
    if (!p_background_shader)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid Shader: background";
        return;
    }
    wxGetApp().bind_shader(p_background_shader);

    s_full_screen_mesh.set_color({ final_bg_color[0], final_bg_color[1], final_bg_color[2], 1.0f});

    s_full_screen_mesh.render_geometry();

    wxGetApp().unbind_shader();

    glsafe(::glEnable(GL_DEPTH_TEST));
}

void GLCanvas3D::_render_bed(bool bottom, bool show_axes)
{
    float scale_factor = 1.0;
#if ENABLE_RETINA_GL
    scale_factor = m_retina_helper->get_scale_factor();
#endif // ENABLE_RETINA_GL
    //bool show_texture = true;
    //BBS set axes mode
    const auto& p_main_toolbar = get_main_toolbar();
    bool b_main_toolbar_enabled = p_main_toolbar && p_main_toolbar->is_enabled();
    m_bed.set_axes_mode(b_main_toolbar_enabled && !m_gizmos.is_show_only_active_plate());
    m_bed.render(*this, bottom, scale_factor, show_axes);
}

void GLCanvas3D::_render_bed_for_picking(bool bottom)
{
    float scale_factor = 1.0;
#if ENABLE_RETINA_GL
    scale_factor = m_retina_helper->get_scale_factor();
#endif // ENABLE_RETINA_GL

    //m_bed.render_for_picking(*this, bottom, scale_factor);
}

void GLCanvas3D::_render_platelist(bool bottom, bool only_current, bool only_body, int hover_id, bool render_cali, bool show_grid) const
{
    wxGetApp().plater()->get_partplate_list().render(bottom, only_current, only_body, hover_id, render_cali, show_grid,
                                                     wxGetApp().app_config->get_bool("enable_opengl_multi_instance"));
}

void GLCanvas3D::_render_plates_for_picking() const
{
    wxGetApp().plater()->get_partplate_list().render_for_picking_pass();
}

void GLCanvas3D::_render_plane() const
{
    ;//TODO render assemble plane
}

void GLCanvas3D::_render_bvh_primary_bounds()
{
    if (!GUI::wxGetApp().app_config->get_bool("enable_bvh")) {
        return;
    }
    if (GUI::wxGetApp().app_config->get("enable_assemble_view_preview") == "Close") {
        return;
    }
    if (!wxGetApp().app_config->get_bool("show_assembly_bvh_bounds"))
        return;
#if !BBL_RELEASE_TO_PUBLIC
    if (m_canvas_type == CanvasAssembleView) {
        constexpr double assembly_vol_expand_mm = 3.0;
        float            cyan_color[3]          = { 0.0f, 1.0f, 1.0f };
        for (GLVolume *vol : m_volumes.volumes) {
            if (vol->is_wipe_tower)
                continue;
            const BoundingBoxf3 &bb = vol->transformed_bounding_box();
            if (!bb.defined)
                continue;
            BoundingBoxf3 expanded = bb;
            expanded.min -= Vec3d(assembly_vol_expand_mm, assembly_vol_expand_mm, assembly_vol_expand_mm);
            expanded.max += Vec3d(assembly_vol_expand_mm, assembly_vol_expand_mm, assembly_vol_expand_mm);
            expanded.defined = true;
            m_selection.render_bounding_box(expanded, cyan_color, 1.0);
        }
    }
#endif
    if (!s_bvh_primary_bounds.defined || s_assemble_candidate_volumes_size == 0) return;


#if ENABLE_RETINA_GL
    const float scale_factor = m_retina_helper->get_scale_factor();
#else
    const float scale_factor = 1.0f;
#endif
    float primary_color[3] = { 0.2f, 0.8f, 0.2f };
    m_selection.render_bounding_box(s_bvh_primary_bounds, primary_color, scale_factor);

    if (s_bvh_expanded_bounds.defined) {
        float expanded_color[3] = { 1.0f, 0.0f, 0.0f };
        m_selection.render_bounding_box(s_bvh_expanded_bounds, expanded_color, scale_factor);
    }
    if (s_first_primary_bounds.defined) {
        float first_primary_color[3] = { 0.0f, 0.0f, 1.0f };
        m_selection.render_bounding_box(s_first_primary_bounds, first_primary_color, scale_factor);
        /*if ((s_first_primary_bounds.min - s_bvh_primary_bounds.min).norm() < 0.1f && (s_first_primary_bounds.max - s_bvh_primary_bounds.max).norm() < 0.1f) {
            std::cout << "";//for debug
        }*/
    }
}

//BBS: add outline drawing logic
void GLCanvas3D::_render_objects(GLVolumeCollection &cur_volumes, GLVolumeCollection::ERenderType type, bool with_outline, bool in_paint_gizmo)
{
    if (m_assembly_steps && m_assembly_steps->is_show_video_title_mode())
        return;
    if (cur_volumes.empty())
        return;

    glsafe(::glEnable(GL_DEPTH_TEST));

    m_camera_clipping_plane = m_gizmos.get_clipping_plane();

    if (m_picking_enabled && !in_paint_gizmo)
        // Update the layer editing selection to the first object selected, update the current object maximum Z.
        m_layers_editing.select_object(*m_model, this->is_layers_editing_enabled() ? m_selection.get_object_idx() : -1);

    if (const BuildVolume &build_volume = m_bed.build_volume(); build_volume.valid()) {
        switch (build_volume.type()) {
        case BuildVolume::Type::Rectangle: {
            const BoundingBox3Base<Vec3d> bed_bb = build_volume.bounding_volume().inflated(BuildVolume::SceneEpsilon);
            cur_volumes.set_print_volume({0, // Rectangle
                { float(bed_bb.min.x()), float(bed_bb.min.y()), float(bed_bb.max.x()), float(bed_bb.max.y()) },
                { 0.0f, float(build_volume.printable_height()) } });
            break;
        }
        case BuildVolume::Type::Circle: {
            cur_volumes.set_print_volume({1, // Circle
                { unscaled<float>(build_volume.circle().center.x()), unscaled<float>(build_volume.circle().center.y()), unscaled<float>(build_volume.circle().radius + BuildVolume::SceneEpsilon), 0.0f },
                { 0.0f, float(build_volume.printable_height() + BuildVolume::SceneEpsilon) } });
            break;
        }
        default:
        case BuildVolume::Type::Convex:
        case BuildVolume::Type::Custom: {
            cur_volumes.set_print_volume({static_cast<int>(type),
                { -FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX },
                { -FLT_MAX, FLT_MAX } }
            );
        }
        }
        if (m_requires_check_outside_state) {
            cur_volumes.check_outside_state(build_volume, nullptr, nullptr, *m_model);
            m_requires_check_outside_state = false;
        }
    }

    if (m_use_clipping_planes)
        cur_volumes.set_z_range(-m_clipping_planes[0].get_data()[3], m_clipping_planes[1].get_data()[3]);
    else
        cur_volumes.set_z_range(-FLT_MAX, FLT_MAX);

    GLGizmosManager& gm = get_gizmos_manager();
    GLGizmoBase* current_gizmo = gm.get_current();
    if (m_canvas_type == CanvasAssembleView) {
        cur_volumes.set_clipping_plane(m_gizmos.get_assemble_view_clipping_plane().get_data());
    }
    else if (current_gizmo && !current_gizmo->apply_clipping_plane()) {
        cur_volumes.set_clipping_plane(ClippingPlane::ClipsNothing().get_data());
    }
    else {
        cur_volumes.set_clipping_plane(m_camera_clipping_plane.get_data());
    }
    if (m_canvas_type == CanvasAssembleView)
        cur_volumes.set_show_sinking_contours(false);
    else
        cur_volumes.set_show_sinking_contours(!m_gizmos.is_hiding_instances());

    const auto& shader = wxGetApp().get_shader("gouraud");
    ECanvasType canvas_type = this->m_canvas_type;
    std::array<float, 4> body_color  = canvas_type == ECanvasType::CanvasAssembleView ? std::array<float, 4>({1.0f, 1.0f, 0.0f, 1.0f}) ://yellow
                                                                                        std::array<float, 4>({1.0f, 1.0f, 1.0f, 1.0f});//white
    bool                 partly_inside_enable = canvas_type == ECanvasType::CanvasAssembleView ? false : true;
    auto printable_height_option = GUI::wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("extruder_printable_height");
    const GUI::ERenderPipelineStage render_pipeline_stage = _get_current_render_stage();

    const auto& camera = get_active_camera();
    std::vector<std::array<float, 4>> colors = get_active_colors();
    if ((GUI::ERenderPipelineStage::Silhouette == render_pipeline_stage) || shader != nullptr) {
        if (GUI::ERenderPipelineStage::Silhouette != render_pipeline_stage)
        {
            wxGetApp().bind_shader(shader);
        }
        switch (type)
        {
        default:
        case GLVolumeCollection::ERenderType::Opaque:
        {
            const GLGizmosManager& gm = get_gizmos_manager();
            if (in_paint_gizmo) {
                cur_volumes.render(
                    render_pipeline_stage, type, m_picking_enabled, camera, colors, *m_model,
                    [this](const GLVolume &volume) {
                        return true;
                    },
                    with_outline, body_color, partly_inside_enable,  nullptr);
            }
            if (dynamic_cast<GLGizmoPainterBase*>(gm.get_current()) == nullptr){
                if (m_picking_enabled && m_layers_editing.is_enabled() && (m_layers_editing.last_object_id != -1) && (m_layers_editing.object_max_z() > 0.0f) &&
                    GUI::ERenderPipelineStage::Silhouette != render_pipeline_stage) {
                    int object_id = m_layers_editing.last_object_id;
                    cur_volumes.render(
                        render_pipeline_stage, type, false, camera, colors, *m_model,[object_id](const GLVolume &volume) {
                        // Which volume to paint without the layer height profile shader?
                        return volume.is_active && (volume.is_modifier || volume.composite_id.object_id != object_id);
                        });
                    m_layers_editing.render_volumes(*this, cur_volumes);
                }
                else {
                    /*if (wxGetApp().plater()->is_wireframe_enabled()) {
                        if (wxGetApp().plater()->is_show_wireframe())
                            shader->set_uniform("show_wireframe", true);
                        else
                            shader->set_uniform("show_wireframe", false);
                    }*/
                    //BBS:add assemble view related logic
                    // do not cull backfaces to show broken geometry, if any
                    cur_volumes.render(
                        render_pipeline_stage, type, m_picking_enabled, camera, colors,
                        *m_model,[this, canvas_type](const GLVolume &volume) {
                        if (canvas_type == ECanvasType::CanvasAssembleView) {
                            return !volume.is_modifier && !volume.is_wipe_tower;
                        }
                        else {
                            return (m_render_sla_auxiliaries || volume.composite_id.volume_id >= 0);
                        }
                        },
                        with_outline, body_color, partly_inside_enable, printable_height_option ? &printable_height_option->values : nullptr);
                }
            }
            else if (GUI::ERenderPipelineStage::Silhouette != render_pipeline_stage) {
                // In case a painting gizmo is open, it should render the painted triangles
                // before transparent objects are rendered. Otherwise they would not be
                // visible when inside modifier meshes etc.
//                GLGizmosManager::EType type = gm.get_current_type();
                if (dynamic_cast<GLGizmoPainterBase*>(gm.get_current())) {
                    wxGetApp().unbind_shader();
                    gm.render_painter_gizmo();
                    wxGetApp().bind_shader(shader);
                }
            }

            break;
        }
        case GLVolumeCollection::ERenderType::Transparent:
        {
            /*if (wxGetApp().plater()->is_wireframe_enabled()) {
                if (wxGetApp().plater()->is_show_wireframe())
                    shader->set_uniform("show_wireframe", true);
                else
                    shader->set_uniform("show_wireframe", false);
            }*/
            //BBS:add assemble view related logic
            if (in_paint_gizmo) {
                cur_volumes.render(
                    render_pipeline_stage, type, false, camera, colors, *m_model,
                    [this, canvas_type](const GLVolume &volume) {
                        return true;
                    },
                    with_outline, body_color, partly_inside_enable, nullptr);
            } else {
                cur_volumes.render(
                    render_pipeline_stage, type, false, camera, colors, *m_model,
                    [this, canvas_type](const GLVolume &volume) {
                        if (canvas_type == ECanvasType::CanvasAssembleView) {
                            return !volume.is_modifier;
                        } else {
                            return true;
                        }
                    },
                    with_outline, body_color, partly_inside_enable, printable_height_option ? &printable_height_option->values : nullptr);
            }
            if (m_canvas_type == CanvasAssembleView && m_gizmos.m_assemble_view_data->model_objects_clipper()->get_position() > 0 && GUI::ERenderPipelineStage::Silhouette != render_pipeline_stage) {
                const GLGizmosManager& gm = get_gizmos_manager();
                wxGetApp().unbind_shader();
                gm.render_painter_assemble_view();
                wxGetApp().bind_shader(shader);
            }
            if (m_canvas_type == CanvasView3D && m_gizmos.is_paint_gizmo()) {
                cur_volumes.only_render_sinking(
                    render_pipeline_stage, type, false, camera, colors, *m_model,
                    [this, canvas_type](const GLVolume &volume) {
                        if (canvas_type == ECanvasType::CanvasAssembleView) {
                            return !volume.is_modifier;
                        } else {
                            return true;
                        }
                    },
                    with_outline, body_color, partly_inside_enable, printable_height_option ? &printable_height_option->values : nullptr);
            }
            break;
        }
        }

        /*if (wxGetApp().plater()->is_wireframe_enabled()) {
            shader->set_uniform("show_wireframe", false);
        }*/

        if (GUI::ERenderPipelineStage::Silhouette != render_pipeline_stage) {
            wxGetApp().unbind_shader();
        }
    }

    m_camera_clipping_plane = ClippingPlane::ClipsNothing();
}

//BBS: GUI refactor: add canvas size as parameters
void GLCanvas3D::_render_gcode(int canvas_width, int canvas_height)
{
    auto& t_gcode_viewer = get_gcode_viewer();
    t_gcode_viewer.render(canvas_width, canvas_height, SLIDER_RIGHT_MARGIN);
    IMSlider* layers_slider = t_gcode_viewer.get_layers_slider();
    IMSlider* moves_slider = t_gcode_viewer.get_moves_slider();

    if (layers_slider->is_need_post_tick_event()) {
        auto evt = new wxCommandEvent(EVT_CUSTOMEVT_TICKSCHANGED, m_canvas->GetId());
        evt->SetInt((int)layers_slider->get_post_tick_event_type());
        wxPostEvent(m_canvas, *evt);
        layers_slider->reset_post_tick_event();
    }

    if (layers_slider->is_dirty()) {
        set_volumes_z_range({layers_slider->GetLowerValueD(), layers_slider->GetHigherValueD()});
        if (t_gcode_viewer.has_data()) {
            t_gcode_viewer.set_layers_z_range({static_cast<unsigned int>(layers_slider->GetLowerValue()), static_cast<unsigned int>(layers_slider->GetHigherValue())});
        }
        layers_slider->set_as_dirty(false);
        post_event(SimpleEvent(EVT_GLCANVAS_UPDATE));
        t_gcode_viewer.update_marker_curr_move();
    }

    if (moves_slider->is_dirty()) {
        moves_slider->set_as_dirty(false);
        t_gcode_viewer.update_sequential_view_current((moves_slider->GetLowerValueD() - 1.0), static_cast<unsigned int>(moves_slider->GetHigherValueD() - 1.0));
        post_event(SimpleEvent(EVT_GLCANVAS_UPDATE));
        t_gcode_viewer.update_marker_curr_move();
    }
}

void GLCanvas3D::_render_selection() const
{
    float scale_factor = 1.0;
#if ENABLE_RETINA_GL
    scale_factor = m_retina_helper->get_scale_factor();
#endif // ENABLE_RETINA_GL

    if (!m_gizmos.is_running())
        m_selection.render(scale_factor);
}

void GLCanvas3D::_render_sequential_clearance()
{
    if (m_gizmos.is_dragging())
        return;
    auto type = m_gizmos.get_current_type();
    if (type == GLGizmosManager::EType::Undefined
        || can_sequential_clearance_show_in_gizmo()) {
        m_sequential_print_clearance.render();
    }
}

#if ENABLE_RENDER_SELECTION_CENTER
void GLCanvas3D::_render_selection_center() const
{
    m_selection.render_center(m_gizmos.is_dragging());
}
#endif // ENABLE_RENDER_SELECTION_CENTER

void GLCanvas3D::_check_and_update_toolbar_icon_scale()
{
    // Don't update a toolbar scale, when we are on a Preview
    if (wxGetApp().plater()->is_preview_shown())
    {

#if ENABLE_RETINA_GL
        auto& t_gcode_viewer = get_gcode_viewer();
        IMSlider* m_layers_slider = t_gcode_viewer.get_layers_slider();
        IMSlider* m_moves_slider = t_gcode_viewer.get_moves_slider();
        const float sc = m_retina_helper->get_scale_factor();
        m_layers_slider->set_scale(sc);
        m_moves_slider->set_scale(sc);
        t_gcode_viewer.set_scale(sc);

        auto* m_notification = wxGetApp().plater()->get_notification_manager();
        m_notification->set_scale(sc);

#endif
        return;
    }

    float scale = 1.0f;

    const auto& p_main_toolbar = get_main_toolbar();
    if (p_main_toolbar) {
        const bool auto_scale = p_main_toolbar->get_rendering_mode() == GLToolbar::EToolbarRenderingMode::Auto;
        scale = wxGetApp().toolbar_icon_scale(auto_scale);
    }
    Size cnv_size = get_canvas_size();

    //BBS: GUI refactor: GLToolbar
    float size = GLToolbar::Default_Icons_Size * scale;
    //float main_size = GLGizmosManager::Default_Icons_Size * scale;

    // Set current size for all top toolbars. It will be used for next calculations
    GLToolbar& collapse_toolbar = wxGetApp().plater()->get_collapse_toolbar();
#if ENABLE_RETINA_GL
    const float sc = m_retina_helper->get_scale_factor() * scale;
    //BBS: GUI refactor: GLToolbar
    if (p_main_toolbar) {
        p_main_toolbar->set_scale(sc);
    }

    collapse_toolbar.set_scale(sc);
    size *= m_retina_helper->get_scale_factor();

    auto* m_notification = wxGetApp().plater()->get_notification_manager();
    m_notification->set_scale(sc);
#else
    //BBS: GUI refactor: GLToolbar
    if (p_main_toolbar) {
        p_main_toolbar->set_icons_size(size);
    }
    collapse_toolbar.set_icons_size(wxGetApp().plater()->get_collapse_toolbar_size());
#endif // ENABLE_RETINA_GL
    // Update collapse toolbar
    collapse_toolbar.set_enabled(wxGetApp().plater()->get_sidebar_docking_state() != Sidebar::None);

    //BBS: GUI refactor: GLToolbar
#if BBS_TOOLBAR_ON_TOP
    float collapse_toolbar_width = collapse_toolbar.is_enabled() ? collapse_toolbar.get_width() : GLToolbar::Default_Icons_Size;

    float top_tb_width = collapse_toolbar_width;
    int items_cnt = collapse_toolbar.get_visible_items_cnt();
    if (p_main_toolbar) {
        top_tb_width += p_main_toolbar->get_width();
        items_cnt += p_main_toolbar->get_visible_items_cnt();
    }

    float noitems_width = top_tb_width - size * items_cnt; // width of separators and borders in top toolbars

    // calculate scale needed for items in all top toolbars
#ifdef __WINDOWS__
    cnv_size.set_width(cnv_size.get_width() + collapse_toolbar_width);
#endif
    float new_h_scale = (cnv_size.get_width() - noitems_width) / (items_cnt * GLToolbar::Default_Icons_Size);

    //for protect
    if (new_h_scale <= 0) {
        new_h_scale = 1;
    }

    //use the same value as horizon
    float new_v_scale = new_h_scale;
#else
    float top_tb_width = = collapse_toolbar.get_width();
    int   items_cnt = collapse_toolbar.get_visible_items_cnt();
    float noitems_width = top_tb_width - size * items_cnt; // width of separators and borders in top toolbars

    // calculate scale needed for items in all top toolbars
    float new_h_scale = (cnv_size.get_width() - noitems_width) / (items_cnt * GLToolbar::Default_Icons_Size);

    //items_cnt = m_main_toolbar.get_visible_items_cnt() + m_gizmos.get_selectable_icons_cnt() + 3; // +3 means a place for top and view toolbars and separators in gizmos toolbar

    // calculate scale needed for items in the gizmos toolbar
    if (p_main_toolbar) {
        items_cnt += p_main_toolbar->get_visible_items_cnt();
    }
    float new_v_scale = cnv_size.get_height() / (items_cnt * GLGizmosManager::Default_Icons_Size);
#endif

    // set minimum scale as a auto scale for the toolbars
    float new_scale = std::min(new_h_scale, new_v_scale);
#if ENABLE_RETINA_GL
    new_scale /= m_retina_helper->get_scale_factor();
#endif
    if (fabs(new_scale - scale) > 0.01) // scale is changed by 1% and more
        wxGetApp().set_auto_toolbar_icon_scale(new_scale);
}

void GLCanvas3D::_render_overlays()
{
     glsafe(::glDisable(GL_DEPTH_TEST));

     _check_and_update_toolbar_icon_scale();

     _render_assemble_control();

     _render_toolbar();

    if (m_layers_editing.last_object_id >= 0 && m_layers_editing.object_max_z() > 0.0f)
        m_layers_editing.render_overlay(*this);

	auto curr_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    auto curr_print_seq = curr_plate->get_real_print_seq();
    bool sequential_print = (curr_print_seq == PrintSequence::ByObject);
    std::vector<const ModelInstance*> sorted_instances;
    if (sequential_print) {
        const Print* print = fff_print();
        if (print) {
            for (const PrintObject *print_object : print->objects())
            {
                for (const PrintInstance &instance : print_object->instances())
                {
                    sorted_instances.emplace_back(instance.model_instance);
                }
            }
        }
        /*for (ModelObject* model_object : m_model->objects)
            for (ModelInstance* model_instance : model_object->instances) {
                sorted_instances.emplace_back(model_instance);
            }*/
    }
    m_labels.render(sorted_instances);
    _render_3d_navigator();
}

void GLCanvas3D::_render_style_editor()
{
    bool show_style_editor = true;
    ImGui::Begin("ImGui Style Editor", &show_style_editor);
    // You can pass in a reference ImGuiStyle structure to compare to, revert to and save to
    // (without a reference style pointer, we will use one compared locally as a reference)

    ImGui::PushItemWidth(ImGui::GetWindowWidth() * 0.50f);
    ImGui::ShowFontSelector("Fonts##Selector");
    ImGui::Separator();

    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_None))
    {
        if (ImGui::BeginTabItem("Colors"))
        {
            static int output_dest = 0;
            static bool output_only_modified = false;
            if (ImGui::Button("Export"))
            {
                if (output_dest == 0)
                    ImGui::LogToClipboard();
                else
                    ImGui::LogToTTY();

                ImGui::LogText("RenderColors:" IM_NEWLINE);
                for (int i = 0; i < RenderCol_Count; i++)
                {
                    const ImVec4& col = RenderColor::colors[i];
                    const char* name = GetRenderColName(i);
                    if (!output_only_modified || memcmp(&col, &RenderColor::colors[i], sizeof(ImVec4)) != 0)
                        ImGui::LogText("RenderColor::colors[%s]%*s= ImVec4(%.2ff, %.2ff, %.2ff, %.2ff);" IM_NEWLINE,
                            name, 23 - (int)strlen(name), "", col.x, col.y, col.z, col.w);
                }
                ImGui::LogFinish();
            }
            ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::Combo("##output_type", &output_dest, "To Clipboard\0To TTY\0");
            ImGui::SameLine(); ImGui::Checkbox("Only Modified Colors", &output_only_modified);

            static ImGuiTextFilter filter;
            filter.Draw("Filter colors", ImGui::GetFontSize() * 16);

            static ImGuiColorEditFlags alpha_flags = 0;
            if (ImGui::RadioButton("Opaque", alpha_flags == ImGuiColorEditFlags_None)) { alpha_flags = ImGuiColorEditFlags_None; } ImGui::SameLine();
            if (ImGui::RadioButton("Alpha", alpha_flags == ImGuiColorEditFlags_AlphaPreview)) { alpha_flags = ImGuiColorEditFlags_AlphaPreview; } ImGui::SameLine();
            if (ImGui::RadioButton("Both", alpha_flags == ImGuiColorEditFlags_AlphaPreviewHalf)) { alpha_flags = ImGuiColorEditFlags_AlphaPreviewHalf; } ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
            {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                ImGui::TextUnformatted("In the color list:\n"
                "Left-click on color square to open color picker,\n"
                    "Right-click to open edit options menu.");
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            ImGui::BeginChild("##colors", ImVec2(0, 0), true, ImGuiWindowFlags_AlwaysVerticalScrollbar | ImGuiWindowFlags_AlwaysHorizontalScrollbar | ImGuiWindowFlags_NavFlattened);
            ImGui::PushItemWidth(-160);
            for (int i = 0; i < RenderCol_Count; i++)
            {
                const char* name = GetRenderColName(i);
                if (!filter.PassFilter(name))
                    continue;
                ImGui::PushID(i);
                ImGui::ColorEdit4("##color", (float*)&RenderColor::colors[i], ImGuiColorEditFlags_AlphaBar | alpha_flags);
                // Tips: in a real user application, you may want to merge and use an icon font into the main font,
                // so instead of "Save"/"Revert" you'd use icons!
                // Read the FAQ and docs/FONTS.md about using icon fonts. It's really easy and super convenient!
                ImGui::SameLine(0.0f, 3.0f);
                if (ImGui::Button("Set")) {
                    GLVolume::update_render_colors();
                    PartPlate::update_render_colors();
                    GLGizmoBase::update_render_colors();
                    GLCanvas3D::update_render_colors();
                    Bed3D::update_render_colors();
                }
                ImGui::SameLine(0.0f, 3.0f);
                ImGui::TextUnformatted(name);
                ImGui::PopID();
            }
            ImGui::PopItemWidth();
            ImGui::EndChild();

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    ImGui::PopItemWidth();
    ImGui::End();
}

void GLCanvas3D::_render_volumes_for_picking() const
{
    const auto& shader = wxGetApp().get_shader("flat");
    if (!shader)
        return;

    wxGetApp().bind_shader(shader);

    static const GLfloat INV_255 = 1.0f / 255.0f;

    // do not cull backfaces to show broken geometry, if any
    glsafe(::glDisable(GL_CULL_FACE));

    Camera& camera = wxGetApp().plater()->get_picking_camera();
    const auto& view_matrix = camera.get_view_matrix();
    const auto& proj_matrix = camera.get_projection_matrix();
    shader->set_uniform("projection_matrix", proj_matrix);
    std::vector<std::array<float, 4>> colors;
    for (size_t type = 0; type < 2; ++ type) {
        GLVolumeWithIdAndZList to_render = volumes_to_render(m_volumes.volumes, (type == 0) ? GLVolumeCollection::ERenderType::Opaque : GLVolumeCollection::ERenderType::Transparent, view_matrix);
        for (const GLVolumeWithIdAndZ& volume : to_render)
	        if (!volume.first->disabled && (volume.first->composite_id.volume_id >= 0 || m_render_sla_auxiliaries)) {
                auto world_box = volume.first->transformed_bounding_box();
                if (!camera.getFrustum().intersects(world_box)) {
                    continue;
                }
		        // Object picking mode. Render the object with a color encoding the object index.
                // we reserve color = (0,0,0) for occluders (as the printbed)
                // so we shift volumes' id by 1 to get the proper color
                //BBS: remove the bed picking logic
                unsigned int id = volume.second.first;
                //unsigned int id = 1 + volume.second.first;
                unsigned int r = (id & (0x000000FF << 0)) << 0;
		        unsigned int g = (id & (0x000000FF << 8)) >> 8;
		        unsigned int b = (id & (0x000000FF << 16)) >> 16;
		        unsigned int a = picking_checksum_alpha_channel(r, g, b);
                shader->set_uniform("view_model_matrix", view_matrix * volume.first->world_matrix());
                std::array<float, 4> t_color{ (GLfloat)r * INV_255, (GLfloat)g * INV_255, (GLfloat)b * INV_255, (GLfloat)a * INV_255 };
                shader->set_uniform("uniform_color", t_color);
                volume.first->picking = true;
                volume.first->render(camera, colors, *m_model); // colors is no use here
                volume.first->picking = false;
            }
    }

    wxGetApp().unbind_shader();

    glsafe(::glEnable(GL_CULL_FACE));
}

void GLCanvas3D::_render_current_gizmo() const
{
    //BBS update inv_zoom
    GLGizmoBase::INV_ZOOM = (float)get_active_camera().get_inv_zoom();
    m_gizmos.render_current_gizmo();
}

//BBS: GUI refactor: GLToolbar adjust
//when rendering, {0, 0} is at the center, left-up is -0.5, 0.5, right-up is 0.5, -0.5
void GLCanvas3D::_render_main_toolbar()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return;
    }
    if (!p_main_toolbar->is_enabled())
        return;
    if (is_assembly_play_or_export_mode())
        return;
    // In assembly view, hide the gizmo toolbar while editing a real step card (OverallPreview keeps it visible).
    /*if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps &&
        !m_assembly_steps->is_overall_preview_mode())
        return;*/
    const auto& t_camera = get_active_camera();

    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        float inv_zoom = (float)t_camera.get_inv_zoom();
        const auto& t_viewport = t_camera.get_viewport();
        float top = 0.5f * (float)t_viewport[3] * inv_zoom;
        float left = 0.5f * m_paint_toolbar_width * inv_zoom;
        p_main_toolbar->set_position(top, left);
    }
    else {
        float inv_zoom = (float)t_camera.get_inv_zoom();
        const auto& t_viewport = t_camera.get_viewport();
        float left = get_main_toolbar_left(t_viewport[2], inv_zoom);
        if (is_collapse_toolbar_on_left()) {
            p_main_toolbar->set_offset(get_collapse_toolbar_width() * 2.0f);
        }
        else {
            p_main_toolbar->set_offset(0.0f);
        }
    }
    p_main_toolbar->render(t_camera);
    if (m_toolbar_highlighter.m_render_arrow){
        p_main_toolbar->render_arrow(m_toolbar_highlighter.m_toolbar_item);
    }
}

//BBS: GUI refactor: GLToolbar adjust
//when rendering, {0, 0} is at the center, {-0.5, 0.5} at the left-up
void GLCanvas3D::_render_imgui_select_plate_toolbar()
{
    if (!m_sel_plate_toolbar.is_enabled()) {
        if (!m_render_preview)
            m_render_preview = true;
        return;
    }

    _update_imgui_select_plate_toolbar();

    IMToolbarItem* all_plates_stats_item = m_sel_plate_toolbar.m_all_plates_stats_item;

    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    for (int i = 0; i < plate_list.get_plate_count(); i++) {
        if (i < m_sel_plate_toolbar.m_items.size()) {
            if (i == plate_list.get_curr_plate_index() && !all_plates_stats_item->selected)
                m_sel_plate_toolbar.m_items[i]->selected = true;
            else
                m_sel_plate_toolbar.m_items[i]->selected = false;

            m_sel_plate_toolbar.m_items[i]->percent = plate_list.get_plate(i)->get_slicing_percent();

            if (plate_list.get_plate(i)->is_slice_result_valid()) {
                if (plate_list.get_plate(i)->is_slice_result_ready_for_print())
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICED;
                else
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
            }
            else {
                if ((plate_list.get_plate(i)->has_printable_instances() && !plate_list.get_plate(i)->can_slice())
                    || plate_list.get_plate(i)->has_outside_object()
                    || wxGetApp().plater()->sidebar().has_broken_mixed_filament(plate_list.get_plate(i)))
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
                else {
                    if (plate_list.get_plate(i)->get_slicing_percent() < 0.0f)
                        m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::UNSLICED;
                    else
                        m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICING;
                }
            }
        }
    }
    if (m_sel_plate_toolbar.show_stats_item) {
        all_plates_stats_item->percent = 0.0f;

        size_t sliced_plates_cnt = 0;
        for (auto plate : plate_list.get_nonempty_plate_list()) {
            if (plate->is_slice_result_valid() && plate->is_slice_result_ready_for_print())
                sliced_plates_cnt++;
        }
        all_plates_stats_item->percent = (float)(sliced_plates_cnt) / (float)(plate_list.get_nonempty_plate_list().size()) * 100.0f;

        if (all_plates_stats_item->percent == 0.0f)
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::UNSLICED;
        else if (sliced_plates_cnt == plate_list.get_nonempty_plate_list().size())
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICED;
        else if (all_plates_stats_item->percent < 100.0f)
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICING;

        for (auto toolbar_item : m_sel_plate_toolbar.m_items) {
            if(toolbar_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
                all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
                all_plates_stats_item->selected = false;
                break;
            }
        }

        // Changing parameters does not invalid all plates, need extra logic to validate
        bool gcode_result_valid = true;
        for (auto gcode_result : plate_list.get_nonempty_plates_slice_results()) {
            if (gcode_result->moves.size() == 0) {
                gcode_result_valid = false;
            }
        }
        auto& t_gcode_viewer = get_gcode_viewer();
        if (all_plates_stats_item->selected && all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICED && gcode_result_valid) {
            t_gcode_viewer.render_all_plates_stats(plate_list.get_nonempty_plates_slice_results());
            m_can_show_navigator = false;
            m_render_preview = false;
        }
        else{
            t_gcode_viewer.render_all_plates_stats(plate_list.get_nonempty_plates_slice_results(), false);
            m_render_preview = true;
        }
    }else
        m_render_preview = true;

    // places the toolbar on the top_left corner of the 3d scene
#if ENABLE_RETINA_GL
    float f_scale  = m_retina_helper->get_scale_factor();
#else
    float f_scale  = 1.0;
#endif
    Size cnv_size = get_canvas_size();
    auto canvas_w = float(cnv_size.get_width());
    auto canvas_h = float(cnv_size.get_height());

    m_sel_plate_toolbar.set_icon_size(100.0f * f_scale, 100.0f * f_scale);

    float button_width = m_sel_plate_toolbar.icon_width;
    float button_height = m_sel_plate_toolbar.icon_height;

    float frame_padding = 1.0f * f_scale;
    float margin_size = 4.0f * f_scale;
    float button_margin = frame_padding;

    const float y_offset = is_collapse_toolbar_on_left() ? (get_collapse_toolbar_height() + 5) : 0;
    // Make sure the window does not overlap the 3d navigator
    auto window_height_max = canvas_h - y_offset;
    if (wxGetApp().show_3d_navigator()) {
        float sc = get_scale();
#ifdef WIN32
        const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
        sc *= (float) dpi / (float) DPI_DEFAULT;
#endif // WIN32
        window_height_max -= (128 * sc + 5);
    }

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    int item_count = m_sel_plate_toolbar.m_items.size() + (m_sel_plate_toolbar.show_stats_item ? 1 : 0);
    bool show_scroll = item_count * (button_height + frame_padding * 2.0f + button_margin) - button_margin + 22.0f * f_scale > window_height_max ? true : false;
    show_scroll = m_sel_plate_toolbar.is_display_scrollbar && show_scroll;
    float window_height = std::min(item_count * (button_height + (frame_padding + margin_size) * 2.0f + button_margin) - button_margin + 28.0f * f_scale, window_height_max);
    float window_width = m_sel_plate_toolbar.icon_width + margin_size * 2 + (show_scroll ? 28.0f * f_scale : 20.0f * f_scale);

    ImVec4 window_bg = ImVec4(0.82f, 0.82f, 0.82f, 0.5f);
    ImVec4 button_active = ImVec4(0.12f, 0.56f, 0.92, 1.0f);
    ImVec4 button_hover = ImVec4(0.67f, 0.67f, 0.67, 1.0f);
    ImVec4 scroll_col = ImVec4(0.77f, 0.77f, 0.77f, 1.0f);
    //ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.f, 0.f, 0.f, 1.0f));
    //use white text as the background switch to black
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, window_bg);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, window_bg);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, scroll_col);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, scroll_col);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, scroll_col);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_active);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hover);

    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);

    imgui.set_next_window_pos(canvas_w * 0, canvas_h * 0 + y_offset, ImGuiCond_Always, 0, 0);
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);

    if (show_scroll)
        imgui.begin(_L("Select Plate"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
    else
        imgui.begin(_L("Select Plate"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
    ImGui::SetWindowFontScale(1.2f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f * f_scale);

    ImVec2 size = ImVec2(button_width, button_height); // Size of the image we want to make visible
    ImVec4 bg_col = ImVec4(128.0f, 128.0f, 128.0f, 0.0f);
    ImVec4 tint_col = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);               // No tint
    ImVec2 margin = ImVec2(margin_size, margin_size);

    if(m_sel_plate_toolbar.show_stats_item)
    {
        // draw image
        ImVec2 button_start_pos = ImGui::GetCursorScreenPos();

        if (all_plates_stats_item->selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, button_active);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_active);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_active);
        }
        else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(128.0f, 128.0f, 128.0f, 0.0f));
            if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_Button));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            }
            else {
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_hover);
            }
        }

        ImVec4 text_clr;
        ImTextureID btn_texture_id;
        if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::UNSLICED || all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICING || all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED)
        {
            text_clr = ImVec4(0, 174.0f / 255.0f, 66.0f / 255.0f, 0.2f);
            btn_texture_id = (ImTextureID)(intptr_t)(all_plates_stats_item->image_texture_transparent.get_id());
        }
        else
        {
            text_clr = ImVec4(0, 174.0f / 255.0f, 66.0f / 255.0f, 1);
            btn_texture_id = (ImTextureID)(intptr_t)(all_plates_stats_item->image_texture.get_id());
        }
        imgui.disabled_begin(wxGetApp().plater()->get_helio_process_status() == Slic3r::HelioBackgroundProcess::State::STATE_RUNNING);
        if (ImGui::ImageButton2(btn_texture_id, size, {0,0}, {1,1}, frame_padding, bg_col, tint_col, margin)) {
            if (all_plates_stats_item->slice_state != IMToolbarItem::SliceState::SLICE_FAILED) {
                if (m_process && !m_process->running()) {
                    for (int i = 0; i < m_sel_plate_toolbar.m_items.size(); i++) {
                        m_sel_plate_toolbar.m_items[i]->selected = false;
                    }
                    all_plates_stats_item->selected = true;
                    wxGetApp().plater()->update(true, true);
                    wxCommandEvent evt = wxCommandEvent(EVT_GLTOOLBAR_SLICE_ALL);
                    wxPostEvent(wxGetApp().plater(), evt);
                }
            }
        }
        imgui.disabled_end();
        if (!all_plates_stats_item->selected) {
            m_can_show_navigator = true;
        }
        ImGui::PopStyleColor(3);

        ImVec2 start_pos = ImVec2(button_start_pos.x + frame_padding + margin.x, button_start_pos.y + frame_padding + margin.y);
        if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::UNSLICED) {
            ImVec2 size = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(0, 0, 0, 80));
        }
        else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICING) {
            ImVec2 size = ImVec2(button_width, button_height * all_plates_stats_item->percent / 100.0f);
            ImVec2 rect_start_pos = ImVec2(start_pos.x, start_pos.y + size.y);
            ImVec2 rect_end_pos = ImVec2(start_pos.x + button_width, start_pos.y + button_height);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, rect_end_pos, IM_COL32(0, 0, 0, 10));
            ImGui::GetWindowDrawList()->AddRectFilled(rect_start_pos, rect_end_pos, IM_COL32(0, 0, 0, 80));
        }
        else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
            ImVec2 size = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(40, 1, 1, 64));
            ImGui::GetWindowDrawList()->AddRect(start_pos, end_pos, IM_COL32(208, 27, 27, 255), 0.0f, 0, 1.0f);
        }
        else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICED) {
            ImVec2 size = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(0, 0, 0, 10));
        }

        // draw text
        GImGui->FontSize = 15.0f;
        ImGui::PushStyleColor(ImGuiCol_Text, text_clr);
        ImVec2 text_size = ImGui::CalcTextSize(("All Plates"));
        ImVec2 text_start_pos = ImVec2(start_pos.x + (button_width - text_size.x) / 2, start_pos.y + 3.0f * button_height / 5.0f);
        ImGui::RenderText(text_start_pos, ("All Plates"));
        text_size = ImGui::CalcTextSize(("Stats"));
        text_start_pos = ImVec2(start_pos.x + (button_width - text_size.x) / 2, text_start_pos.y + ImGui::GetTextLineHeight());
        ImGui::RenderText(text_start_pos, ("Stats"));
        ImGui::PopStyleColor();
        ImGui::SetWindowFontScale(1.2f);
    }

    ImVec4 error_text_clr = ImVec4(1, 0, 0, 1);
    for (int i = 0; i < m_sel_plate_toolbar.m_items.size(); i++) {
        IMToolbarItem* item = m_sel_plate_toolbar.m_items[i];

        // draw image
        ImVec2 button_start_pos = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        ImVec2 uv0 = ImVec2(0.0f, 1.0f);    // UV coordinates for lower-left
        ImVec2 uv1 = ImVec2(1.0f, 0.0f);    // UV coordinates in our texture

        auto button_pos = ImGui::GetCursorPos();
        ImGui::SetCursorPos(button_pos + margin);

        ImGui::Image(item->texture_id, size, uv0, uv1, tint_col);

        ImGui::SetCursorPos(button_pos);

        // invisible button
        auto button_size = size + margin + margin + ImVec2(2 * frame_padding, 2 * frame_padding);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f * f_scale);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.0f, .0f, .0f, .0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.0f, .0f, .0f, .0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.0f, .0f, .0f, .0f));
        if (item->selected) {
            ImGui::PushStyleColor(ImGuiCol_Border, button_active);
        }
        else {
            if (ImGui::IsMouseHoveringRect(button_start_pos, button_start_pos + button_size)) {
                ImGui::PushStyleColor(ImGuiCol_Border, button_hover);
            }
            else {
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(.0f, .0f, .0f, .0f));
            }
        }
        imgui.disabled_begin(wxGetApp().plater()->get_helio_process_status() == Slic3r::HelioBackgroundProcess::State::STATE_RUNNING);
        if(ImGui::Button("##invisible_button", button_size)){
            if (m_process && !m_process->running()) {
                all_plates_stats_item->selected = false;
                item->selected = true;
                // begin to slicing plate
                if (item->slice_state != IMToolbarItem::SliceState::SLICED)
                    wxGetApp().plater()->update(true, true);
                wxCommandEvent* evt = new wxCommandEvent(EVT_GLTOOLBAR_SELECT_SLICED_PLATE);
                evt->SetInt(i);
                wxQueueEvent(wxGetApp().plater(), evt);
            }
        }
        imgui.disabled_end();
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();

        ImVec2 start_pos = ImVec2(button_start_pos.x + frame_padding + margin.x, button_start_pos.y + frame_padding + margin.y);
        if (item->slice_state == IMToolbarItem::SliceState::UNSLICED) {
            ImVec2 size = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(0, 0, 0, 80));
        } else if (item->slice_state == IMToolbarItem::SliceState::SLICING) {
            ImVec2 size = ImVec2(button_width, button_height * item->percent / 100.0f);
            ImVec2 rect_start_pos = ImVec2(start_pos.x, start_pos.y + size.y);
            ImVec2 rect_end_pos = ImVec2(start_pos.x + button_width, start_pos.y + button_height);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, rect_end_pos, IM_COL32(0, 0, 0, 10));
            ImGui::GetWindowDrawList()->AddRectFilled(rect_start_pos, rect_end_pos, IM_COL32(0, 0, 0, 80));
        } else if (item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
            ImVec2 size    = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(250, 0, 0, 64));
            ImGui::GetWindowDrawList()->AddRect(start_pos, end_pos, IM_COL32(208, 27, 27, 255), 0.0f, 0, 1.0f);
        } else if (item->slice_state == IMToolbarItem::SliceState::SLICED) {
            ImVec2 size = ImVec2(button_width, button_height);
            ImVec2 end_pos = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, IM_COL32(0, 0, 0, 10));
        }
        // draw text
        if (item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
            ImGui::PushStyleColor(ImGuiCol_Text, error_text_clr);
            ImVec2 text_start_pos = ImVec2(start_pos.x + 10.0f, start_pos.y + 8.0f);
            ImGui::RenderText(text_start_pos, std::to_string(i + 1).c_str());
            ImGui::PopStyleColor();

        } else {
            ImVec2 text_start_pos = ImVec2(start_pos.x + 10.0f, start_pos.y + 8.0f);
            ImGui::RenderText(text_start_pos, std::to_string(i + 1).c_str());
        }
        ImGui::PopID();
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(5);

    ImVec2 window_pos  = ImGui::GetWindowPos();
    ImVec2 window_size = ImGui::GetWindowSize();
    ImVec2 window_max  = ImVec2(window_pos.x + window_size.x + 25, window_pos.y + window_size.y);
    ImRect window_rect(window_pos, window_max);
    if (ImGui::IsWindowHovered() || window_rect.Contains(ImGui::GetMousePos())) {
        m_sel_plate_toolbar.is_display_scrollbar = true;
    } else {
        m_sel_plate_toolbar.is_display_scrollbar = false;
    }

    imgui.end();
}

void GLCanvas3D::_render_assembly_view_thumbnail_toolbar()
{
    auto close_assembly_notifications = []() {
        auto *notify_mgr = wxGetApp().plater() ? wxGetApp().plater()->get_notification_manager() : nullptr;
        if (notify_mgr) {
            notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
            notify_mgr->close_notification_of_type(NotificationType::BBLAssemblyFarFromOrigin);
        }
    };
    const std::string  current_enable_assemble_view_preview = GUI::wxGetApp().app_config->get("enable_assemble_view_preview");
    if (current_enable_assemble_view_preview == "Close" || m_volumes.volumes.size() < 2 || m_layers_editing.is_enabled()) {
        close_assembly_notifications();
        return;
    }
    // Popup itself is raised in active_view(). Close it once the canvas is no longer the assembly view.
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        auto *notify_mgr = wxGetApp().plater() ? wxGetApp().plater()->get_notification_manager() : nullptr;
        if (notify_mgr)
            notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
        s_isolated_notification_shown = false;
    }
    if (m_canvas_type == ECanvasType::CanvasAssembleView && !s_bvh_primary_bounds.defined) {
        close_assembly_notifications();
    }
    if (m_canvas_type != ECanvasType::CanvasView3D) {
        return;
    }
    if (s_enable_bvh != GUI::wxGetApp().app_config->get_bool("enable_bvh")) {
        s_enable_bvh = GUI::wxGetApp().app_config->get_bool("enable_bvh");
        wxGetApp().plater()->get_partplate_list().reset_thumbnail_assembly_view_data();
    }
    _update_assembly_view_thumbnail();
    bool auto_mode_should_close = GUI::wxGetApp().app_config->get("enable_assemble_view_preview") == "Auto" && s_assemble_ratio < 80;
    if (auto_mode_should_close) {
        if (m_canvas_type != ECanvasType::CanvasAssembleView) {
            close_assembly_notifications();
        }
        return;
    }
    if (!s_enable_bvh) {//should show thumbnail and not return
        close_assembly_notifications();
    }
    if (m_gizmos.is_running() || m_assembly_view_thumbnail.m_items.empty() || s_assemble_candidate_volumes_size < 2) {
        return;
    }

    //UI setting
    const float sc = get_scale();
    const int window_width  = int(148 * sc);
    const int window_height = int(148 * sc);
    const int thumb_width   = int(140 * sc);
    const int thumb_height  = int(140 * sc);
    const int thumb_pos_x = int(4 * sc);
    const int thumb_pos_y = int(4 * sc);
    const int btn_pos_x = int(7 * sc);
    const int btn_pos_y = int(122 * sc);
    const int choose_btn_pos_y = int(118 * sc);
    const int btn_size  = int(20 * sc);
    const int choose_btn_size = int(24 * sc);
    const int help_btn_pos_x = window_width - btn_size - int(7 * sc);
    const int help_btn_pos_y = btn_pos_y;
    //get_assembly_view_button_info
    auto btn_info = get_assembly_view_button_info();
    //create imgui window
    ImGuiWrapper &imgui         = *wxGetApp().imgui();
    Size cnv_size              = get_canvas_size();
    auto open_assembly_view = [this]() {
        this->open_assembly_view();
    };

    const float window_pos_y = btn_info.y + btn_info.height + 10.0f * sc;
    const float max_window_x = (float)std::max(5, cnv_size.get_width() - window_width - 5);
    const float window_pos_x = std::max(5.0f, std::min(btn_info.x, max_window_x));
    imgui.set_next_window_pos((int)window_pos_x, (int)window_pos_y, ImGuiCond_Always, 0, 0);
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, m_is_dark ? ImVec4(57 / 255.0f, 60 / 255.0f, 60 / 255.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 77.0f / 255.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * sc);

    imgui.begin(std::string("RenderAssemblyViewThumb"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse); //

    // Render thumbnails from m_assembly_view_thumbnail.m_items
    auto item_iso = m_assembly_view_thumbnail.m_items[0];//different index for different thumb
    auto item     = item_iso;
    bool image_hovered = false;
    bool choose_button_hovered = false;
    if (item && item->texture_id) {
        ImVec2 size     = ImVec2((float)thumb_width, (float)thumb_height);
        ImVec2 uv0      = ImVec2(0.0f, 1.0f);
        ImVec2 uv1      = ImVec2(1.0f, 0.0f);
        ImVec4 tint_col = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        ImU32  bg_col   = m_is_dark ? IM_COL32(68, 68, 70, 255) : IM_COL32(212, 212, 212, 212);

        // Center the image in the window
        ImGui::SetCursorPos(ImVec2((float)thumb_pos_x, (float)thumb_pos_y));
        ImVec2 image_pos = ImGui::GetCursorScreenPos();
        ImRect choose_button_rect(image_pos + ImVec2(float(btn_pos_x - thumb_pos_x), float(choose_btn_pos_y - thumb_pos_y)),
                                  image_pos + ImVec2(float(btn_pos_x - thumb_pos_x + choose_btn_size), float(choose_btn_pos_y - thumb_pos_y + choose_btn_size)));
        ImRect help_button_rect(image_pos + ImVec2(float(help_btn_pos_x - thumb_pos_x), float(help_btn_pos_y - thumb_pos_y)),
                                image_pos + ImVec2(float(help_btn_pos_x - thumb_pos_x + btn_size), float(help_btn_pos_y - thumb_pos_y + btn_size)));
        ImGui::GetWindowDrawList()->AddRectFilled(image_pos, ImVec2(image_pos.x + size.x, image_pos.y + size.y), bg_col);
        ImGui::Image(item->texture_id, size, uv0, uv1, tint_col);
        ImGui::SetCursorPos(ImVec2((float)thumb_pos_x, (float)thumb_pos_y));
        if (ImGui::InvisibleButton("assembly_view_thumbnail_click", size)) {
            if (!choose_button_rect.Contains(ImGui::GetIO().MousePos) && !help_button_rect.Contains(ImGui::GetIO().MousePos)) {
                open_assembly_view();
            }
        }
        image_hovered = ImGui::IsItemHovered() && !choose_button_rect.Contains(ImGui::GetIO().MousePos) && !help_button_rect.Contains(ImGui::GetIO().MousePos);
        ImGui::SetItemAllowOverlap();
    }

    // Render view menu button at bottom left.
    GLGizmosManager::MENU_ICON_NAME selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO_DARK : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO;
    switch (m_assembly_view_preview_angle) {
    case Camera::ViewAngleType::Top:    selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_TOP_DARK    : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_TOP; break;
    case Camera::ViewAngleType::Bottom: selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_BOTTOM_DARK : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_BOTTOM; break;
    case Camera::ViewAngleType::Front:  selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_FRONT_DARK  : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_FRONT; break;
    case Camera::ViewAngleType::Rear:   selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_REAR_DARK   : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_REAR; break;
    case Camera::ViewAngleType::Left:   selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_LEFT_DARK   : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_LEFT; break;
    case Camera::ViewAngleType::Right:  selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_RIGHT_DARK  : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_RIGHT; break;
    case Camera::ViewAngleType::Iso:
    default:                            selected_view_icon = m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO_DARK    : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO; break;
    }
    ImTextureID normal_id = m_gizmos.get_icon_texture_id(selected_view_icon);
    ImTextureID help_id   = m_gizmos.get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_VIEW_HELP);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 0});
    ImVec2 button_icon_size = ImVec2((float)btn_size, (float)btn_size);
    ImVec2 choose_icon_size   = ImVec2((float)choose_btn_size, (float)choose_btn_size);
    int    choose_icon_margin = int(2 * sc);
    ImGui::SetCursorPos(ImVec2((float)btn_pos_x, (float)choose_btn_pos_y));
    ImVec2 choose_button_pos = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(choose_button_pos, ImVec2(choose_button_pos.x + choose_icon_size.x, choose_button_pos.y + choose_icon_size.y),
                                              m_is_dark ? IM_COL32(68, 68, 70, 255) : IM_COL32(0, 0, 0, 26), 4.0f * sc);
    ImGui::GetWindowDrawList()->AddImage(normal_id, ImVec2(choose_button_pos.x + choose_icon_margin, choose_button_pos.y + choose_icon_margin),
                                         ImVec2(choose_button_pos.x + choose_btn_size - choose_icon_margin, choose_button_pos.y + choose_btn_size - choose_icon_margin));
    if (ImGui::InvisibleButton("assembly_view_preview_menu_button", choose_icon_size)) {
        m_show_assembly_view_preview_menu = !m_show_assembly_view_preview_menu;
    }
    choose_button_hovered = ImGui::IsItemHovered();
    ImGui::SetItemAllowOverlap();

    bool help_button_hovered = false;
    ImGui::SetCursorPos(ImVec2(help_btn_pos_x, help_btn_pos_y));
    if (ImGui::ImageButton3(help_id, help_id, button_icon_size, ImVec2(0, 0), ImVec2(1, 1), -1, ImVec4(0, 0, 0, 0), ImVec4(1, 1, 1, 1), ImVec2(0, 0))) {
        bool is_zh = wxGetApp().app_config->get("language") == "zh_CN";
        if (is_zh) {
            wxLaunchDefaultBrowser("https://wiki.bambulab.com/zh/bambu-studio/assembly-view");
        } else {
            wxLaunchDefaultBrowser("https://wiki.bambulab.com/en/bambu-studio/assembly-view");
        }
    }
    help_button_hovered = ImGui::IsItemHovered();
    if (choose_button_hovered) {
        auto temp_tooltip = _L("Change camera perspective");
        auto width        = ImGui::CalcTextSize(temp_tooltip.c_str()).x + imgui.scaled(2.0f);
        imgui.tooltip(temp_tooltip, width);
    }
    else if (help_button_hovered) {
        auto temp_tooltip = _L("Go to Wiki");
        auto width        = ImGui::CalcTextSize(temp_tooltip.c_str()).x + imgui.scaled(2.0f);
        imgui.tooltip(temp_tooltip, width);
    }
#if !BBL_RELEASE_TO_PUBLIC
    else if (image_hovered) {
        if (!s_isolated_volumes.empty()) {
            auto temp_tooltip = (boost::format(_u8L("Current assembly rate: %1%%%, volume rate: %2%%%")) % s_assemble_ratio % s_assemble_volume_ratio).str();
            auto width = ImGui::CalcTextSize(temp_tooltip.c_str()).x + imgui.scaled(2.0f);
            imgui.tooltip(temp_tooltip, width);
        }
    }
#endif

    if (image_hovered)
        set_cursor(Hand);
    else if (m_cursor_type == Hand)
        set_cursor(Standard);
    ImGui::PopStyleVar(2);

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    imgui.end();

    _render_assembly_view_preview_menu(window_pos_x, window_pos_y, (float)window_width, (float)window_height);
}

void GLCanvas3D::_render_assembly_view_preview_menu(float anchor_x, float anchor_y, float anchor_width, float anchor_height)
{
    if (!m_show_assembly_view_preview_menu) {
        return;
    }

    struct PreviewMenuItem {
        Camera::ViewAngleType             angle;
        GLGizmosManager::MENU_ICON_NAME   icon;
        std::string                       label;
    };

    const PreviewMenuItem items[] = {
        { Camera::ViewAngleType::Top,    m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_TOP_DARK    : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_TOP,    _utf8(_CTX(L_CONTEXT("Top", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Bottom, m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_BOTTOM_DARK : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_BOTTOM, _utf8(_CTX(L_CONTEXT("Bottom", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Front,  m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_FRONT_DARK  : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_FRONT,  _utf8(_CTX(L_CONTEXT("Front", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Rear,   m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_REAR_DARK   : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_REAR,   _utf8(_CTX(L_CONTEXT("Back", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Left,   m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_LEFT_DARK   : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_LEFT,   _utf8(_CTX(L_CONTEXT("Left", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Right,  m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_RIGHT_DARK  : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_RIGHT,  _utf8(_CTX(L_CONTEXT("Right", "Camera"), "Camera")) },
        { Camera::ViewAngleType::Iso,    m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO_DARK    : GLGizmosManager::MENU_ICON_NAME::IC_VIEW_ISO,    _utf8(_CTX(L_CONTEXT("Isometric", "Camera"), "Camera")) },
    };

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    Size          cnv_size = get_canvas_size();
    const float   sc = get_scale();
    const float   row_height = 28.0f * sc;
    const float   row_spacing = 2.0f * sc;
    const float   win_padding = 12.0f * sc;
    const ImVec2  icon_size(20.0f * sc, 20.0f * sc);
    const float   icon_gap = 6.0f * sc;
    const float   row_pad_x = 2.0f * sc;
    const float   row_inset = 24.0f * sc;
    const float   text_right_margin = 8.0f * sc;

    float max_text_width = 0.0f;
    for (const PreviewMenuItem& item : items)
        max_text_width = std::max(max_text_width, ImGui::CalcTextSize(item.label.c_str()).x);

    const float   dynamic_width = row_pad_x + icon_size.x + icon_gap + icon_size.x + icon_gap + max_text_width + text_right_margin + row_inset;
    const float   menu_width = std::max(168.0f * sc, dynamic_width);
    const float   menu_height = win_padding * 2.0f + row_height * 7.0f + row_spacing * 6.0f + sc * 12;
    float         menu_pos_x = anchor_x + anchor_width - menu_width;
    float         menu_pos_y = anchor_y + anchor_height + 6.0f * sc;
    if (menu_pos_x + menu_width > cnv_size.get_width() - 5.0f)
        menu_pos_x = cnv_size.get_width() - menu_width - 5.0f;
    if (menu_pos_y + menu_height > cnv_size.get_height() - 5.0f)
        menu_pos_y = std::max(5.0f, anchor_y - menu_height - 6.0f * sc);
    menu_pos_x = std::max(5.0f, menu_pos_x);

    imgui.set_next_window_pos(menu_pos_x, menu_pos_y, ImGuiCond_Always, 0, 0);
    imgui.set_next_window_size(menu_width, menu_height, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, m_is_dark ? ImVec4(45 / 255.0f, 45 / 255.0f, 49 / 255.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 77.0f / 255.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, m_is_dark ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : ImVec4(38.0f / 255.0f, 46.0f / 255.0f, 48.0f / 255.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(win_padding, win_padding));

    imgui.begin(std::string("AssemblyViewPreviewMenu"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove |
                                              ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);

    ImTextureID ok_id = m_gizmos.get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_VIEW_OK);
    for (const PreviewMenuItem& item : items) {
        const bool selected = item.angle == m_assembly_view_preview_angle;
        ImGui::PushID((int)item.angle);
        ImVec2 row_pos = ImGui::GetCursorScreenPos();
        const float row_content_w = menu_width - row_inset;
        if (ImGui::InvisibleButton("##assembly_view_preview_item", ImVec2(row_content_w, row_height))) {
            if (m_assembly_view_preview_angle != item.angle) {
                m_assembly_view_preview_angle     = item.angle;
                m_show_assembly_view_preview_menu = false;
                wxGetApp().plater()->get_partplate_list().reset_thumbnail_assembly_view_data();
                set_as_dirty();
                request_extra_frame();
            }
        }
        bool hovered = ImGui::IsItemHovered();
        if (hovered || selected) {
            ImU32 bg = m_is_dark ? (hovered ? IM_COL32(55, 55, 59, 255) : IM_COL32(10, 10, 10, 255))
                                  : (hovered ? IM_COL32(240, 240, 240, 255) : IM_COL32(248, 248, 248, 255));
            ImGui::GetWindowDrawList()->AddRectFilled(row_pos, ImVec2(row_pos.x + row_content_w, row_pos.y + row_height), bg, 4.0f * sc);
        }
        ImGui::SetCursorScreenPos(ImVec2(row_pos.x + row_pad_x, row_pos.y + (row_height - icon_size.y) * 0.5f));
        if (selected)
            ImGui::Image(ok_id, icon_size);
        else
            ImGui::Dummy(icon_size);
        ImGui::SameLine(0.0f, icon_gap);
        ImGui::Image(m_gizmos.get_icon_texture_id(item.icon), icon_size);
        ImGui::SameLine(0.0f, icon_gap);
        {
            const char *label_begin = item.label.c_str();
            const char *label_end   = label_begin + item.label.size();
            const ImVec2 text_pos   = ImGui::GetCursorScreenPos();
            const float  text_max_x = row_pos.x + row_content_w - text_right_margin;
            const ImVec2 text_size  = ImGui::CalcTextSize(label_begin, label_end);
            const ImVec2 text_box_size(std::max(0.0f, text_max_x - text_pos.x), icon_size.y);
            const bool   is_truncated = text_size.x > text_box_size.x;

            ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), text_pos, ImVec2(text_pos.x + text_box_size.x, text_pos.y + text_box_size.y),
                                      text_max_x, text_max_x, label_begin, label_end, &text_size);
            ImGui::Dummy(text_box_size);

            if (is_truncated && ImGui::IsMouseHoveringRect(text_pos, ImVec2(text_pos.x + text_box_size.x, text_pos.y + text_box_size.y))) {
                auto width = ImGui::CalcTextSize(item.label.c_str()).x + imgui.scaled(2.0f);
                imgui.tooltip(item.label, width);
            }
        }
        ImGui::PopID();
        if (item.angle != Camera::ViewAngleType::Iso)
            ImGui::Dummy(ImVec2(0.0f, row_spacing));
    }

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
    imgui.end();
}

void GLCanvas3D::_create_assembly_steps_from_step_import_tree(
    const std::vector<StepImportTreeNode>& step_nodes,
    const std::string&                            source_path)
{
    if (m_model == nullptr || !m_assembly_steps || step_nodes.empty())
        return;
    m_assembly_steps->set_input(wxGetApp().imgui(), m_model, &get_active_camera(), &m_selection, &m_volumes);
    m_assembly_steps->create_assembly_steps_from_step_import_tree(step_nodes, source_path);
}

bool GLCanvas3D::_allow_sync_in_assemble_view()
{
    if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps) {
        return  m_assembly_steps->allow_sync_in_assemble_view();
    }
    return true;
}

bool GLCanvas3D::is_assembly_play_or_export_mode() const
{
    return m_assembly_steps && m_assembly_steps->is_play_or_export_mode();
}

void GLCanvas3D::_try_update_selected_keyframe()
{
    if (m_canvas_type == ECanvasType::CanvasAssembleView && m_assembly_steps) {
        m_assembly_steps->try_update_selected_keyframe();
    }
}

void GLCanvas3D::_render_assembly_steps_view()
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView)
        return;
    if (!m_model || m_model->objects.empty() || !m_assembly_steps)//limit CanvasAssembleView
        return;
    m_assembly_steps->set_in_assembly_view(m_canvas_type == ECanvasType::CanvasAssembleView);
    m_assembly_steps->set_input(wxGetApp().imgui(), m_model, &get_active_camera(), &m_selection, &m_volumes, m_gizmos.get_current_type() != GLGizmosManager::Undefined);

    m_assembly_steps->set_render_input(m_is_dark, Slic3r::resources_dir() + "/images/", get_scale());
    const Size cnv_sz = get_canvas_size();
    // Feed the top gizmo/main toolbar's on-screen rect (logical px) so the guide
    // panel / export button can dodge it. The toolbar items' render_rect is in world
    // coords (centered origin); convert to canvas px the same way _render_return_toolbar
    // does: screen_x = 0.5*w + worldX*zoom, screen_y = 0.5*h - worldY*zoom.
    {
        float tb_x0 = 0.f, tb_y0 = 0.f, tb_x1 = 0.f, tb_y1 = 0.f;
        const auto &p_main_toolbar = get_main_toolbar();
        if (p_main_toolbar && p_main_toolbar->is_enabled() && !is_assembly_play_or_export_mode()) {
            const float canvas_w = static_cast<float>(cnv_sz.get_width());
            const float canvas_h = static_cast<float>(cnv_sz.get_height());
            const float zoom     = (float) get_active_camera().get_zoom();
            float wl = FLT_MAX, wr = -FLT_MAX, wb = FLT_MAX, wt = -FLT_MAX;
            bool  any = false;
            for (const auto &item : p_main_toolbar->get_items()) {
                if (!item || !item->is_visible() || item->is_separator())
                    continue;
                const float *rr = item->render_rect; // left, right, bottom, top (world)
                wl = std::min(wl, rr[0]);
                wr = std::max(wr, rr[1]);
                wb = std::min(wb, rr[2]);
                wt = std::max(wt, rr[3]);
                any = true;
            }
            if (any) {
                tb_x0 = 0.5f * canvas_w + wl * zoom;
                tb_x1 = 0.5f * canvas_w + wr * zoom;
                tb_y0 = 0.5f * canvas_h - wt * zoom; // world top  -> screen top
                tb_y1 = 0.5f * canvas_h - wb * zoom; // world bottom -> screen bottom
            }
        }
        m_assembly_steps->set_gizmo_toolbar_rect(tb_x0, tb_y0, tb_x1, tb_y1);
    }
    m_assembly_steps->render_main(static_cast<float>(cnv_sz.get_width()), static_cast<float>(cnv_sz.get_height()));
}

void GLCanvas3D::_render_return_toolbar()
{
    if (!m_return_toolbar.is_enabled())
        return;
    if (is_assembly_play_or_export_mode())
        return;
    if (m_assembly_steps)
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::ReturnToolbar, ImVec2(0, 0), ImVec2(0, 0));

    float font_size = ImGui::GetFontSize();
    ImVec2 real_size = ImVec2(font_size * 4, font_size * 1.7);
    ImVec2 button_icon_size = ImVec2(font_size * 1.3, font_size * 1.3);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    Size cnv_size = get_canvas_size();
    auto canvas_w = float(cnv_size.get_width());
    auto canvas_h = float(cnv_size.get_height());
    float window_width = real_size.x + button_icon_size.x + imgui.scaled(2.0f);
    float window_height = button_icon_size.y + imgui.scaled(2.0f);
    float window_pos_x  = 30.0f + (is_collapse_toolbar_on_left() ? (get_collapse_toolbar_width() + 5.f) : 0);
    float window_pos_y = 14.0f;
    // In assemble view the new "Assembly Structure" panel occupies the top-left corner; dock the return toolbar to its right edge with a small gap so the two never overlap.
    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        const float anchor_x = m_assembly_steps->get_assembly_structure_right_x();
        if (anchor_x > 0.f) {
            window_pos_x = anchor_x + 8.0f * get_scale();
            window_pos_y = 20.f;
        }
    }
    {//solve ui overlap issue
        if (m_canvas_type == ECanvasType::CanvasView3D) {
            float       zoom      = (float) get_active_camera().get_zoom();
            float       left_pos = 0.0f;
            const auto& p_main_toolbar = get_main_toolbar();
            if (p_main_toolbar) {
                left_pos = p_main_toolbar->get_item("add")->render_rect[0];
            }
            const float toolbar_x = 0.5 * canvas_w + left_pos * zoom;
            const float margin    = 5;
            if (toolbar_x < window_width + margin * 3) {
                window_pos_x = 5.0f;
                window_pos_y = 2.0f;
                if (p_main_toolbar) {
                    window_pos_y += p_main_toolbar->get_height();
                }
            }
        }
    }
    imgui.set_next_window_pos(window_pos_x, window_pos_y, ImGuiCond_Always, 0, 0);
#ifdef __WINDOWS__
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);
#endif

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 18.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.149f, 0.180f, 0.188f, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.149f, 0.180f, 0.188f, 0.15f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.149f, 0.180f, 0.188f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));

    imgui.begin(_L("Assembly Return"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);

    if (m_assembly_steps && m_canvas_type == ECanvasType::CanvasAssembleView) {
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::ReturnToolbar, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    }

    float button_width = 20;
    float button_height = 20;
    ImVec2 size = ImVec2(button_width, button_height); // Size of the image we want to make visible
    ImVec2 uv0 = ImVec2(0.0f, 0.0f);
    ImVec2 uv1 = ImVec2(1.0f, 1.0f);

    ImVec4 bg_col = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec4 tint_col = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    ImVec2 margin = ImVec2(10.0f, 5.0f);

    if (ImGui::ImageTextButton(real_size,_utf8(L("return")).c_str(), m_return_toolbar.get_return_texture_id(), button_icon_size, uv0, uv1, -1, bg_col, tint_col, margin)) {
        if (m_canvas_type == ECanvasType::CanvasView3D) {
            deselect_all();
        } else if (m_canvas_type == ECanvasType::CanvasAssembleView) {
            if (m_gizmos.get_current_type() != GLGizmosManager::Undefined) {
                exit_gizmo();
            } else {
                _exit_assembly_to_3d_view();
            }
        }
    }
    if (ImGui::IsItemHovered()) {
        wxString tip;
        if (m_canvas_type == ECanvasType::CanvasView3D) {
            tip = _L("Exit current gizmo editing");
        } else if (m_canvas_type == ECanvasType::CanvasAssembleView) {
            if (m_gizmos.get_current_type() != GLGizmosManager::Undefined)
                tip = _L("Exit current gizmo editing");
            else
                tip = _L("Return to prepare view");
        }
        auto width = ImGui::CalcTextSize(tip.c_str()).x + imgui.scaled(2.0f);
        imgui.tooltip(tip, width);
    }
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(1);

    imgui.end();
}

void GLCanvas3D::_render_fit_camera_toolbar()
{
    const bool is_assembly_fit = (m_canvas_type == ECanvasType::CanvasAssembleView) && m_assembly_steps;
    if (is_assembly_fit)
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::FitCamera, ImVec2(0, 0), ImVec2(0, 0));
    if (is_assembly_play_or_export_mode())
        return;
    float  font_size        = ImGui::GetFontSize();
    ImVec2 button_icon_size = ImVec2(font_size * 2.5, font_size * 2.5);

    ImGuiWrapper &imgui         = *wxGetApp().imgui();

    bool is_assembly = (m_canvas_type == ECanvasType::CanvasAssembleView);
    int  button_count = is_assembly ? 5 : 2;
    float window_width  = button_icon_size.x * button_count + imgui.scaled(2.0f) * button_count;
    float window_height = button_icon_size.y + imgui.scaled(2.0f);

    Size cnv_size              = get_canvas_size();
    m_fit_camrea_button_pos[1] = cnv_size.get_height() - button_icon_size[1] - 20 * m_sc;
    imgui.set_next_window_pos(m_fit_camrea_button_pos[0], m_fit_camrea_button_pos[1], ImGuiCond_Always, 0, 0);
#ifdef __WINDOWS__
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);
#endif

    imgui.begin(_L("Fit camera"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);//

    // The toolbar holds Fit Camera, the assembly camera lock, and the lens controls.
    if (is_assembly_fit) {
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::FitCamera, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    }

    ImTextureID normal_id = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_FIT_CAMERA_DARK : GLGizmosManager::MENU_ICON_NAME::IC_FIT_CAMERA);
    ImTextureID hover_id  = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_FIT_CAMERA_DARK_HOVER : GLGizmosManager::MENU_ICON_NAME::IC_FIT_CAMERA_HOVER);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 0});

    if (ImGui::ImageButton3(normal_id, hover_id, button_icon_size, ImVec2(0, 0), ImVec2(1, 1),  -1,
                           ImVec4(0, 0, 0, 0), ImVec4(1, 1, 1, 1), ImVec2(10, 0))) {
        zoom_to_fit();
    }
    if (ImGui::IsItemHovered()) {
        auto temp_tooltip = _L("Fit camera to scene or selected object.");
        auto width        = ImGui::CalcTextSize(temp_tooltip.c_str()).x + imgui.scaled(2.0f);
        imgui.tooltip(temp_tooltip, width);
    }

    if (is_assembly) {
        // Tight gap to the fit-camera button (default SameLine spacing ~8 px feels
        ImGui::SameLine(0, 2.0f * m_sc);

        // Camera lock toggle icon — sourced from resources/images/{camera_lock,camera_unlock}.svg.Lazy-loaded once (this function runs inside the GL render loop so the context is live).
        static ImTextureID s_camera_lock_id        = (ImTextureID)0;
        static ImTextureID s_camera_lock_dark_id   = (ImTextureID)0;
        static ImTextureID s_camera_unlock_id      = (ImTextureID)0;
        static ImTextureID s_camera_unlock_dark_id = (ImTextureID)0;
        if (s_camera_lock_id == (ImTextureID)0)
            IMTexture::load_from_svg_file(Slic3r::resources_dir() + "/images/camera_lock.svg",      64, 64, s_camera_lock_id);
        if (s_camera_lock_dark_id == (ImTextureID)0)
            IMTexture::load_from_svg_file(Slic3r::resources_dir() + "/images/camera_lock_dark.svg", 64, 64, s_camera_lock_dark_id);
        if (s_camera_unlock_id == (ImTextureID)0)
            IMTexture::load_from_svg_file(Slic3r::resources_dir() + "/images/camera_unlock.svg",      64, 64, s_camera_unlock_id);
        if (s_camera_unlock_dark_id == (ImTextureID)0)
            IMTexture::load_from_svg_file(Slic3r::resources_dir() + "/images/camera_unlock_dark.svg", 64, 64, s_camera_unlock_dark_id);

        // Default shows the unlock icon; hovering swaps to the lock icon (dark-aware).
        // ImageButton3 paints lock_hover_id while hovered and reverts on exit.
        const ImTextureID lock_normal_id = m_is_dark ? s_camera_unlock_dark_id : s_camera_unlock_id;
        const ImTextureID lock_hover_id  = m_is_dark ? s_camera_lock_dark_id   : s_camera_lock_id;

        // Match fit-camera button geometry exactly: same image size AND same
        const ImVec2 lock_btn_size = button_icon_size;
        const ImVec2 lock_btn_padding(10, 0); // same as the fit-camera button

        // ImageButton3 paints lock_normal_id (unlock) by default and swaps to
        // lock_hover_id (lock) while hovered, reverting automatically on exit.
        bool lock_clicked = ImGui::ImageButton3(lock_normal_id, lock_hover_id, lock_btn_size,
                                                ImVec2(0, 0), ImVec2(1, 1), -1,
                                                ImVec4(0, 0, 0, 0), ImVec4(1, 1, 1, 1), lock_btn_padding);
        if (lock_clicked && m_assembly_steps) {
            m_assembly_steps->auto_recommend_camera_for_current_view();
        }
        if (ImGui::IsItemHovered()) {
            auto tip   = _L("Auto recommend camera angle(Only works when the assembly step function is active)");
            auto width = ImGui::CalcTextSize(tip.c_str()).x + imgui.scaled(2.0f);
            imgui.tooltip(tip, width);
        }
    }

    ImGui::PopStyleVar(2);

    static ImTextureID camera_icon = (ImTextureID)0;
    if (camera_icon == (ImTextureID)0)
        IMTexture::load_from_svg_file(Slic3r::resources_dir() + "/images/viewport_camera.svg", 64, 64, camera_icon);

    ImGui::SameLine();
    if (ImGui::InvisibleButton("ViewportCamera", button_icon_size))
        ImGui::OpenPopup("ViewportLens");
    const ImVec2 camera_button_pos = ImGui::GetItemRectMin();
    const bool lens_open = ImGui::IsPopupOpen("ViewportLens");
    const bool camera_hovered = ImGui::IsItemHovered();
    const float radius = 0.5f * button_icon_size.x;
    const ImVec2 center(camera_button_pos.x + radius, camera_button_pos.y + radius);
    const ImU32 background = m_is_dark ? IM_COL32(52, 52, 52, 230) : IM_COL32(255, 255, 255, 220);
    const ImU32 camera_tint = lens_open || camera_hovered ? IM_COL32(0, 174, 66, 255) :
        m_is_dark ? IM_COL32(224, 224, 224, 255) : IM_COL32(107, 107, 107, 255);
    const float icon_radius = 0.55f * radius;
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddCircleFilled(center, radius, background);
    draw_list->AddImage(camera_icon, ImVec2(center.x - icon_radius, center.y - icon_radius),
        ImVec2(center.x + icon_radius, center.y + icon_radius), ImVec2(0, 0), ImVec2(1, 1), camera_tint);
    if (camera_hovered && !lens_open) {
        const auto tip = _L("Viewport camera");
        imgui.tooltip(tip, ImGui::CalcTextSize(into_u8(tip).c_str()).x + imgui.scaled(2.0f));
    }

    if (lens_open) {
        const auto perspective_label = _utf8("Perspective");
        const auto orthographic_label = _utf8("Orthographic");
        const auto focal_label = _utf8("Focal length (35 mm equivalent)");
        const auto camera_target_label = _utf8("Camera target");
        const auto plate_center_label = _utf8("Plate center");
        const auto at_mouse_label = _utf8("At mouse");
        const bool show_orbit_controls = !is_assembly && !m_gizmos.is_paint_gizmo();
        const auto& style = ImGui::GetStyle();
        const float radio_pair_spacing =
            2.0f * (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x) + style.ItemSpacing.x;
        const float projection_width = ImGui::CalcTextSize(perspective_label.c_str()).x +
            ImGui::CalcTextSize(orthographic_label.c_str()).x + radio_pair_spacing;
        const float orbit_pair_width = ImGui::CalcTextSize(camera_target_label.c_str()).x +
            ImGui::CalcTextSize(plate_center_label.c_str()).x + radio_pair_spacing;
        const float orbit_width = orbit_pair_width + ImGui::CalcTextSize(at_mouse_label.c_str()).x +
            ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + style.ItemSpacing.x;
        const float gap = 0.5f * font_size;
        const float content_width = std::max({projection_width, ImGui::CalcTextSize(focal_label.c_str()).x,
                                              show_orbit_controls ? orbit_width : 0.0f});
        const float desired_width = std::ceil(content_width + 2.0f * style.WindowPadding.x);
        const float viewport_width = ImGui::GetIO().DisplaySize.x;
        const float popup_width = std::min(desired_width, std::max(1.0f, viewport_width - 2.0f * gap));
        const float popup_x = std::clamp(camera_button_pos.x, gap, std::max(gap, viewport_width - popup_width - gap));
        const float popup_bottom = camera_button_pos.y - gap;
        ImGui::SetNextWindowSize(ImVec2(popup_width, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(popup_width, std::max(1.0f, popup_bottom - gap)));
        ImGui::SetNextWindowPos(ImVec2(popup_x, popup_bottom), ImGuiCond_Always, ImVec2(0, 1));
        if (ImGui::BeginPopup("ViewportLens", ImGuiWindowFlags_NoMove)) {
            Camera& camera = get_active_camera();
            const bool perspective = camera.get_type() == Camera::EType::Perspective;
            const bool single_row = ImGui::GetContentRegionAvail().x >= projection_width;
            if (ImGui::RadioButton(perspective_label.c_str(), perspective) && !perspective) {
                camera.set_type(Camera::EType::Perspective);
                request_extra_frame();
            }
            if (single_row)
                ImGui::SameLine();
            if (ImGui::RadioButton(orthographic_label.c_str(), !perspective) && perspective) {
                camera.set_type(Camera::EType::Ortho);
                request_extra_frame();
            }

            if (camera.get_type() == Camera::EType::Perspective) {
                ImGui::TextWrapped("%s", focal_label.c_str());
                ImGui::SetNextItemWidth(-FLT_MIN);
                float focal_length = float(camera.get_focal_length_mm());
                if (ImGui::SliderFloat("##FocalLength", &focal_length, Camera::MinFocalLengthMm, Camera::MaxFocalLengthMm,
                                      "%.1f mm", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
                    camera.set_focal_length_mm(focal_length);
                    wxGetApp().app_config->set("viewport_focal_length_mm", float_to_string_decimal_point(camera.get_focal_length_mm()));
                    request_extra_frame();
                }
            }
            if (show_orbit_controls) {
                ImGui::Separator();
                ImGui::TextWrapped("%s", _utf8("Orbit around").c_str());
                auto& config = *wxGetApp().app_config;
                const auto orbit_mode = get_viewport_orbit_mode(config);
                const float available_width = ImGui::GetContentRegionAvail().x;
                const auto orbit_choice = [&](const std::string& label, ViewportOrbitMode mode, const char* value) {
                    if (ImGui::RadioButton(label.c_str(), orbit_mode == mode) && orbit_mode != mode) {
                        config.set("viewport_orbit_mode", value);
                        request_extra_frame();
                    }
                };
                orbit_choice(camera_target_label, ViewportOrbitMode::CameraTarget, "camera_target");
                if (available_width >= orbit_pair_width)
                    ImGui::SameLine();
                orbit_choice(plate_center_label, ViewportOrbitMode::PlateCenter, "plate_center");
                if (available_width >= orbit_width)
                    ImGui::SameLine();
                orbit_choice(at_mouse_label, ViewportOrbitMode::AtMouse, "at_mouse");
                if (orbit_mode == ViewportOrbitMode::AtMouse) {
                    bool alt_only = config.get_bool("viewport_orbit_at_mouse_alt_only");
                    ImGui::Indent();
                    if (ImGui::Checkbox(_utf8("Only with Alt key").c_str(), &alt_only)) {
                        config.set_bool("viewport_orbit_at_mouse_alt_only", alt_only);
                        request_extra_frame();
                    }
                    ImGui::Unindent();
                }
            }
            ImGui::EndPopup();
        }
    }

    imgui.end();
}

void GLCanvas3D::_render_collapse_toolbar() const
{
    auto &     plater              = *wxGetApp().plater();
    const auto sidebar_docking_dir = plater.get_sidebar_docking_state();
    if (sidebar_docking_dir == Sidebar::None) {
        return;
    }
    GLToolbar& collapse_toolbar = wxGetApp().plater()->get_collapse_toolbar();

    const auto& t_camera = get_active_camera();
    collapse_toolbar.render(t_camera);
}

//BBS reander assemble toolbar
void GLCanvas3D::_render_paint_toolbar() const
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView)
        return;
    if (is_assembly_play_or_export_mode())
        return;
    // Hide filament swatches while a non-OverallPreview step card is selected.
    if (m_assembly_steps && !m_assembly_steps->is_overall_preview_mode()) {
        m_paint_toolbar_width = 0.0f;
        return;
    }
#if ENABLE_RETINA_GL
    float f_scale = m_retina_helper->get_scale_factor();
#else
    float f_scale = 1.0f;
#endif
    float em_unit = wxGetApp().em_unit() / 10.0f;

    std::vector<std::string> colors = wxGetApp().plater()->get_extruder_colors_from_plater_config();
    int extruder_num = colors.size();
    std::vector<std::string> filament_display_names;
    {
        auto preset_bundle = wxGetApp().preset_bundle;
        for (const auto& filament_name : preset_bundle->filament_presets) {
            std::string display_filament_type;
            if (Preset* preset = preset_bundle->filaments.find_preset(filament_name))
                preset->config.get_filament_type(display_filament_type);
            filament_display_names.push_back(std::move(display_filament_type));
        }
        while ((int)filament_display_names.size() < extruder_num)
            filament_display_names.push_back("");
    }

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const float canvas_w = float(get_canvas_size().get_width());
    // Match sidebar filament swatch size (PresetComboBoxes: FromDIP(20)).
    const float paint_btn_side = 20.0f * f_scale * em_unit;
    const ImVec2 button_size(paint_btn_side, paint_btn_side);
    const float spacing = paint_btn_side * 0.22f;
    const float paint_to_toolbar_offset = 50.0f * em_unit * f_scale; // gap to main toolbar

    const float scrollbar_size = 0.375f * button_size.x;
    const ImVec4 window_bg = m_is_dark ? ImGuiWrapper::COL_WINDOW_BG_DARK : ImGuiWrapper::COL_WINDOW_BG;
    const ImU32 border_col = m_is_dark ? IM_COL32(207, 207, 207, 255) : IM_COL32(130, 130, 128, 255);

    constexpr float kPaintSwatchBorderDeltaE = 12.f;
    constexpr float kPaintSwatchBorderWidth  = 1.f;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(spacing, spacing));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, spacing));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, scrollbar_size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, window_bg);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, window_bg);
    const ImVec4 scrollbar_grab = ImVec4(0.42f, 0.42f, 0.42f, 1.00f);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, scrollbar_grab);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, scrollbar_grab);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, scrollbar_grab);

    imgui.set_next_window_pos(0.5f * canvas_w, 0, ImGuiCond_Always, 0.5f, 0.0f);
    const float min_paint_toolbar_width = 2 * spacing + button_size.x;
    float side_margin = 0.0f;
    if (m_assembly_steps) {
        // Return button may be hidden; its rect is then 0 and the structure panel edge applies.
        const float left_right_x = std::max(m_assembly_steps->get_return_toolbar_right_x(),
                                            m_assembly_steps->get_assembly_structure_right_x());
        if (left_right_x > 0.f)
            side_margin = std::max(side_margin, left_right_x + spacing);
        const float right_left_x = m_assembly_steps->get_right_overlay_left_x();
        if (right_left_x > 0.f)
            side_margin = std::max(side_margin, (canvas_w - right_left_x) + spacing);
    }
    float constraint_window_width = std::max(min_paint_toolbar_width, canvas_w - 2 * side_margin);

    const float btn_stride_x = button_size.x + spacing;
    auto calc_max_per_row = [&](float width) {
        return std::clamp((int)std::floor((width - spacing) / btn_stride_x), 1, 32);
    };
    int max_per_row = calc_max_per_row(constraint_window_width);
    const bool need_scrollbar = extruder_num > 2 * max_per_row;
    if (need_scrollbar)
        max_per_row = calc_max_per_row(constraint_window_width - scrollbar_size);
    const float constraint_window_height = 2.f * button_size.y + 2.85f * spacing;
    ImGui::SetNextWindowSizeConstraints({ 0, 0 }, { constraint_window_width, constraint_window_height });

    int window_flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollWithMouse;
    if (!need_scrollbar)
        window_flags |= ImGuiWindowFlags_NoScrollbar;
    imgui.begin(_L("Paint Toolbar"), window_flags);

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const bool disabled = !wxGetApp().plater()->can_fillcolor();

    for (int i = 0; i < extruder_num; i++) {
        if ((i % max_per_row) > 0)
            ImGui::SameLine();

        ImGuiFilament::FilamentIconButtonOpts opts;
        opts.size               = button_size;
        opts.disabled           = disabled;
        opts.hover_ring         = false;
        opts.fallback_hex_color = colors[i].c_str();
        if (ImGuiFilament::filament_icon_button(i, opts))
            wxPostEvent(m_canvas, IntEvent(EVT_GLTOOLBAR_FILLCOLOR, i + 1));

        const bool is_close_to_bg = ImGuiFilament::is_close_to_background(i, window_bg, kPaintSwatchBorderDeltaE);
        if (is_close_to_bg)
            draw_list->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), border_col, 0.f, 0, kPaintSwatchBorderWidth);

        if (!disabled && ImGui::IsItemHovered()) {
            wxString tooltip_text;
            if (!filament_display_names[i].empty())
                tooltip_text = wxString(filament_display_names[i].c_str(), wxConvUTF8);
            if (!tooltip_text.empty())
                tooltip_text += "\n";
            tooltip_text += _L("Shortcut Key ") + std::to_string(i + 1);
            if (is_close_to_bg) {
                tooltip_text += "\n";
                tooltip_text += _L("This border is used to distinguish it from the background");
            }
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 10.0f * f_scale, 6.0f * f_scale });
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.0f * f_scale);
            imgui.tooltip(tooltip_text, ImGui::GetFontSize() * 20.0f);
            ImGui::PopStyleVar(2);
        }
    }

    m_paint_toolbar_width = ImGui::GetWindowWidth() + paint_to_toolbar_offset;
    imgui.end();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(5);
}

float GLCanvas3D::_show_assembly_tooltip_information(float caption_max, float x, float y) const
{
    ImGuiWrapper *imgui     = wxGetApp().imgui();
    ImTextureID normal_id = m_gizmos.get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_TOOLBAR_TOOLTIP);
    ImTextureID hover_id  = m_gizmos.get_icon_texture_id(GLGizmosManager::MENU_ICON_NAME::IC_TOOLBAR_TOOLTIP_HOVER);

    caption_max += imgui->calc_text_size(": ").x + 35.f;

    float  font_size   = ImGui::GetFontSize();
    ImVec2 button_size = ImVec2(font_size * 1.8, font_size * 1.3);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, ImGui::GetStyle().FramePadding.y});
    ImGui::ImageButton3(normal_id, hover_id, button_size);

    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip2(ImVec2(x, y));
        auto draw_text_with_caption = [this, &imgui, & caption_max](const wxString &caption, const wxString &text) {
            imgui->text_colored(ImGuiWrapper::COL_ACTIVE, caption);
            ImGui::SameLine(caption_max);
            imgui->text_colored(ImGuiWrapper::COL_WINDOW_BG, text);
        };

        for (const auto &t : std::array<std::string, 3>{"object_selection", "part_selection", "number_key"}) {
            draw_text_with_caption(m_assembly_view_desc.at(t + "_caption") + ": ", m_assembly_view_desc.at(t));
        }
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar(2);
    auto same_line_size = button_size.x * 1.8;//with an space size
    ImGui::SameLine(same_line_size);
    same_line_size = imgui->calc_text_size("|").x + same_line_size + imgui->calc_text_size("  ").x;
    imgui->text_colored(ImGuiWrapper::COL_ACTIVE, "|");
    ImGui::SameLine(same_line_size);
    return same_line_size;
}

//BBS
void GLCanvas3D::_render_assemble_control()
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        GLVolume::explosion_ratio = m_explosion_ratio = 1.0;
        return;
    }
    if (m_assembly_steps)
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::AssembleControl, ImVec2(0, 0), ImVec2(0, 0));
    if (is_assembly_play_or_export_mode())
        return;
    if (m_gizmos.get_current_type() == GLGizmosManager::EType::MmuSegmentation || m_assembly_steps && m_assembly_steps->has_selected_step_node()) {
        m_gizmos.m_assemble_view_data->model_objects_clipper()->set_position(0.0, true);
        return;
    }

    ImGuiWrapper* imgui = wxGetApp().imgui();

    ImGuiWrapper::push_toolbar_style(get_scale());

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());

    const float text_padding = 7.0f;
    const float text_size_x = std::max(imgui->calc_text_size(_L("Reset direction")).x + 2 * ImGui::GetStyle().FramePadding.x,
        std::max(imgui->calc_text_size(_L("Explosion Ratio")).x, imgui->calc_text_size(_L("Section View")).x));
    const float slider_width = 60.0f;
    const float value_size = imgui->calc_text_size("3.00").x + text_padding * 2;
    const float item_spacing = imgui->get_item_spacing().x;
    ImVec2 window_padding = ImGui::GetStyle().WindowPadding;

    imgui->set_next_window_pos(canvas_w / 2, canvas_h - 10.0f * get_scale(), ImGuiCond_Always, 0.5f, 1.0f);
    imgui->begin(_L("Assemble Control"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    if (m_assembly_steps) {
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        m_assembly_steps->set_assembly_overlay_rect(AssemblyStepsUtils::AssemblyOverlayRect::AssembleControl, wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    }

    ImGui::AlignTextToFramePadding();
    float tip_icon_size;
    {
        float caption_max = 0.f;
        for (const auto &t : std::array<std::string, 3>{"object_selection", "part_selection", "number_key"}) {
            caption_max = std::max(caption_max, imgui->calc_text_size(m_assembly_view_desc.at(t + "_caption")).x);
        }
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float text_y =imgui->calc_text_size(_L("part selection")).y;
        float get_cur_x = pos.x;
        float get_cur_y = pos.y - ImGui::GetFrameHeight() - 4 * text_y;
        tip_icon_size =_show_assembly_tooltip_information(caption_max, get_cur_x, get_cur_y);
    }
    float same_line_width = tip_icon_size;
    {
        float clp_dist = m_gizmos.m_assemble_view_data->model_objects_clipper()->get_position();
        if (clp_dist == 0.f) {
            ImGui::AlignTextToFramePadding();
            imgui->text(_L("Section View"));
        }
        else {
            if (imgui->button(_L("Reset direction"))) {
                wxGetApp().CallAfter([this]() {
                    m_gizmos.m_assemble_view_data->model_objects_clipper()->set_position(-1., false);
                    });
            }
        }
        same_line_width += (text_size_x + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(slider_width);
        bool view_slider_changed = imgui->bbl_slider_float_style("##clp_dist", &clp_dist, 0.f, 1.f, "%.2f", 1.0f, true);

        same_line_width += (slider_width + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(value_size);
        bool view_input_changed = ImGui::BBLDragFloat("##clp_dist_input", &clp_dist, 0.05f, 0.0f, 0.0f, "%.2f");

        if (view_slider_changed || view_input_changed)
            m_gizmos.m_assemble_view_data->model_objects_clipper()->set_position(clp_dist, true);

        same_line_width += (value_size + item_spacing * 2);
    }
    {
        const bool disable_explosion = m_assembly_steps && m_assembly_steps->has_selected_node();
        auto temp_x = imgui->calc_text_size(_L("Explosion Ratio")).x;
        ImGui::SameLine(same_line_width);
        imgui->disabled_begin(disable_explosion);
        ImGui::PushItemWidth(temp_x);
        imgui->text(_L("Explosion Ratio"));

        same_line_width +=   (temp_x + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(slider_width);
        bool explosion_slider_changed = imgui->bbl_slider_float_style("##ratio_slider", &m_explosion_ratio, 1.0f, 3.0f, "%1.2f");

        same_line_width +=  (slider_width + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(value_size);
        bool explosion_input_changed = ImGui::BBLDragFloat("##ratio_input", &m_explosion_ratio, 0.1f, 1.0f, 3.0f, "%1.2f");
        imgui->disabled_end();
        same_line_width    +=   (value_size + item_spacing*2);
    }
    // Keep label->combo and combo->next-label gaps explicit. ImGui's default item spacing is too large for this compact assemble toolbar.
    const float one_space_gap = imgui->calc_text_size(" ").x;
    const float label_combo_gap = one_space_gap;
    const float combo_group_gap = one_space_gap * 2.0f;
    auto calc_bbl_combo_widths = [imgui](const std::vector<std::string>& items) {
        float max_text_width = 0.0f;
        for (const std::string& item : items)
            max_text_width = std::max(max_text_width, imgui->calc_text_size(item).x);

        const float arrow_size = ImGui::GetFrameHeight();
        const float visible_width = arrow_size + max_text_width + 2.0f * ImGui::GetStyle().FramePadding.x;
        // BBLBeginCombo renders the visible frame as CalcItemWidth() - 2 * arrow_size.
        return std::make_pair(visible_width + 2.0f * arrow_size, visible_width);
    };
    {
        ImGui::SameLine(same_line_width);
        // input
        std::vector<std::string> modes = {_u8L("Object"), _u8L("Part")};
        int selection_idx = m_selection.get_mode() == Selection::Instance ? 0 : 1;
        auto label         = _u8L("Selection Mode") + ":" ;
        auto label_width   = imgui->calc_text_size(label).x ;
        const char *selected_str = (selection_idx >= 0 && selection_idx < int(modes.size())) ? modes[selection_idx].c_str() : "";
        const auto combo_widths = calc_bbl_combo_widths(modes);
        const float combo_item_width = combo_widths.first;
        const float combo_visible_width = combo_widths.second;

        //render imgui
        ImGui::AlignTextToFramePadding();
        imgui->text(label);
        same_line_width = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + label_combo_gap;
        ImGui::SameLine(same_line_width);
        ImGui::SetNextItemWidth(combo_item_width);
        size_t selection_out = selection_idx;
        ImGuiWrapper::push_combo_style(get_scale());
        if (ImGui::BBLBeginCombo(("##" + label).c_str(), selected_str, 0)) {
            for (size_t line_idx = 0; line_idx < modes.size(); ++line_idx) {
                ImGui::PushID(int(line_idx));
                if (ImGui::Selectable("", line_idx == selection_idx))
                    selection_out = line_idx;

                ImGui::SameLine();
                ImGui::Text("%s", modes[line_idx].c_str());
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGuiWrapper::pop_combo_style();
        if (selection_idx != selection_out) {//do
            if (selection_out == 0) { m_selection.unlock_volume_selection_mode(); }
            m_selection.set_volume_selection_mode(selection_out == 1 ? Selection::Volume : Selection::Instance);
            m_selection.set_mode(selection_out == 1 ? Selection::Volume : Selection::Instance);
            if (selection_out == 1) { m_selection.lock_volume_selection_mode(); }
        }
        same_line_width += (combo_visible_width + combo_group_gap);
    }
    imgui->end();

    ImGuiWrapper::pop_toolbar_style();

    //BBS check ratio changed
    if (m_explosion_ratio != GLVolume::explosion_ratio) {
        for (GLVolume* volume : m_volumes.volumes) {
            volume->set_bounding_boxes_as_dirty();
        }
        GLVolume::explosion_ratio = m_explosion_ratio;
    }
}
void GLCanvas3D::_render_assemble_info() const
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        return;
    }

    if (m_selection.is_empty()) {
        return;
    }

    ImGuiWrapper* imgui = wxGetApp().imgui();
    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());
    float space_size = imgui->get_style_scaling() * 8.0f;
    float caption_max = imgui->calc_text_size(_L("Total Volume:")).x + 3 * space_size;

    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = io.Fonts->Fonts[0];
    float origScale = font->Scale;
    font->Scale = 1.2;
    ImGui::PushFont(font);
    ImGui::PopFont();
    float margin = 10.0f * get_scale();
    imgui->set_next_window_pos(canvas_w - margin, canvas_h - margin, ImGuiCond_Always, 1.0f, 1.0f);
    ImGuiWrapper::push_toolbar_style(get_scale());
    imgui->begin(_L("Assembly Info"), ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
    font->Scale = origScale;
    ImGui::PushFont(font);
    ImGui::PopFont();

    double size0 = m_selection.get_bounding_box().size()(0);
    double size1 = m_selection.get_bounding_box().size()(1);
    double size2 = m_selection.get_bounding_box().size()(2);
    if (!m_selection.is_empty()) {
        ImGui::Text(_L("Volume:").ToUTF8()); ImGui::SameLine(caption_max);
        ImGui::Text("%.2f", size0 * size1 * size2);
        ImGui::Text(_L("Size:").ToUTF8()); ImGui::SameLine(caption_max);
        ImGui::Text("%.2f x %.2f x %.2f", size0, size1, size2);
    }
    imgui->end();
    ImGuiWrapper::pop_toolbar_style();
}

#if ENABLE_SHOW_CAMERA_TARGET
void GLCanvas3D::_render_camera_target() const
{
    const auto& p_flat_shader = wxGetApp().get_shader("flat");
    if (!p_flat_shader)
        return;

    double half_length = 5.0;

    if (!m_camera_target_mark.is_initialized()) {
        GLModel::Geometry geo;
        geo.format.type = GLModel::PrimitiveType::Lines;
        geo.format.vertex_layout = GLModel::Geometry::EVertexLayout::P3;

        // x
        geo.add_vertex(Vec3f{ -0.5f, 0.0f, 0.0f });
        geo.add_vertex(Vec3f{ 0.5f, 0.0f, 0.0f });

        geo.add_line(0, 1);

        m_camera_target_mark.init_from(std::move(geo));
    }

    wxGetApp().bind_shader(p_flat_shader);

    const Camera& camera = get_active_camera();
    const auto& view_matrix = camera.get_view_matrix();
    const auto& proj_matrix = camera.get_projection_matrix();

    glsafe(::glDisable(GL_DEPTH_TEST));

    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    p_ogl_manager.set_line_width(2.0f);

    const Vec3d& target = get_active_camera().get_target();

    const float scale = 2.0f * half_length;
    Transform3d model_matrix{ Transform3d::Identity() };
    model_matrix.data()[3 * 4 + 0] = target.x();
    model_matrix.data()[3 * 4 + 1] = target.y();
    model_matrix.data()[3 * 4 + 2] = target.z();
    model_matrix.data()[0 * 4 + 0] = scale;
    model_matrix.data()[1 * 4 + 1] = 1.0f;
    model_matrix.data()[2 * 4 + 2] = 1.0f;

    p_flat_shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
    p_flat_shader->set_uniform("projection_matrix", proj_matrix);
    m_camera_target_mark.set_color({ 1.0f, 0.0f, 0.0f, 1.0f });
    m_camera_target_mark.render_geometry();

    model_matrix = Geometry::translation_transform(target.cast<double>())
        * Geometry::rotation_transform({ 0.0f, 0.0f, 0.5 * PI })
        * Geometry::scale_transform({ scale, 1.0f, 1.0f });

    p_flat_shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
    m_camera_target_mark.set_color({ 0.0f, 1.0f, 0.0f, 1.0f });
    m_camera_target_mark.render_geometry();

    model_matrix = Geometry::translation_transform(target.cast<double>())
        * Geometry::rotation_transform({ 0.0f, -0.5 * PI, 0.0f })
        * Geometry::scale_transform({ scale, 1.0f, 1.0f });

    p_flat_shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
    m_camera_target_mark.set_color({ 0.0f, 0.0f, 1.0f, 1.0f });
    m_camera_target_mark.render_geometry();

    wxGetApp().unbind_shader();
}
#endif // ENABLE_SHOW_CAMERA_TARGET

void GLCanvas3D::_render_sla_slices()
{
    if (!m_use_clipping_planes || current_printer_technology() != ptSLA)
        return;

    const auto& shader = wxGetApp().get_shader("flat");
    if (!shader) {
        return;
    }

    const SLAPrint* print = this->sla_print();
    const PrintObjects& print_objects = print->objects();
    if (print_objects.empty())
        // nothing to render, return
        return;

    wxGetApp().bind_shader(shader);

    double clip_min_z = -m_clipping_planes[0].get_data()[3];
    double clip_max_z = m_clipping_planes[1].get_data()[3];
    for (unsigned int i = 0; i < (unsigned int)print_objects.size(); ++i) {
        const SLAPrintObject* obj = print_objects[i];

        if (!obj->is_step_done(slaposSliceSupports))
            continue;

        SlaCap::ObjectIdToModelsMap::iterator it_caps_bottom = m_sla_caps[0].triangles.find(i);
        SlaCap::ObjectIdToModelsMap::iterator it_caps_top = m_sla_caps[1].triangles.find(i);
        {
            if (it_caps_bottom == m_sla_caps[0].triangles.end())
                it_caps_bottom = m_sla_caps[0].triangles.emplace(i, SlaCap::Triangles()).first;
            if (!m_sla_caps[0].matches(clip_min_z)) {
                m_sla_caps[0].z = clip_min_z;
                it_caps_bottom->second.object.reset();
                it_caps_bottom->second.supports.reset();
            }
            if (it_caps_top == m_sla_caps[1].triangles.end())
                it_caps_top = m_sla_caps[1].triangles.emplace(i, SlaCap::Triangles()).first;
            if (!m_sla_caps[1].matches(clip_max_z)) {
                m_sla_caps[1].z = clip_max_z;
                it_caps_top->second.object.reset();
                it_caps_top->second.supports.reset();
            }
        }
        GLModel& bottom_obj_triangles = it_caps_bottom->second.object;
        GLModel& bottom_sup_triangles = it_caps_bottom->second.supports;
        GLModel& top_obj_triangles = it_caps_top->second.object;
        GLModel& top_sup_triangles = it_caps_top->second.supports;

        auto init_model = [](GLModel& model, const Pointf3s& triangles, const ColorRGBA& color) {
            GLModel::Geometry init_data;
            init_data.format = { GLModel::PrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
            init_data.reserve_vertices(triangles.size());
            init_data.reserve_indices(triangles.size() / 3);
            init_data.color = color;

            unsigned int vertices_count = 0;
            for (const Vec3d& v : triangles) {
                init_data.add_vertex((Vec3f)v.cast<float>());
                ++vertices_count;
                if (vertices_count % 3 == 0) {
                    init_data.add_triangle(vertices_count - 3, vertices_count - 2, vertices_count - 1);
                }
            }

            if (!init_data.is_empty())
                model.init_from(std::move(init_data));
            };

        if ((!bottom_obj_triangles.is_initialized() || !bottom_sup_triangles.is_initialized() ||
            !top_obj_triangles.is_initialized() || !top_sup_triangles.is_initialized()) && !obj->get_slice_index().empty()) {
            double layer_height = print->default_object_config().layer_height.value;
            double initial_layer_height = print->material_config().initial_layer_height.value;
            bool   left_handed = obj->is_left_handed();

            coord_t key_zero = obj->get_slice_index().front().print_level();
            // Slice at the center of the slab starting at clip_min_z will be rendered for the lower plane.
            coord_t key_low = coord_t((clip_min_z - initial_layer_height + layer_height) / SCALING_FACTOR) + key_zero;
            // Slice at the center of the slab ending at clip_max_z will be rendered for the upper plane.
            coord_t key_high = coord_t((clip_max_z - initial_layer_height) / SCALING_FACTOR) + key_zero;

            const SliceRecord& slice_low = obj->closest_slice_to_print_level(key_low, coord_t(SCALED_EPSILON));
            const SliceRecord& slice_high = obj->closest_slice_to_print_level(key_high, coord_t(SCALED_EPSILON));

            // Offset to avoid OpenGL Z fighting between the object's horizontal surfaces and the triangluated surfaces of the cuts.
            double plane_shift_z = 0.002;

            if (slice_low.is_valid()) {
                const ExPolygons& obj_bottom = slice_low.get_slice(soModel);
                const ExPolygons& sup_bottom = slice_low.get_slice(soSupport);
                // calculate model bottom cap
                // calculate model bottom cap
                if (!bottom_obj_triangles.is_initialized() && !obj_bottom.empty())
                    init_model(bottom_obj_triangles, triangulate_expolygons_3d(obj_bottom, clip_min_z - plane_shift_z, !left_handed), { 1.0f, 0.37f, 0.0f, 1.0f });
                // calculate support bottom cap
                if (!bottom_sup_triangles.is_initialized() && !sup_bottom.empty())
                    init_model(bottom_sup_triangles, triangulate_expolygons_3d(sup_bottom, clip_min_z - plane_shift_z, !left_handed), { 1.0f, 0.0f, 0.37f, 1.0f });
            }

            if (slice_high.is_valid()) {
                const ExPolygons& obj_top = slice_high.get_slice(soModel);
                const ExPolygons& sup_top = slice_high.get_slice(soSupport);
                // calculate model top cap
                // calculate model top cap
                if (!top_obj_triangles.is_initialized() && !obj_top.empty())
                    init_model(top_obj_triangles, triangulate_expolygons_3d(obj_top, clip_max_z + plane_shift_z, left_handed), { 1.0f, 0.37f, 0.0f, 1.0f });
                // calculate support top cap
                if (!top_sup_triangles.is_initialized() && !sup_top.empty())
                    init_model(top_sup_triangles, triangulate_expolygons_3d(sup_top, clip_max_z + plane_shift_z, left_handed), { 1.0f, 0.0f, 0.37f, 1.0f });
            }
        }

        for (const SLAPrintObject::Instance& inst : obj->instances()) {
            const Camera& camera = get_active_camera();
            const Transform3d view_model_matrix = camera.get_view_matrix() *
                Geometry::assemble_transform(Vec3d(unscale<double>(inst.shift.x()), unscale<double>(inst.shift.y()), 0.0),
                    inst.rotation * Vec3d::UnitZ(), Vec3d::Ones(),
                    obj->is_left_handed() ? Vec3d(-1.0f, 1.0f, 1.0f) : Vec3d::Ones());

            shader->set_uniform("view_model_matrix", view_model_matrix);
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());

            bottom_obj_triangles.render_geometry();
            top_obj_triangles.render_geometry();
            bottom_sup_triangles.render_geometry();
            top_sup_triangles.render_geometry();

        }
    }

    wxGetApp().unbind_shader();
}

void GLCanvas3D::_render_selection_sidebar_hints() const
{
    m_selection.render_sidebar_hints(m_sidebar_field, m_gizmos.get_uniform_scaling());
}

void GLCanvas3D::_update_volumes_hover_state()
{
    for (GLVolume* v : m_volumes.volumes) {
        v->hover = GLVolume::HS_None;
    }

    if (m_hover_volume_idxs.empty())
        return;

    bool ctrl_pressed = wxGetKeyState(WXK_CONTROL); // additive select/deselect
    bool shift_pressed = wxGetKeyState(WXK_SHIFT);  // select by rectangle
    bool alt_pressed = wxGetKeyState(WXK_ALT);      // deselect by rectangle

    if (alt_pressed && (shift_pressed || ctrl_pressed)) {
        // illegal combinations of keys
        m_hover_volume_idxs.clear();
        return;
    }

    bool selection_modifiers_only = m_selection.is_empty() || m_selection.is_any_modifier();

    bool hover_modifiers_only = true;
    for (int i : m_hover_volume_idxs) {
        if (!m_volumes.volumes[i]->is_modifier) {
            hover_modifiers_only = false;
            break;
        }
    }

    std::set<std::pair<int, int>> hover_instances;
    for (int i : m_hover_volume_idxs) {
        const GLVolume& v = *m_volumes.volumes[i];
        hover_instances.insert(std::make_pair(v.object_idx(), v.instance_idx()));
    }

    bool hover_from_single_instance = hover_instances.size() == 1;

    if (hover_modifiers_only && !hover_from_single_instance) {
        // do not allow to select volumes from different instances
        m_hover_volume_idxs.clear();
        return;
    }

    for (int i : m_hover_volume_idxs) {
        GLVolume& volume = *m_volumes.volumes[i];
        if (volume.hover != GLVolume::HS_None)
            continue;

        bool deselect = volume.selected && ((ctrl_pressed && !shift_pressed) || alt_pressed);
        // (volume->is_modifier && !selection_modifiers_only && !is_ctrl_pressed) -> allows hovering on selected modifiers belonging to selection of type Instance
        bool select = (!volume.selected || (volume.is_modifier && !selection_modifiers_only && !ctrl_pressed)) && !alt_pressed;

        if (select || deselect) {
            bool as_volume =
                volume.is_modifier && hover_from_single_instance && !ctrl_pressed &&
                (
                (!deselect) ||
                (deselect && !m_selection.is_single_full_instance() && (volume.object_idx() == m_selection.get_object_idx()) && (volume.instance_idx() == m_selection.get_instance_idx()))
                );

            if (as_volume)
                volume.hover = deselect ? GLVolume::HS_Deselect : GLVolume::HS_Select;
            else {
                int object_idx = volume.object_idx();
                int instance_idx = volume.instance_idx();

                for (GLVolume* v : m_volumes.volumes) {
                    if (v->object_idx() == object_idx && v->instance_idx() == instance_idx)
                        v->hover = deselect ? GLVolume::HS_Deselect : GLVolume::HS_Select;
                }
            }
        }
        else if (volume.selected)
            volume.hover = GLVolume::HS_Hover;
    }
}

void GLCanvas3D::_perform_layer_editing_action(wxMouseEvent* evt)
{
    int object_idx_selected = m_layers_editing.last_object_id;
    if (object_idx_selected == -1)
        return;

    // A volume is selected. Test, whether hovering over a layer thickness bar.
    if (evt != nullptr) {
        const Rect& rect = LayersEditing::get_bar_rect_screen(*this);
        float b = rect.get_bottom();
        m_layers_editing.last_z = m_layers_editing.object_max_z() * (b - evt->GetY() - 1.0f) / (b - rect.get_top());
        m_layers_editing.last_action =
            evt->ShiftDown() ? (evt->RightIsDown() ? LAYER_HEIGHT_EDIT_ACTION_SMOOTH : LAYER_HEIGHT_EDIT_ACTION_REDUCE) :
            (evt->RightIsDown() ? LAYER_HEIGHT_EDIT_ACTION_INCREASE : LAYER_HEIGHT_EDIT_ACTION_DECREASE);
    }

    m_layers_editing.adjust_layer_height_profile();
    _refresh_if_shown_on_screen();

    // Automatic action on mouse down with the same coordinate.
    _start_timer();
}

Vec3d GLCanvas3D::_mouse_to_3d(const Camera& camera, const Point& mouse_pos, float* z, const std::string& frame_name)
{
    if (m_canvas == nullptr)
        return Vec3d(DBL_MAX, DBL_MAX, DBL_MAX);
    Matrix4d modelview = camera.get_view_matrix().matrix();
    Matrix4d projection = camera.get_projection_matrix().matrix();
    Vec4i viewport(camera.get_viewport().data());
    GLint y = viewport[3] - (GLint)mouse_pos(1);
    GLfloat mouse_z;
    if (z == nullptr) {
        const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
        p_ogl_manager->read_pixel(frame_name, (GLint)mouse_pos(0), y, 1, 1, EPixelFormat::DepthComponent, EPixelDataType::Float, (void*)&mouse_z);
    }
    else
        mouse_z = *z;
    Vec3d out;
    igl::unproject(Vec3d(mouse_pos(0), y, mouse_z), modelview, projection, viewport, out);
    return out;
}

Vec3d GLCanvas3D::_mouse_to_bed_3d(const Point& mouse_pos)
{
    return mouse_ray(mouse_pos).intersect_plane(0.0);
}

void GLCanvas3D::_start_timer()
{
    m_timer.Start(100, wxTIMER_CONTINUOUS);
}

void GLCanvas3D::_stop_timer()
{
    m_timer.Stop();
}

void GLCanvas3D::_load_print_toolpaths(const BuildVolume &build_volume)
{
    const Print *print = this->fff_print();
    if (print == nullptr)
        return;

    if (! print->is_step_done(psSkirtBrim))
        return;

    if (!print->has_skirt() && !print->has_brim())
        return;

    const std::array<float, 4> color = { 0.5f, 1.0f, 0.5f, 1.0f }; // greenish

    // number of skirt layers
    size_t total_layer_count = 0;
    for (const PrintObject* print_object : print->objects()) {
        total_layer_count = std::max(total_layer_count, print_object->total_layer_count());
    }
    size_t skirt_height = print->has_infinite_skirt() ? total_layer_count : std::min<size_t>(print->config().skirt_height.value, total_layer_count);
    if (skirt_height == 0 && print->has_brim())
        skirt_height = 1;

    // Get first skirt_height layers.
    //FIXME This code is fishy. It may not work for multiple objects with different layering due to variable layer height feature.
    // This is not critical as this is just an initial preview.
    const PrintObject* highest_object = *std::max_element(print->objects().begin(), print->objects().end(), [](auto l, auto r){ return l->layers().size() < r->layers().size(); });
    std::vector<float> print_zs;
    print_zs.reserve(skirt_height * 2);
    for (size_t i = 0; i < std::min(skirt_height, highest_object->layers().size()); ++ i)
        print_zs.emplace_back(float(highest_object->layers()[i]->print_z));
    // Only add skirt for the raft layers.
    for (size_t i = 0; i < std::min(skirt_height, std::min(highest_object->slicing_parameters().raft_layers(), highest_object->support_layers().size())); ++ i)
        print_zs.emplace_back(float(highest_object->support_layers()[i]->print_z));
    sort_remove_duplicates(print_zs);
    skirt_height = std::min(skirt_height, print_zs.size());
    print_zs.erase(print_zs.begin() + skirt_height, print_zs.end());

    GLVolume *volume = m_volumes.new_toolpath_volume(color, VERTEX_BUFFER_RESERVE_SIZE);
    for (size_t i = 0; i < skirt_height; ++ i) {
        volume->print_zs.emplace_back(print_zs[i]);
        volume->offsets.emplace_back(volume->indexed_vertex_array->quad_indices.size());
        volume->offsets.emplace_back(volume->indexed_vertex_array->triangle_indices.size());
        //BBS: usage of m_brim are deleted
        _3DScene::extrusionentity_to_verts(print->skirt(), print_zs[i], Point(0, 0), *volume);
        // Ensure that no volume grows over the limits. If the volume is too large, allocate a new one.
        if (volume->indexed_vertex_array->vertices_and_normals_interleaved.size() > MAX_VERTEX_BUFFER_SIZE) {
        	GLVolume &vol = *volume;
            volume = m_volumes.new_toolpath_volume(vol.color);
            reserve_new_volume_finalize_old_volume(*volume, vol, m_initialized);
        }
    }
    volume->is_outside = ! build_volume.all_paths_inside_vertices_and_normals_interleaved(volume->indexed_vertex_array->vertices_and_normals_interleaved, volume->indexed_vertex_array->bounding_box());
    volume->indexed_vertex_array->finalize_geometry(m_initialized);
}

void GLCanvas3D::_load_print_object_toolpaths(const PrintObject& print_object, const BuildVolume& build_volume, const std::vector<std::string>& str_tool_colors, const std::vector<CustomGCode::Item>& color_print_values)
{
    std::vector<std::array<float, 4>> tool_colors = _parse_colors(str_tool_colors);

    struct Ctxt
    {
        const PrintInstances        *shifted_copies;
        std::vector<const Layer*>    layers;
        bool                         has_perimeters;
        bool                         has_infill;
        bool                         has_support;
        const std::vector<std::array<float, 4>>* tool_colors;
        bool                         is_single_material_print;
        int                          filaments_cnt;
        const std::vector<CustomGCode::Item>*   color_print_values;

        static const std::array<float, 4>& color_perimeters() { static std::array<float, 4> color = { 1.0f, 1.0f, 0.0f, 1.f }; return color; } // yellow
        static const std::array<float, 4>& color_infill() { static std::array<float, 4> color = { 1.0f, 0.5f, 0.5f, 1.f }; return color; } // redish
        static const std::array<float, 4>& color_support() { static std::array<float, 4> color = { 0.5f, 1.0f, 0.5f, 1.f }; return color; } // greenish
        static const std::array<float, 4>& color_pause_or_custom_code() { static std::array<float, 4> color = { 0.5f, 0.5f, 0.5f, 1.f }; return color; } // gray

        // For cloring by a tool, return a parsed color.
        bool                         color_by_tool() const { return tool_colors != nullptr; }
        size_t                       number_tools() const { return color_by_tool() ? tool_colors->size() : 0; }
        const std::array<float, 4>&  color_tool(size_t tool) const { return (*tool_colors)[tool]; }

        // For coloring by a color_print(M600), return a parsed color.
        bool                         color_by_color_print() const { return color_print_values!=nullptr; }
        const size_t                 color_print_color_idx_by_layer_idx(const size_t layer_idx) const {
            const CustomGCode::Item value{layers[layer_idx]->print_z + EPSILON, CustomGCode::Custom, 0, ""};
            auto it = std::lower_bound(color_print_values->begin(), color_print_values->end(), value);
            return (it - color_print_values->begin()) % number_tools();
        }

        const size_t                 color_print_color_idx_by_layer_idx_and_extruder(const size_t layer_idx, const int extruder) const
        {
            const coordf_t print_z = layers[layer_idx]->print_z;

            auto it = std::find_if(color_print_values->begin(), color_print_values->end(),
                [print_z](const CustomGCode::Item& code)
                { return fabs(code.print_z - print_z) < EPSILON; });
            if (it != color_print_values->end()) {
                CustomGCode::Type type = it->type;
                // pause print or custom Gcode
                if (type == CustomGCode::PausePrint ||
                    (type != CustomGCode::ColorChange && type != CustomGCode::ToolChange))
                    return number_tools()-1; // last color item is a gray color for pause print or custom G-code

                // change tool (extruder)
                if (type == CustomGCode::ToolChange)
                    return get_color_idx_for_tool_change(it, extruder);
                // change color for current extruder
                if (type == CustomGCode::ColorChange) {
                    int color_idx = get_color_idx_for_color_change(it, extruder);
                    if (color_idx >= 0)
                        return color_idx;
                }
            }

            const CustomGCode::Item value{print_z + EPSILON, CustomGCode::Custom, 0, ""};
            it = std::lower_bound(color_print_values->begin(), color_print_values->end(), value);
            while (it != color_print_values->begin()) {
                --it;
                // change color for current extruder
                if (it->type == CustomGCode::ColorChange) {
                    int color_idx = get_color_idx_for_color_change(it, extruder);
                    if (color_idx >= 0)
                        return color_idx;
                }
                // change tool (extruder)
                if (it->type == CustomGCode::ToolChange)
                    return get_color_idx_for_tool_change(it, extruder);
            }

            return std::min<int>(filaments_cnt - 1, std::max<int>(extruder - 1, 0));;
        }

    private:
        int get_m600_color_idx(std::vector<CustomGCode::Item>::const_iterator it) const
        {
            int shift = 0;
            while (it != color_print_values->begin()) {
                --it;
                if (it->type == CustomGCode::ColorChange)
                    shift++;
            }
            return filaments_cnt + shift;
        }

        int get_color_idx_for_tool_change(std::vector<CustomGCode::Item>::const_iterator it, const int extruder) const
        {
            const int current_extruder = it->extruder == 0 ? extruder : it->extruder;
            if (number_tools() == size_t(filaments_cnt + 1)) // there is no one "M600"
                return std::min<int>(filaments_cnt - 1, std::max<int>(current_extruder - 1, 0));

            auto it_n = it;
            while (it_n != color_print_values->begin()) {
                --it_n;
                if (it_n->type == CustomGCode::ColorChange && it_n->extruder == current_extruder)
                    return get_m600_color_idx(it_n);
            }

            return std::min<int>(filaments_cnt - 1, std::max<int>(current_extruder - 1, 0));
        }

        int get_color_idx_for_color_change(std::vector<CustomGCode::Item>::const_iterator it, const int extruder) const
        {
            if (filaments_cnt == 1)
                return get_m600_color_idx(it);

            auto it_n = it;
            bool is_tool_change = false;
            while (it_n != color_print_values->begin()) {
                --it_n;
                if (it_n->type == CustomGCode::ToolChange) {
                    is_tool_change = true;
                    if (it_n->extruder == it->extruder || (it_n->extruder == 0 && it->extruder == extruder))
                        return get_m600_color_idx(it);
                    break;
                }
            }
            if (!is_tool_change && it->extruder == extruder)
                return get_m600_color_idx(it);

            return -1;
        }

    } ctxt;

    ctxt.has_perimeters = print_object.is_step_done(posPerimeters);
    ctxt.has_infill = print_object.is_step_done(posInfill);
    ctxt.has_support = print_object.is_step_done(posSupportMaterial);
    ctxt.tool_colors = tool_colors.empty() ? nullptr : &tool_colors;
    ctxt.color_print_values = color_print_values.empty() ? nullptr : &color_print_values;
    ctxt.is_single_material_print = this->fff_print()->extruders().size()==1;
    ctxt.filaments_cnt = wxGetApp().filaments_cnt();

    ctxt.shifted_copies = &print_object.instances();

    // order layers by print_z
    {
        size_t nlayers = 0;
        if (ctxt.has_perimeters || ctxt.has_infill)
            nlayers = print_object.layers().size();
        if (ctxt.has_support)
            nlayers += print_object.support_layers().size();
        ctxt.layers.reserve(nlayers);
    }
    if (ctxt.has_perimeters || ctxt.has_infill)
        for (const Layer *layer : print_object.layers())
            ctxt.layers.emplace_back(layer);
    if (ctxt.has_support)
        for (const Layer *layer : print_object.support_layers())
            ctxt.layers.emplace_back(layer);
    std::sort(ctxt.layers.begin(), ctxt.layers.end(), [](const Layer *l1, const Layer *l2) { return l1->print_z < l2->print_z; });

    // Maximum size of an allocation block: 32MB / sizeof(float)
    BOOST_LOG_TRIVIAL(debug) << "Loading print object toolpaths in parallel - start" << m_volumes.log_memory_info() << log_memory_info();

    const bool is_selected_separate_extruder = m_selected_extruder > 0 && ctxt.color_by_color_print();

    //FIXME Improve the heuristics for a grain size.
    size_t          grain_size = std::max(ctxt.layers.size() / 16, size_t(1));
    tbb::spin_mutex new_volume_mutex;
    auto            new_volume = [this, &new_volume_mutex](const std::array<float, 4>& color) {
        // Allocate the volume before locking.
		GLVolume *volume = new GLVolume(color);
		volume->is_extrusion_path = true;
    	tbb::spin_mutex::scoped_lock lock;
    	// Lock by ROII, so if the emplace_back() fails, the lock will be released.
        lock.acquire(new_volume_mutex);
        m_volumes.volumes.emplace_back(volume);
        lock.release();
        return volume;
    };
    const size_t    volumes_cnt_initial = m_volumes.volumes.size();
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, ctxt.layers.size(), grain_size),
        [&ctxt, &new_volume, is_selected_separate_extruder, this](const tbb::blocked_range<size_t>& range) {
        GLVolumePtrs 		vols;
        auto                volume = [&ctxt, &vols](size_t layer_idx, int extruder, int feature) -> GLVolume& {
            return *vols[ctxt.color_by_color_print()?
                ctxt.color_print_color_idx_by_layer_idx_and_extruder(layer_idx, extruder) :
				ctxt.color_by_tool() ?
					std::min<int>(ctxt.number_tools() - 1, std::max<int>(extruder - 1, 0)) :
					feature
				];
        };
        if (ctxt.color_by_color_print() || ctxt.color_by_tool()) {
            for (size_t i = 0; i < ctxt.number_tools(); ++i)
                vols.emplace_back(new_volume(ctxt.color_tool(i)));
        }
        else
            vols = { new_volume(ctxt.color_perimeters()), new_volume(ctxt.color_infill()), new_volume(ctxt.color_support()) };
        for (GLVolume *vol : vols)
			// Reserving number of vertices (3x position + 3x color)
        	vol->indexed_vertex_array->reserve(VERTEX_BUFFER_RESERVE_SIZE / 6);
        for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
            const Layer *layer = ctxt.layers[idx_layer];

            if (is_selected_separate_extruder)
            {
                bool at_least_one_has_correct_extruder = false;
                for (const LayerRegion* layerm : layer->regions())
                {
                    if (layerm->slices.surfaces.empty())
                        continue;
                    const PrintRegionConfig& cfg = layerm->region().config();
                    if (cfg.wall_filament.value    == m_selected_extruder ||
                        cfg.sparse_infill_filament.value       == m_selected_extruder ||
                        cfg.solid_infill_filament.value == m_selected_extruder ) {
                        at_least_one_has_correct_extruder = true;
                        break;
                    }
                }
                if (!at_least_one_has_correct_extruder)
                    continue;
            }

            for (GLVolume *vol : vols)
                if (vol->print_zs.empty() || vol->print_zs.back() != layer->print_z) {
                    vol->print_zs.emplace_back(layer->print_z);
                    vol->offsets.emplace_back(vol->indexed_vertex_array->quad_indices.size());
                    vol->offsets.emplace_back(vol->indexed_vertex_array->triangle_indices.size());
                }
            for (const PrintInstance &instance : *ctxt.shifted_copies) {
                const Point &copy = instance.shift;
                for (const LayerRegion *layerm : layer->regions()) {
                    if (is_selected_separate_extruder)
                    {
                        const PrintRegionConfig& cfg = layerm->region().config();
                        if (cfg.wall_filament.value    != m_selected_extruder ||
                            cfg.sparse_infill_filament.value       != m_selected_extruder ||
                            cfg.solid_infill_filament.value != m_selected_extruder)
                            continue;
                    }
                    if (ctxt.has_perimeters)
                        _3DScene::extrusionentity_to_verts(layerm->perimeters, float(layer->print_z), copy,
                        	volume(idx_layer, layerm->region().config().wall_filament.value, 0));
                    if (ctxt.has_infill) {
                        for (const ExtrusionEntity *ee : layerm->fills.entities) {
                            // fill represents infill extrusions of a single island.
                            const auto *fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                            if (! fill->entities.empty())
                                _3DScene::extrusionentity_to_verts(*fill, float(layer->print_z), copy,
	                                volume(idx_layer,
		                                is_solid_infill(fill->entities.front()->role()) ?
			                                layerm->region().config().solid_infill_filament :
			                                layerm->region().config().sparse_infill_filament,
		                                1));
                        }
                    }
                }
                if (ctxt.has_support) {
                    const SupportLayer *support_layer = dynamic_cast<const SupportLayer*>(layer);
                    if (support_layer) {
                        for (const ExtrusionEntity *extrusion_entity : support_layer->support_fills.entities)
                            _3DScene::extrusionentity_to_verts(extrusion_entity, float(layer->print_z), copy,
	                            volume(idx_layer,
		                            (extrusion_entity->role() == erSupportMaterial ||
                                     extrusion_entity->role() == erSupportTransition) ?
			                            support_layer->object()->config().support_filament :
			                            support_layer->object()->config().support_interface_filament,
		                            2));
                    }
                }
            }
            // Ensure that no volume grows over the limits. If the volume is too large, allocate a new one.
	        for (size_t i = 0; i < vols.size(); ++i) {
	            GLVolume &vol = *vols[i];
	            if (vol.indexed_vertex_array->vertices_and_normals_interleaved.size() > MAX_VERTEX_BUFFER_SIZE) {
	                vols[i] = new_volume(vol.color);
	                reserve_new_volume_finalize_old_volume(*vols[i], vol, false);
	            }
	        }
        }
        for (GLVolume *vol : vols)
        	// Ideally one would call vol->indexed_vertex_array->finalize() here to move the buffers to the OpenGL driver,
        	// but this code runs in parallel and the OpenGL driver is not thread safe.
            vol->indexed_vertex_array->shrink_to_fit();
    });

    BOOST_LOG_TRIVIAL(debug) << "Loading print object toolpaths in parallel - finalizing results" << m_volumes.log_memory_info() << log_memory_info();
    // Remove empty volumes from the newly added volumes.
    m_volumes.volumes.erase(
        std::remove_if(m_volumes.volumes.begin() + volumes_cnt_initial, m_volumes.volumes.end(),
        [](const GLVolume *volume) { return volume->empty(); }),
        m_volumes.volumes.end());
    for (size_t i = volumes_cnt_initial; i < m_volumes.volumes.size(); ++i) {
        GLVolume* v = m_volumes.volumes[i];
        v->is_outside = ! build_volume.all_paths_inside_vertices_and_normals_interleaved(v->indexed_vertex_array->vertices_and_normals_interleaved, v->indexed_vertex_array->bounding_box());
        v->indexed_vertex_array->finalize_geometry(m_initialized);
    }

    BOOST_LOG_TRIVIAL(debug) << "Loading print object toolpaths in parallel - end" << m_volumes.log_memory_info() << log_memory_info();
}

void GLCanvas3D::_load_wipe_tower_toolpaths(const BuildVolume& build_volume, const std::vector<std::string>& str_tool_colors)
{
    const Print *print = this->fff_print();
    if (print == nullptr || print->wipe_tower_data().tool_changes.empty())
        return;

    if (!print->is_step_done(psWipeTower))
        return;

    std::vector<std::array<float, 4>> tool_colors = _parse_colors(str_tool_colors);

    struct Ctxt
    {
        const Print                 *print;
        const std::vector<std::array<float, 4>>* tool_colors;
        Vec2f                        wipe_tower_pos;
        float                        wipe_tower_angle;

        static const std::array<float, 4>& color_support() { static std::array<float, 4> color = { 0.5f, 1.0f, 0.5f, 1.f }; return color; } // greenish

        // For cloring by a tool, return a parsed color.
        bool                         color_by_tool() const { return tool_colors != nullptr; }
        size_t                       number_tools() const { return this->color_by_tool() ? tool_colors->size() : 0; }
        const std::array<float, 4>&  color_tool(size_t tool) const { return (*tool_colors)[tool]; }
        int                          volume_idx(int tool, int feature) const {
            return this->color_by_tool() ? std::min<int>(this->number_tools() - 1, std::max<int>(tool, 0)) : feature;
        }

        const std::vector<WipeTower::ToolChangeResult>& tool_change(size_t idx) {
            const auto &tool_changes = print->wipe_tower_data().tool_changes;
            return priming.empty() ?
                ((idx == tool_changes.size()) ? final : tool_changes[idx]) :
                ((idx == 0) ? priming : (idx == tool_changes.size() + 1) ? final : tool_changes[idx - 1]);
        }
        std::vector<WipeTower::ToolChangeResult> priming;
        std::vector<WipeTower::ToolChangeResult> final;
    } ctxt;

    ctxt.print = print;
    ctxt.tool_colors = tool_colors.empty() ? nullptr : &tool_colors;
    //BBS: has no single_extruder_multi_material_priming
    //if (print->wipe_tower_data().priming && print->config().single_extruder_multi_material_priming)
    if (print->wipe_tower_data().priming)
        for (int i=0; i<(int)print->wipe_tower_data().priming.get()->size(); ++i)
            ctxt.priming.emplace_back(print->wipe_tower_data().priming.get()->at(i));
    if (print->wipe_tower_data().final_purge)
        ctxt.final.emplace_back(*print->wipe_tower_data().final_purge.get());

    ctxt.wipe_tower_angle = ctxt.print->config().wipe_tower_rotation_angle.value/180.f * PI;

    // BBS: add partplate logic
    int plate_idx = print->get_plate_index();
    Vec3d plate_origin = print->get_plate_origin();
    double wipe_tower_x = ctxt.print->config().wipe_tower_x.get_at(plate_idx) + plate_origin(0);
    double wipe_tower_y = ctxt.print->config().wipe_tower_y.get_at(plate_idx) + plate_origin(1);
    ctxt.wipe_tower_pos = Vec2f(wipe_tower_x, wipe_tower_y);

    BOOST_LOG_TRIVIAL(debug) << "Loading wipe tower toolpaths in parallel - start" << m_volumes.log_memory_info() << log_memory_info();

    //FIXME Improve the heuristics for a grain size.
    size_t          n_items = print->wipe_tower_data().tool_changes.size() + (ctxt.priming.empty() ? 0 : 1);
    size_t          grain_size = std::max(n_items / 128, size_t(1));
    tbb::spin_mutex new_volume_mutex;
    auto            new_volume = [this, &new_volume_mutex](const std::array<float, 4>& color) {
        auto *volume = new GLVolume(color);
		volume->is_extrusion_path = true;
        tbb::spin_mutex::scoped_lock lock;
        lock.acquire(new_volume_mutex);
        m_volumes.volumes.emplace_back(volume);
        lock.release();
        return volume;
    };
    const size_t   volumes_cnt_initial = m_volumes.volumes.size();
    std::vector<GLVolumeCollection> volumes_per_thread(n_items);
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, n_items, grain_size),
        [&ctxt, &new_volume](const tbb::blocked_range<size_t>& range) {
        // Bounding box of this slab of a wipe tower.
        GLVolumePtrs vols;
        if (ctxt.color_by_tool()) {
            for (size_t i = 0; i < ctxt.number_tools(); ++i)
                vols.emplace_back(new_volume(ctxt.color_tool(i)));
        }
        else
            vols = { new_volume(ctxt.color_support()) };
        for (GLVolume *volume : vols)
			// Reserving number of vertices (3x position + 3x color)
            volume->indexed_vertex_array->reserve(VERTEX_BUFFER_RESERVE_SIZE / 6);
        for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer) {
            const std::vector<WipeTower::ToolChangeResult> &layer = ctxt.tool_change(idx_layer);
            // The tower drops the layers whose filler nozzle cannot lay down the base layer height.
            if (layer.empty())
                continue;
            for (size_t i = 0; i < vols.size(); ++i) {
                GLVolume &vol = *vols[i];
                if (vol.print_zs.empty() || vol.print_zs.back() != layer.front().print_z) {
                    vol.print_zs.emplace_back(layer.front().print_z);
                    vol.offsets.emplace_back(vol.indexed_vertex_array->quad_indices.size());
                    vol.offsets.emplace_back(vol.indexed_vertex_array->triangle_indices.size());
                }
            }
            for (const WipeTower::ToolChangeResult &extrusions : layer) {
                for (size_t i = 1; i < extrusions.extrusions.size();) {
                    const WipeTower::Extrusion &e = extrusions.extrusions[i];
                    if (e.width == 0.) {
                        ++i;
                        continue;
                    }
                    size_t j = i + 1;
                    if (ctxt.color_by_tool())
                        for (; j < extrusions.extrusions.size() && extrusions.extrusions[j].tool == e.tool && extrusions.extrusions[j].width > 0.f; ++j);
                    else
                        for (; j < extrusions.extrusions.size() && extrusions.extrusions[j].width > 0.f; ++j);
                    size_t              n_lines = j - i;
                    Lines               lines;
                    std::vector<double> widths;
                    std::vector<double> heights;
                    lines.reserve(n_lines);
                    widths.reserve(n_lines);
                    heights.assign(n_lines, extrusions.layer_height);
                    WipeTower::Extrusion e_prev = extrusions.extrusions[i-1];

                    if (!extrusions.priming) { // wipe tower extrusions describe the wipe tower at the origin with no rotation
                        e_prev.pos = Eigen::Rotation2Df(ctxt.wipe_tower_angle) * e_prev.pos;
                        e_prev.pos += ctxt.wipe_tower_pos;
                    }

                    for (; i < j; ++i) {
                        WipeTower::Extrusion e = extrusions.extrusions[i];
                        assert(e.width > 0.f);
                        if (!extrusions.priming) {
                            e.pos = Eigen::Rotation2Df(ctxt.wipe_tower_angle) * e.pos;
                            e.pos += ctxt.wipe_tower_pos;
                        }

                        lines.emplace_back(Point::new_scale(e_prev.pos.x(), e_prev.pos.y()), Point::new_scale(e.pos.x(), e.pos.y()));
                        widths.emplace_back(e.width);

                        e_prev = e;
                    }
                    _3DScene::thick_lines_to_verts(lines, widths, heights, lines.front().a == lines.back().b, extrusions.print_z,
                        *vols[ctxt.volume_idx(e.tool, 0)]);
                }
            }
        }
        for (size_t i = 0; i < vols.size(); ++i) {
            GLVolume &vol = *vols[i];
            if (vol.indexed_vertex_array->vertices_and_normals_interleaved.size() > MAX_VERTEX_BUFFER_SIZE) {
                vols[i] = new_volume(vol.color);
                reserve_new_volume_finalize_old_volume(*vols[i], vol, false);
            }
        }
        for (GLVolume *vol : vols)
            vol->indexed_vertex_array->shrink_to_fit();
    });

    BOOST_LOG_TRIVIAL(debug) << "Loading wipe tower toolpaths in parallel - finalizing results" << m_volumes.log_memory_info() << log_memory_info();
    // Remove empty volumes from the newly added volumes.
    m_volumes.volumes.erase(
        std::remove_if(m_volumes.volumes.begin() + volumes_cnt_initial, m_volumes.volumes.end(),
        [](const GLVolume *volume) { return volume->empty(); }),
        m_volumes.volumes.end());
    for (size_t i = volumes_cnt_initial; i < m_volumes.volumes.size(); ++i) {
        GLVolume* v = m_volumes.volumes[i];
        v->is_outside = ! build_volume.all_paths_inside_vertices_and_normals_interleaved(v->indexed_vertex_array->vertices_and_normals_interleaved, v->indexed_vertex_array->bounding_box());
        v->indexed_vertex_array->finalize_geometry(m_initialized);
    }

    BOOST_LOG_TRIVIAL(debug) << "Loading wipe tower toolpaths in parallel - end" << m_volumes.log_memory_info() << log_memory_info();
}

// While it looks like we can call
// this->reload_scene(true, true)
// the two functions are quite different:
// 1) This function only loads objects, for which the step slaposSliceSupports already finished. Therefore objects outside of the print bed never load.
// 2) This function loads object mesh with the relative scaling correction (the "relative_correction" parameter) was applied,
// 	  therefore the mesh may be slightly larger or smaller than the mesh shown in the 3D scene.
void GLCanvas3D::_load_sla_shells()
{
    const SLAPrint* print = this->sla_print();
    if (print->objects().empty())
        // nothing to render, return
        return;

    auto add_volume = [this](const SLAPrintObject &object, int volume_id, const SLAPrintObject::Instance& instance,
        const TriangleMesh& mesh, const std::array<float, 4>& color, bool outside_printer_detection_enabled) {
        m_volumes.volumes.emplace_back(new GLVolume(color));
        GLVolume& v = *m_volumes.volumes.back();
#if ENABLE_SMOOTH_NORMALS
        v.indexed_vertex_array->load_mesh(mesh, true);
#else
        v.indexed_vertex_array->load_mesh(mesh);
#endif // ENABLE_SMOOTH_NORMALS
        v.indexed_vertex_array->finalize_geometry(m_initialized);
        v.shader_outside_printer_detection_enabled = outside_printer_detection_enabled;
        v.composite_id.volume_id = volume_id;
        v.set_instance_offset(unscale(instance.shift.x(), instance.shift.y(), 0.0));
        v.set_instance_rotation({ 0.0, 0.0, (double)instance.rotation });
        v.set_instance_mirror(X, object.is_left_handed() ? -1. : 1.);
        v.set_convex_hull(mesh.convex_hull_3d());
    };

    // adds objects' volumes
    for (const SLAPrintObject* obj : print->objects())
        if (obj->is_step_done(slaposSliceSupports)) {
            unsigned int initial_volumes_count = (unsigned int)m_volumes.volumes.size();
            for (const SLAPrintObject::Instance& instance : obj->instances()) {
                add_volume(*obj, 0, instance, obj->get_mesh_to_print(), GLVolume::MODEL_COLOR[0], true);
                // Set the extruder_id and volume_id to achieve the same color as in the 3D scene when
                // through the update_volumes_colors_by_extruder() call.
                m_volumes.volumes.back()->extruder_id = obj->model_object()->volumes.front()->extruder_id();
                if (obj->is_step_done(slaposSupportTree) && obj->has_mesh(slaposSupportTree))
                    add_volume(*obj, -int(slaposSupportTree), instance, obj->support_mesh(), GLVolume::SLA_SUPPORT_COLOR, true);
                if (obj->is_step_done(slaposPad) && obj->has_mesh(slaposPad))
                    add_volume(*obj, -int(slaposPad), instance, obj->pad_mesh(), GLVolume::SLA_PAD_COLOR, false);
            }
            double shift_z = obj->get_current_elevation();
            for (unsigned int i = initial_volumes_count; i < m_volumes.volumes.size(); ++ i) {
                // apply shift z
                m_volumes.volumes[i]->set_sla_shift_z(shift_z);
            }
        }

    update_volumes_colors_by_extruder();
}

void GLCanvas3D::_update_sla_shells_outside_state()
{
    check_volumes_outside_state();
}

void GLCanvas3D::_set_warning_notification_if_needed(EWarning warning)
{
    _set_current(true);
    bool show = false;
    auto& t_gcode_viewer = get_gcode_viewer();
    if (!m_volumes.empty()) {
        show = _is_any_volume_outside();
        show &= t_gcode_viewer.has_data() && t_gcode_viewer.is_contained_in_bed() && t_gcode_viewer.get_conflict_result().has_value();
    } else {
        if (wxGetApp().is_editor()) {
            if (current_printer_technology() != ptSLA) {
                unsigned int max_z_layer = t_gcode_viewer.get_layers_z_range().back();
                if (warning == EWarning::ToolHeightOutside) // check if max z_layer height exceed max print height
                    show = t_gcode_viewer.has_data() && t_gcode_viewer.get_max_print_height() > 0.0f &&
                        (t_gcode_viewer.get_layers_zs()[max_z_layer] - t_gcode_viewer.get_max_print_height() >= 1e-6);
                else if (warning == EWarning::ToolpathOutside) { // check if max x,y coords exceed bed area
                    show = t_gcode_viewer.has_data() && !t_gcode_viewer.is_contained_in_bed() &&
                           (t_gcode_viewer.get_max_print_height() - t_gcode_viewer.get_layers_zs()[max_z_layer] >= 1e-6);
                } else if (warning == EWarning::GCodeConflict)
                    show = t_gcode_viewer.has_data() && t_gcode_viewer.is_contained_in_bed() && t_gcode_viewer.get_conflict_result().has_value();
                else if (warning == EWarning::MultiExtruderPrintableError)
                    show = t_gcode_viewer.has_data() && (t_gcode_viewer.get_gcode_check_result().error_code & 1);
                else if (warning == EWarning::MultiExtruderHeightOutside)
                    show = t_gcode_viewer.has_data() && (t_gcode_viewer.get_gcode_check_result().error_code & (1 << 1));
                else if (warning == EWarning::FilamentUnPrintableOnFirstLayer)
                    show = t_gcode_viewer.has_data() && t_gcode_viewer.get_filament_printable_result().has_value();
                else if (warning == EWarning::PrintedWeightOverLimitWarn)
                    show = t_gcode_viewer.has_data() && (t_gcode_viewer.get_gcode_check_result().error_code & (1 << 11));
            }
        }
    }

    _set_warning_notification(warning, show);
}

std::vector<std::array<float, 4>> GLCanvas3D::_parse_colors(const std::vector<std::string>& colors)
{
    static const float INV_255 = 1.0f / 255.0f;

    std::vector<std::array<float, 4>> output(colors.size(), { 1.0f, 1.0f, 1.0f, 1.0f });
    for (size_t i = 0; i < colors.size(); ++i) {
        const std::string& color = colors[i];
        const char* c = color.data() + 1;
        if (color.size() == 7 && color.front() == '#') {
            for (size_t j = 0; j < 3; ++j) {
                int digit1 = hex_digit_to_int(*c++);
                int digit2 = hex_digit_to_int(*c++);
                if (digit1 == -1 || digit2 == -1)
                    break;

                output[i][j] = float(digit1 * 16 + digit2) * INV_255;
            }
        }
    }
    return output;
}

void GLCanvas3D::_push_render_stage(ERenderPipelineStage stage)
{
    m_render_pipeline_stage_stack.push(stage);
}

void GLCanvas3D::_pop_render_stage()
{
    if (m_render_pipeline_stage_stack.size() > 1)
    {
        m_render_pipeline_stage_stack.pop();
    }
}

ERenderPipelineStage GLCanvas3D::_get_current_render_stage() const
{
    return m_render_pipeline_stage_stack.top();
}

void GLCanvas3D::_render_silhouette_effect()
{
    RenderPipelineStageModifier render_pipeline_stage_modifier(*this, ERenderPipelineStage::Silhouette);

    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    if (!p_ogl_manager) {
        return;
    }

    auto& ogl_manager = *p_ogl_manager;
    float t_viewport_scale = 1.0f;
    uint32_t viewport_width = 0;
    uint32_t viewport_height = 0;
    ogl_manager.get_viewport_size(viewport_width, viewport_height);
    viewport_width = viewport_width * t_viewport_scale;
    viewport_height = viewport_height * t_viewport_scale;
    {
        OpenGLManager::FrameBufferModifier frame_buffer_modifier(ogl_manager, "silhouette", EMSAAType::X4);
        frame_buffer_modifier.set_width(viewport_width)
            .set_height(viewport_height);
    }
    // BBS: render silhouette
    glViewport(0, 0, viewport_width, viewport_height);
    glsafe(::glClearColor(0.0f, 0.0f, 0.0f, 0.0f));
    glsafe(::glClearDepth(1.0f));
    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    const auto& p_silhouette_shader = wxGetApp().get_shader("silhouette");
    if (!p_silhouette_shader)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid shader: silhouette. Failed to render highlight effect.";
        return;
    }

    wxGetApp().bind_shader(p_silhouette_shader);

    const auto& picking_color = wxGetApp().get_picking_color();
    p_silhouette_shader->set_uniform("u_base_color", picking_color);

    const Camera& camera = get_active_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    const Transform3d& projection_matrix = camera.get_projection_matrix();
    const Matrix4d view_proj = projection_matrix.matrix() * view_matrix.matrix();
    p_silhouette_shader->set_uniform("u_view_projection_matrix", view_proj);
    _render_objects(m_volumes,GLVolumeCollection::ERenderType::Opaque, false);
    _render_objects(m_volumes, GLVolumeCollection::ERenderType::Transparent, false);
    _render_objects(m_paint_outline_volumes, GLVolumeCollection::ERenderType::Opaque, false,true);
    _render_objects(m_paint_outline_volumes, GLVolumeCollection::ERenderType::Transparent, false, true);
    wxGetApp().unbind_shader();

    // BBS: end render silhouette

    std::string input_fb_name = "silhouette";
    const auto& p_frame_buffer = ogl_manager.get_frame_buffer(input_fb_name);
    if (!p_frame_buffer)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid framebuffer. Failed to render highlight effect.";
        return;
    }

    int stage = 0;

    const std::array<float, 2> viewport_size{ static_cast<float>(viewport_width), static_cast<float>(viewport_height) };

    {
        glViewport(0, 0, viewport_width, viewport_height);
        glsafe(::glDisable(GL_DEPTH_TEST));
        _init_fullscreen_mesh();
        // BBS: gaussian blur
        {
            OpenGLManager::FrameBufferModifier frame_buffer_gaussian_blur33(ogl_manager, "silhouette_gaussian_blur33", EMSAAType::Disabled);
            frame_buffer_gaussian_blur33.set_width(viewport_width)
                .set_height(viewport_height);
        }
        const auto& p_gaussian_blur33_shader = wxGetApp().get_shader("gaussian_blur33");
        if (!p_gaussian_blur33_shader)
        {
            BOOST_LOG_TRIVIAL(error) << "Invalid gaussian_blur33 shader. Failed to render highlight effect.";
            return;
        }
        wxGetApp().bind_shader(p_gaussian_blur33_shader);

        p_gaussian_blur33_shader->set_uniform("u_viewport_size", viewport_size);

        Matrix3f gaussian_blur33_convolution_matrix;
        // https://lodev.org/cgtutor/filtering.html#Gaussian_Blur_
        gaussian_blur33_convolution_matrix.data()[3 * 0 + 0] = 0.077847;
        gaussian_blur33_convolution_matrix.data()[3 * 0 + 1] = 0.123317;
        gaussian_blur33_convolution_matrix.data()[3 * 0 + 2] = 0.077847;
        gaussian_blur33_convolution_matrix.data()[3 * 1 + 0] = 0.123317;
        gaussian_blur33_convolution_matrix.data()[3 * 1 + 1] = 0.195346;
        gaussian_blur33_convolution_matrix.data()[3 * 1 + 2] = 0.123317;
        gaussian_blur33_convolution_matrix.data()[3 * 2 + 0] = 0.077847;
        gaussian_blur33_convolution_matrix.data()[3 * 2 + 1] = 0.123317;
        gaussian_blur33_convolution_matrix.data()[3 * 2 + 2] = 0.077847;
        p_gaussian_blur33_shader->set_uniform("u_convolution_matrix", gaussian_blur33_convolution_matrix);

        const auto color_texture_id = p_frame_buffer->get_color_texture();
        if (!p_frame_buffer->is_texture_valid(color_texture_id))
        {
            BOOST_LOG_TRIVIAL(error) << "Invalid silhouette texture. Failed to render highlight effect.";
            return;
        }
        int stage = 0;
        p_gaussian_blur33_shader->set_uniform("u_sampler", stage);
        glsafe(::glActiveTexture(GL_TEXTURE0 + stage));
        glsafe(::glBindTexture(GL_TEXTURE_2D, color_texture_id));

        s_full_screen_mesh.render_geometry();

        wxGetApp().unbind_shader();
        glsafe(::glEnable(GL_DEPTH_TEST));
        // BBS: end gaussian blur
    }
    ogl_manager.get_viewport_size(viewport_width, viewport_height);
    glViewport(0, 0, viewport_width, viewport_height);
}

void GLCanvas3D::_composite_silhouette_effect()
{
    // BBS: composite silhouette

    const auto& p_ogl_manager = wxGetApp().get_opengl_manager();
    if (!p_ogl_manager) {
        return;
    }
    const auto& p_frame_buffer = p_ogl_manager->get_frame_buffer("silhouette_gaussian_blur33");
    if (!p_frame_buffer)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid framebuffer. Failed to render highlight effect.";
        return;
    }

    const auto color_texture_id = p_frame_buffer->get_color_texture();
    if (!p_frame_buffer->is_texture_valid(color_texture_id))
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid silhouette texture. Failed to render highlight effect.";
        return;
    }

    glsafe(::glDisable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    const auto& p_silhouette_composite_shader = wxGetApp().get_shader("silhouette_composite");
    if (!p_silhouette_composite_shader)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid silhouette shader. Failed to render highlight effect.";
        return;
    }
    wxGetApp().bind_shader(p_silhouette_composite_shader);

    uint32_t viewport_width = 0;
    uint32_t viewport_height = 0;
    p_ogl_manager->get_viewport_size(viewport_width, viewport_height);

    const float alpha = 0.4f;
    Matrix3f convolution_matrix;
    convolution_matrix.data()[3 * 0 + 0] = -alpha;
    convolution_matrix.data()[3 * 0 + 1] = -alpha;
    convolution_matrix.data()[3 * 0 + 2] = -alpha;

    convolution_matrix.data()[3 * 1 + 0] = -alpha;
    convolution_matrix.data()[3 * 1 + 1] = alpha * 9.0f;
    convolution_matrix.data()[3 * 1 + 2] = -alpha;

    convolution_matrix.data()[3 * 2 + 0] = -alpha;
    convolution_matrix.data()[3 * 2 + 1] = -alpha;
    convolution_matrix.data()[3 * 2 + 2] = -alpha;
    p_silhouette_composite_shader->set_uniform("u_convolution_matrix", convolution_matrix);

    const std::array<float, 3> viewport_size_alpha{ static_cast<float>(viewport_width), static_cast<float>(viewport_height), alpha };
    p_silhouette_composite_shader->set_uniform("u_viewport_size_alpha", viewport_size_alpha);

    const auto& picking_color = wxGetApp().get_picking_color();
    p_silhouette_composite_shader->set_uniform("u_picking_color", picking_color);

    const int stage = 0;
    p_silhouette_composite_shader->set_uniform("u_sampler", stage);
    glsafe(::glActiveTexture(GL_TEXTURE0 + stage));
    glsafe(::glBindTexture(GL_TEXTURE_2D, color_texture_id));

    _init_fullscreen_mesh();

    s_full_screen_mesh.render_geometry();

    wxGetApp().unbind_shader();

    glsafe(::glDisable(GL_BLEND));
    // BBS: end composite silhouette
}

bool GLCanvas3D::is_volume_in_plate_boundingbox(const GLVolume &v, int plate_idx, const BoundingBoxf3 &plate_build_volume)
{
    bool ret = v.printable;
    if (plate_idx >= 0) {
        bool          contained          = false;
        BoundingBoxf3 plate_bbox         = plate_build_volume;
        plate_bbox.min(2)                = -1e10;
        const BoundingBoxf3 &volume_bbox = v.transformed_convex_hull_bounding_box();
        if (plate_bbox.contains(volume_bbox) && (volume_bbox.max(2) > 0)) { contained = true; }
        ret &= contained;
    } else {
        ret &= (!v.shader_outside_printer_detection_enabled || !v.is_outside);
    }
    return ret;
}

void GLCanvas3D::_init_fullscreen_mesh()
{
    if (s_full_screen_mesh.is_initialized()) {
        return;
    }
    GLModel::Geometry geo;
    geo.format.type = GLModel::PrimitiveType::Triangles;
    geo.format.vertex_layout = GLModel::Geometry::EVertexLayout::P3T2;

    geo.add_vertex(Vec3f{ -1.0f, -1.0f, 0.0f }, Vec2f{ 0.0f, 0.0f });
    geo.add_vertex(Vec3f{ 3.0f, -1.0f, 0.0f }, Vec2f{ 2.0f, 0.0f });
    geo.add_vertex(Vec3f{ -1.0f, 3.0f, 0.0f }, Vec2f{ 0.0f, 2.0f });

    geo.add_triangle(0, 1, 2);

    s_full_screen_mesh.init_from(std::move(geo));
}

void GLCanvas3D::_rebuild_postprocessing_pipeline(const std::shared_ptr<OpenGLManager>& p_ogl_manager, const std::string& input_framebuffer_name, std::string& output_framebuffer_name, uint32_t width, uint32_t height)
{
    if (!p_ogl_manager) {
        return;
    }

    auto &ogl_manager = *p_ogl_manager;
    const bool offscreen_rendering = input_framebuffer_name != OpenGLManager::s_back_frame;
    if (!offscreen_rendering && !ogl_manager.is_fxaa_enabled()) {
        return;
    }

    _init_fullscreen_mesh();

    uint32_t output_texture_id = UINT32_MAX;
    if (ogl_manager.is_fxaa_enabled()) {
        if (!offscreen_rendering) {
            {
                OpenGLManager::FrameBufferModifier fxaa_frame(ogl_manager, "fxaaframe_temp", EMSAAType::Disabled);
                fxaa_frame.set_width(width)
                    .set_height(height);
            }

            p_ogl_manager->blit_framebuffer(OpenGLManager::s_back_frame, "fxaaframe_temp");
        }

        {
            OpenGLManager::FrameBufferModifier fxaa_frame(ogl_manager, "fxaaframe", EMSAAType::Disabled);
            fxaa_frame.set_width(width)
                .set_height(height);
        }

        // BBS: composite main frame
        glsafe(::glDisable(GL_DEPTH_TEST));
        glsafe(::glDisable(GL_BLEND));

        const auto& p_main_frame_buffer = ogl_manager.get_frame_buffer(offscreen_rendering ? input_framebuffer_name : "fxaaframe_temp");
        if (p_main_frame_buffer) {
            output_texture_id = p_main_frame_buffer->get_color_texture();
            if (p_main_frame_buffer->is_texture_valid(output_texture_id)) {
                const auto& p_fxaa_shader = p_ogl_manager->get_shader("fxaa");
                if (p_fxaa_shader) {
                    p_ogl_manager->bind_shader(p_fxaa_shader);

                    const int stage = 0;
                    p_fxaa_shader->set_uniform("u_sampler", stage);
                    glsafe(::glActiveTexture(GL_TEXTURE0 + stage));
                    glsafe(::glBindTexture(GL_TEXTURE_2D, output_texture_id));

                    const std::array<float, 4> viewport_size{ static_cast<float>(width), static_cast<float>(height), 1.0f / width, 1.0f / height };
                    p_fxaa_shader->set_uniform("u_viewport_size", viewport_size);

                    s_full_screen_mesh.render_geometry();

                    p_ogl_manager->unbind_shader();

                    const auto& p_fxaa_frame_buffer = p_ogl_manager->get_frame_buffer("fxaaframe");
                    if (p_fxaa_frame_buffer) {
                        output_texture_id = p_fxaa_frame_buffer->get_color_texture();
                        if (!p_fxaa_frame_buffer->is_texture_valid(output_texture_id)) {
                            BOOST_LOG_TRIVIAL(error) << "Invalid fxaa texture.";
                        }
                    }
                    else {
                        BOOST_LOG_TRIVIAL(error) << "Invalid fxaa framebuffer.";
                    }
                }
                else {
                    BOOST_LOG_TRIVIAL(error) << "Invalid fxaa shader.";
                }
            }
            else {
                BOOST_LOG_TRIVIAL(error) << "Invalid main frame texture. Failed to composite main frame.";
            }
        }
    }
    else if (offscreen_rendering) {
        const auto& p_main_frame_buffer = ogl_manager.get_frame_buffer(input_framebuffer_name);
        if (p_main_frame_buffer) {
            output_texture_id = p_main_frame_buffer->get_color_texture();
        }
    }

    {
        OpenGLManager::FrameBufferModifier output_frame(ogl_manager, output_framebuffer_name);
        output_frame.set_width(width)
            .set_height(height);
    }

    const auto& p_mainframe_composite_shader = p_ogl_manager->get_shader("mainframe_composite");
    if (!p_mainframe_composite_shader)
    {
        BOOST_LOG_TRIVIAL(error) << "Invalid mainframe composite shader. Failed to composite main frame.";
        return;
    }
    p_ogl_manager->bind_shader(p_mainframe_composite_shader);

    const int stage = 0;
    p_mainframe_composite_shader->set_uniform("u_sampler", stage);
    glsafe(::glActiveTexture(GL_TEXTURE0 + stage));
    glsafe(::glBindTexture(GL_TEXTURE_2D, output_texture_id));

    s_full_screen_mesh.render_geometry();

    p_ogl_manager->unbind_shader();

    // BBS: end composite mainframe
}

void GLCanvas3D::_debug_draw_camera(const Camera& t_camera)
{
    if (!m_unit_cube.is_initialized()) {
        _init_unit_cube();
    }

    const auto& p_flat_shader = wxGetApp().get_shader("flat");
    if (p_flat_shader) {
        glsafe(::glDisable(GL_DEPTH_TEST));
        glsafe(::glLineWidth(2.0f));

        Transform3d final_model_matrix{ Transform3d::Identity() };
        final_model_matrix.data()[0 * 4 + 0] = 2.0f;
        final_model_matrix.data()[1 * 4 + 1] = 2.0f;
        final_model_matrix.data()[2 * 4 + 2] = 2.0f;

        auto vp_matrix = t_camera.get_projection_matrix().matrix() * t_camera.get_view_matrix().matrix();
        auto inv_vp_matrix = vp_matrix.inverse();
        auto m_inv_vp = inv_vp_matrix * final_model_matrix.matrix();
        final_model_matrix = m_inv_vp.eval();

        wxGetApp().bind_shader(p_flat_shader);

        const Camera& camera = get_active_camera();
        const auto& view_matrix = camera.get_view_matrix();
        const auto& proj_matrix = camera.get_projection_matrix();
        auto mv = view_matrix.matrix() * final_model_matrix.matrix();
        Matrix4d final_mv = mv.eval();
        p_flat_shader->set_uniform("view_model_matrix", final_mv);
        p_flat_shader->set_uniform("projection_matrix", proj_matrix);

        m_unit_cube.set_color({ 1.0f, 0.0f, 0.0f, 1.0f });
        m_unit_cube.render_geometry();

        wxGetApp().unbind_shader();
    }
}

void GLCanvas3D::_debug_draw_aabb()
{
    if (!m_unit_cube.is_initialized()) {
        _init_unit_cube();
    }

    std::vector<BoundingBoxf3> bbox_list;

    const auto& partplate_list = wxGetApp().plater()->get_partplate_list().get_plate_list();
    for (int i = 0; i < partplate_list.size(); ++i) {
        const auto& bbox = partplate_list[i]->get_bounding_box(true);
        bbox_list.emplace_back(bbox);
    }

    if (m_gizmos.is_running()) {
        const auto t_aabb = m_gizmos.get_bounding_box();
        if (t_aabb.defined) {
            bbox_list.emplace_back(t_aabb);
        }
    }

    const auto& p_flat_shader = wxGetApp().get_shader("flat");
    if (p_flat_shader) {
        glsafe(::glDisable(GL_DEPTH_TEST));
        glsafe(::glLineWidth(2.0f));
        wxGetApp().bind_shader(p_flat_shader);

        const Camera& camera = get_active_camera();
        const auto& view_matrix = camera.get_view_matrix();
        const auto& proj_matrix = camera.get_projection_matrix();
        p_flat_shader->set_uniform("projection_matrix", proj_matrix);
        m_unit_cube.set_color({ 1.0f, 0.0f, 0.0f, 1.0f });

        for (int i = 0; i < bbox_list.size(); ++i) {
            const auto& bbox = bbox_list[i];
            Vec3f b_min = bbox.min.cast<float>();
            Vec3f b_max = bbox.max.cast<float>();
            Vec3f size = bbox.size().cast<float>();
            const auto& center = bbox.center();

            Transform3d final_model_matrix{ Transform3d::Identity() };
            final_model_matrix.data()[3 * 4 + 0] = center(0);
            final_model_matrix.data()[3 * 4 + 1] = center(1);
            final_model_matrix.data()[3 * 4 + 2] = center(2);
            final_model_matrix.data()[0 * 4 + 0] = size(0);
            final_model_matrix.data()[1 * 4 + 1] = size(1);
            final_model_matrix.data()[2 * 4 + 2] = size(2);

            p_flat_shader->set_uniform("view_model_matrix", view_matrix * final_model_matrix);

            m_unit_cube.render_geometry();
        }

        wxGetApp().unbind_shader();
    }
}

void GLCanvas3D::_init_unit_cube()
{
    GLModel::Geometry geo;
    geo.format.type = GLModel::PrimitiveType::Lines;
    geo.format.vertex_layout = GLModel::Geometry::EVertexLayout::P3;

    const float size = 1.0f;
    Vec3f b_min{ -0.5f, -0.5f, -0.5f };
    Vec3f b_max{ 0.5f, 0.5f, 0.5f };
    geo.add_vertex(Vec3f{ b_min(0), b_min(1), b_min(2) });
    geo.add_vertex(Vec3f{ b_max(0), b_min(1), b_min(2) });
    geo.add_vertex(Vec3f{ b_max(0), b_max(1), b_min(2) });
    geo.add_vertex(Vec3f{ b_min(0), b_max(1), b_min(2) });
    geo.add_vertex(Vec3f{ b_min(0), b_min(1), b_max(2) });
    geo.add_vertex(Vec3f{ b_max(0), b_min(1), b_max(2) });
    geo.add_vertex(Vec3f{ b_max(0), b_max(1), b_max(2) });
    geo.add_vertex(Vec3f{ b_min(0), b_max(1), b_max(2) });

    geo.add_line(0, 1);
    geo.add_line(0, 3);
    geo.add_line(0, 4);

    geo.add_line(1, 2);
    geo.add_line(1, 5);

    geo.add_line(2, 3);
    geo.add_line(2, 6);

    geo.add_line(3, 7);

    geo.add_line(4, 5);
    geo.add_line(4, 7);

    geo.add_line(5, 6);

    geo.add_line(6, 7);

    m_unit_cube.init_from(std::move(geo));
}

void GLCanvas3D::_append_to_frame_callback(const FrameCallback& cb)
{
    m_frame_callback_list.emplace_back(cb);
}

void GLCanvas3D::_render_toolbar()
{
    _render_main_toolbar();
    _render_collapse_toolbar();

    //BBS: GUI refactor: GLToolbar
    _render_imgui_select_plate_toolbar();
    _render_assembly_view_thumbnail_toolbar();
    _render_assembly_steps_view();
    _render_return_toolbar();
    // BBS
    //_render_view_toolbar();
    _render_paint_toolbar();
}

const std::shared_ptr<GLToolbar>& GLCanvas3D::get_main_toolbar() const
{
    if (!m_main_toolbar) {
        m_main_toolbar = std::make_shared<GLToolbar>(GLToolbar::EType::Normal, "Main");
    }
    return m_main_toolbar;
}

void GLCanvas3D::_render_thumbnail_internal(ThumbnailData& thumbnail_data, const ThumbnailsParams& thumbnail_params,
    PartPlateList& partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<std::array<float, 4>>& extruder_colors,
    const std::shared_ptr<GLShaderProgram>& shader,
    Camera::EType                      camera_type,
    Camera::ViewAngleType              camera_view_angle_type,
    bool                               for_picking,
    bool                               ban_light,
    const ExtraThumbData&              extra_thumb_data)
{
    //BBS modify visible calc function
    static std::array<float, 4>       curr_color;
    static const std::array<float, 4> orange = { 0.923f, 0.504f, 0.264f, 1.0f };
    static const std::array<float, 4> gray = { 0.64f, 0.64f, 0.64f, 1.0f };
    GLVolumePtrs                      visible_volumes;
    BoundingBoxf3                     plate_build_volume;
    if (thumbnail_params.use_plate_box) {
        int           plate_idx = thumbnail_params.plate_id;
        PartPlate* plate = partplate_list.get_plate(plate_idx);
        plate_build_volume      = plate->get_build_volume();

        for (GLVolume* vol : volumes.volumes) {
            if (!vol->is_modifier
                && !vol->is_wipe_tower
                && (!thumbnail_params.parts_only || vol->composite_id.volume_id >= 0)
                && (vol->partly_inside || is_volume_in_plate_boundingbox(*vol, plate_idx, plate_build_volume))) {
                    visible_volumes.emplace_back(vol);
            }
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: plate_idx %1% volumes size %2%, shader %3%, use_top_view=%4%, for_picking=%5%") % plate_idx %
            visible_volumes.size() % shader.get() % (int)camera_view_angle_type % for_picking;
    }
    else {
        visible_volumes = volumes.volumes;
    }
    //BoundingBoxf3 volumes_box = plate_build_volume;
    BoundingBoxf3 volumes_box;
    volumes_box.min.z() = 0;
    volumes_box.max.z() = 0;
    if (!visible_volumes.empty()) {
        for (const GLVolume* vol : visible_volumes) {
            volumes_box.merge(vol->transformed_bounding_box());
        }
    }
    volumes_box.min.z() = -Slic3r::BuildVolume::SceneEpsilon;
    double width = volumes_box.max.x() - volumes_box.min.x();
    double depth = volumes_box.max.y() - volumes_box.min.y();
    double height = volumes_box.max.z() - volumes_box.min.z();
    volumes_box.max.x() = volumes_box.max.x() + width * 0.1f;
    volumes_box.min.x() = volumes_box.min.x() - width * 0.1f;
    volumes_box.max.y() = volumes_box.max.y() + depth * 0.1f;
    volumes_box.min.y() = volumes_box.min.y() - depth * 0.1f;
    volumes_box.max.z() = volumes_box.max.z() + height * 0.2f;
    volumes_box.min.z() = volumes_box.min.z() - height * 0.2f;

    Camera camera;
    camera.set_type(camera_type);
    //BBS modify scene box to plate scene bounding box
    //plate_build_volume.min(2) = - plate_build_volume.max(2);
    if (thumbnail_params.use_plate_box) {
        camera.set_scene_box(plate_build_volume);
    }

    camera.apply_viewport(0, 0, thumbnail_data.width, thumbnail_data.height);

    //BoundingBoxf3 plate_box = plate->get_bounding_box(false);
    //plate_box.min.z() = 0.0;
    //plate_box.max.z() = 0.0;

    if (camera_view_angle_type == Camera::ViewAngleType::Top_Plate) {
        float center_x = (plate_build_volume.max(0) + plate_build_volume.min(0)) / 2;
        float center_y = (plate_build_volume.max(1) + plate_build_volume.min(1)) / 2;
        float distance_z = plate_build_volume.max(2) - plate_build_volume.min(2);
        Vec3d center(center_x, center_y, 0.f);
        double zoom_ratio, scale_x, scale_y;

        scale_x = ((double)thumbnail_data.width) / (plate_build_volume.max(0) - plate_build_volume.min(0));
        scale_y = ((double)thumbnail_data.height) / (plate_build_volume.max(1) - plate_build_volume.min(1));
        zoom_ratio = (scale_x <= scale_y) ? scale_x : scale_y;
        camera.look_at(center + distance_z * Vec3d::UnitZ(), center, Vec3d::UnitY());
        camera.set_zoom(zoom_ratio);
        //camera.select_view("top");
    }
    else {
        //camera.zoom_to_box(volumes_box);

        //const Vec3d& target = camera.get_target();
        //double distance = camera.get_distance();
        //camera.look_at(target - 0.707 * distance * Vec3d::UnitY() + 0.3 * distance * Vec3d::UnitZ(), target, Vec3d::UnitY() + Vec3d::UnitZ());

        //BBS: use original iso view for thumbnail
        camera.select_view(camera_view_angle_type);
        camera.zoom_to_box(volumes_box);
    }

    if (thumbnail_params.use_plate_box) {
        camera.apply_projection(plate_build_volume);
    }
    else {
        camera.apply_projection(volumes_box);
    }
    //double near_z = -1.0;
    //double far_z = -1.0;
    //camera.apply_projection(volumes_box, near_z, far_z);

    //GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (!shader) {
        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail with invalid shader");
        return;
    }

    //if (thumbnail_params.transparent_background)
    if (for_picking)
        glsafe(::glClearColor(0.f, 0.f, 0.f, 0.f));
    else {
        const auto& bg_color = thumbnail_params.background_color;
        glsafe(::glClearColor(bg_color.x(), bg_color.y(), bg_color.z(), bg_color.w()));
        //glsafe(::glClearColor(0.50f, 0.5f, 0.5f, 1.0f));
        //glsafe(::glClearColor(0.121568f, 0.121568f, 0.121568f, 1.0f));
        //glsafe(::glClearColor(0.17647f, 0.17647f, 0.17647f, 1.0f));
        //glsafe(::glClearColor(0.906f, 0.906f, 0.906f, 1.0f));
        //glsafe(::glClearColor(0.37647f, 0.37647f, 0.37647f, 0.5f)); too lite
        //glsafe(::glClearColor(0.0f, 0.0f, 0.0f, 0.0f));
    }

    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    glsafe(::glEnable(GL_DEPTH_TEST));
    if (ban_light) {
        glsafe(::glDisable(GL_BLEND));
    }

    const auto& view_matrix = camera.get_view_matrix();
    const auto& projection_matrix = camera.get_projection_matrix();
    shader->set_uniform("ban_light", ban_light);
    if (for_picking) {
        //if (OpenGLManager::can_multisample())
              // This flag is often ignored by NVIDIA drivers if rendering into a screen buffer.
        //    glsafe(::glDisable(GL_MULTISAMPLE));

        glsafe(::glDisable(GL_BLEND));

        static const GLfloat INV_255 = 1.0f / 255.0f;

        // do not cull backfaces to show broken geometry, if any
        glsafe(::glDisable(GL_CULL_FACE));

        for (GLVolume* vol : visible_volumes) {
            // Object picking mode. Render the object with a color encoding the object index.
            // we reserve color = (0,0,0) for occluders (as the printbed)
            // so we shift volumes' id by 1 to get the proper color
            //BBS: remove the bed picking logic
            unsigned int id = vol->model_object_ID;
            //unsigned int id = 1 + volume.second.first;
            unsigned int r = (id & (0x000000FF << 0)) >> 0;
            unsigned int g = (id & (0x000000FF << 8)) >> 8;
            unsigned int b = (id & (0x000000FF << 16)) >> 16;
            unsigned int a = 0xFF;

            const std::array<float, 4> color{ (GLfloat)r * INV_255, (GLfloat)g * INV_255, (GLfloat)b * INV_255, (GLfloat)a * INV_255 };
            shader->set_uniform("uniform_color", color);

            bool is_active = vol->is_active;
            vol->is_active = true;
            vol->picking = true;

            const Transform3d matrix = view_matrix * vol->world_matrix();
            shader->set_uniform("view_model_matrix", matrix);
            shader->set_uniform("projection_matrix", projection_matrix);
            shader->set_uniform("normal_matrix", (Matrix3d)matrix.matrix().block(0, 0, 3, 3).inverse().transpose());
            shader->set_uniform("volume_world_matrix", vol->world_matrix());
            vol->simple_render(shader, model_objects, extruder_colors);
            vol->is_active = is_active;
            vol->picking = false;
        }
        glsafe(::glEnable(GL_CULL_FACE));

        //if (OpenGLManager::can_multisample())
        //    glsafe(::glEnable(GL_MULTISAMPLE));
    }
    else {
        shader->set_uniform("emission_factor", 0.1f);
        for (GLVolume* vol : visible_volumes) {
            //BBS set render color for thumbnails
            curr_color[0] = vol->color[0];
            curr_color[1] = vol->color[1];
            curr_color[2] = vol->color[2];
            curr_color[3] = vol->color[3];

            std::array<float, 4> new_color = adjust_color_for_rendering(curr_color);
            if (ban_light) {
                new_color[3] = (255 - (vol->extruder_id - 1)) / 255.0f;
            }
            shader->set_uniform("uniform_color", new_color);
            shader->set_uniform("volume_world_matrix", vol->world_matrix());
            //BBS set all volume to orange
            //shader->set_uniform("uniform_color", orange);
            /*if (plate_idx > 0) {
                shader->set_uniform("uniform_color", orange);
            }
            else {
                shader->set_uniform("uniform_color", (vol->printable && !vol->is_outside) ? orange : gray);
            }*/
            // the volume may have been deactivated by an active gizmo
            bool is_active = vol->is_active;
            vol->is_active = true;
            const Transform3d matrix = view_matrix * vol->world_matrix();
            shader->set_uniform("view_model_matrix", matrix);
            shader->set_uniform("projection_matrix", projection_matrix);
            shader->set_uniform("normal_matrix", (Matrix3d)matrix.matrix().block(0, 0, 3, 3).inverse().transpose());
            vol->simple_render(shader, model_objects, extruder_colors, ban_light);
            vol->is_active = is_active;
        }
    }

    glsafe(::glDisable(GL_DEPTH_TEST));

    //don't render plate in thumbnail
    //plate->render( false, true, true);

    // restore background color
    //if (thumbnail_params.transparent_background)
    //    glsafe(::glClearColor(1.0f, 1.0f, 1.0f, 1.0f));
    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: finished");
}

void GLCanvas3D::clear_isolated_volumes_cache()
{
    s_isolated_volumes.clear();
    s_isolated_notification_shown        = false;
    s_far_from_origin_notification_shown = false;
    s_bvh_primary_bounds.reset();
    s_bvh_expanded_bounds.reset();
    s_first_primary_bounds.reset();
    s_assemble_candidate_volumes_size = 0;
    s_assemble_ratio                  = 0;
    s_assemble_volume_ratio           = 0;

    // Close stale notifications whose click handler depended on the cleared cache.
    if (auto *plater = wxGetApp().plater()) {
        if (auto *notify_mgr = plater->get_notification_manager()) {
            notify_mgr->close_notification_of_type(NotificationType::BBLIsolatedVolumeInfo);
            notify_mgr->close_notification_of_type(NotificationType::BBLAssemblyFarFromOrigin);
        }
    }
}

void GLCanvas3D::_show_isolated_volumes_notification()
{
    if (s_isolated_volumes.empty())
        return;

    auto* plater = wxGetApp().plater();
    if (!plater)
        return;

    // Use the name copied at detection time: the GLVolume may already have been
    // destroyed by reload_scene / reset_volumes.
    std::string names;
    int count = 0;
    for (const auto& iv : s_isolated_volumes) {
        if (count >= 2 || names.size() > 70) {
            names += "...";
            break;
        }
        if (iv.name.empty() && iv.obj_idx < 0)
            continue;
        if (!names.empty()) names += ", ";
        if (!iv.name.empty()) {
            // Cap a single name so a corrupted/oversized cached string cannot explode allocation.
            constexpr size_t k_max_name_chars = 128;
            names.append(iv.name, 0, std::min(iv.name.size(), k_max_name_chars));
            if (iv.name.size() > k_max_name_chars)
                names += "...";
        } else {
            names += (boost::format("object_%1%") % iv.obj_idx).str();
        }
        ++count;
    }
    if (count == 0)
        return;

    std::string info_text = _u8L("Overview") + ": " + _u8L("Isolated objects detected") + ": " + names + "\n"
                          + _u8L("Click to move them closer to the main body.");

    NotificationManager* notify_mgr = plater->get_notification_manager();
    notify_mgr->push_notification(NotificationType::BBLIsolatedVolumeInfo,
                                  NotificationManager::NotificationLevel::ImportantNotificationLevel,
                                  info_text, _u8L("Move closer"), &OverviewUtils::move_isolated_volumes_closer);
}

void GLCanvas3D::_check_assembly_far_from_origin()
{
    auto *plater = wxGetApp().plater();
    if (!plater) return;

    NotificationManager* notify_mgr = plater->get_notification_manager();
    if (!notify_mgr) return;

    s_far_from_origin_notification_shown = true;

    bool is_far = false;
    if (s_bvh_primary_bounds.defined) {
        const Vec3d origin  = Vec3d::Zero();
        if (!s_bvh_primary_bounds.contains(origin)) {
            const Vec3d clamped = s_bvh_primary_bounds.min.cwiseMax(origin).cwiseMin(s_bvh_primary_bounds.max);
            is_far = (origin - clamped).norm() > 1000.0;
        }
    }

    if (is_far) {
        std::string info_text = _u8L("The main assembly bounding box is too far from the world origin. Reset assembly relationships and move to origin?");
        notify_mgr->push_notification(NotificationType::BBLAssemblyFarFromOrigin,
                                      NotificationManager::NotificationLevel::ImportantNotificationLevel,
                                      info_text, _u8L("Reset to origin"), &OverviewUtils::reset_assembly_to_origin);
    } else {
        notify_mgr->close_notification_of_type(NotificationType::BBLAssemblyFarFromOrigin);
    }
}

static void _collect_bvh_subtree_prims(const tinybvh::BVH& bvh, uint32_t node_idx, std::vector<uint32_t>& prim_indices)
{
    const tinybvh::BVH::BVHNode& node = bvh.bvhNode[node_idx];
    if (node.isLeaf()) {
        for (uint32_t i = 0; i < node.triCount; ++i)
            prim_indices.emplace_back(bvh.primIdx[node.leftFirst + i]);
        return;
    }
    _collect_bvh_subtree_prims(bvh, node.leftFirst, prim_indices);
    _collect_bvh_subtree_prims(bvh, node.leftFirst + 1, prim_indices);
}

static BoundingBoxf3 _bvh_node_bounds(const tinybvh::BVH& bvh, uint32_t node_idx)
{
    const tinybvh::BVH::BVHNode& n = bvh.bvhNode[node_idx];
    BoundingBoxf3 b;
    b.min = Vec3d(n.aabbMin.x, n.aabbMin.y, n.aabbMin.z);
    b.max = Vec3d(n.aabbMax.x, n.aabbMax.y, n.aabbMax.z);
    b.defined = true;
    return b;
}

static BoundingBoxf3 _expand_bounds(const BoundingBoxf3& box, double dist)
{
    BoundingBoxf3 expanded = box;
    expanded.min -= Vec3d(dist, dist, dist);
    expanded.max += Vec3d(dist, dist, dist);
    expanded.defined = true;
    return expanded;
}

static uint32_t _find_largest_leaf_node_by_volume(const tinybvh::BVH& bvh, uint32_t node_idx, uint32_t depth,
                                        double& max_volume, uint32_t& max_depth)
{
    const tinybvh::BVH::BVHNode& node = bvh.bvhNode[node_idx];
    if (node.isLeaf()) {
        const double node_volume = _bvh_node_bounds(bvh, node_idx).volume();
        constexpr double eps = 1e-6;
        if (node_volume > max_volume + eps ||
            (node_volume > max_volume - eps && depth > max_depth)) {
            max_volume = node_volume;
            max_depth  = depth;
            return node_idx;
        }
        return uint32_t(-1);
    }

    uint32_t best_idx = _find_largest_leaf_node_by_volume(bvh, node.leftFirst, depth + 1, max_volume, max_depth);
    const uint32_t right_best_idx = _find_largest_leaf_node_by_volume(bvh, node.leftFirst + 1, depth + 1, max_volume, max_depth);
    if (right_best_idx != uint32_t(-1)) {
        best_idx = right_best_idx;
    }
    return best_idx;
}

// Check if any leaf in subtree A overlaps any leaf in subtree B (cross-subtree test).
static bool _bvh_cross_intersect(const tinybvh::BVH& bvh, uint32_t idx_a, uint32_t idx_b)
{
    if (!_bvh_node_bounds(bvh, idx_a).intersects(_bvh_node_bounds(bvh, idx_b)))
        return false;
    const tinybvh::BVH::BVHNode& a = bvh.bvhNode[idx_a];
    const tinybvh::BVH::BVHNode& b = bvh.bvhNode[idx_b];
    if (a.isLeaf() && b.isLeaf())
        return true;
    if (a.isLeaf())
        return _bvh_cross_intersect(bvh, idx_a, b.leftFirst) ||
               _bvh_cross_intersect(bvh, idx_a, b.leftFirst + 1);
    return _bvh_cross_intersect(bvh, a.leftFirst, idx_b) ||
           _bvh_cross_intersect(bvh, a.leftFirst + 1, idx_b);
}

// Check if any two distinct primitives within this subtree have overlapping bounds.
static bool _bvh_has_self_intersection(const tinybvh::BVH& bvh, uint32_t root_idx,
                                       const std::vector<BoundingBoxf3>& prim_boxes)
{
    std::vector<uint32_t> stack;
    stack.push_back(root_idx);
    while (!stack.empty()) {
        const uint32_t cur = stack.back();
        stack.pop_back();
        const tinybvh::BVH::BVHNode& node = bvh.bvhNode[cur];
        if (node.isLeaf()) {
            if (node.triCount <= 1)
                continue;
            for (uint32_t i = 0; i < node.triCount; ++i) {
                const uint32_t pi = bvh.primIdx[node.leftFirst + i];
                if (pi >= prim_boxes.size()) continue;
                for (uint32_t j = i + 1; j < node.triCount; ++j) {
                    const uint32_t pj = bvh.primIdx[node.leftFirst + j];
                    if (pj >= prim_boxes.size()) continue;
                    if (prim_boxes[pi].intersects(prim_boxes[pj]))
                        return true;
                }
            }
            continue;
        }
        const uint32_t left  = node.leftFirst;
        const uint32_t right = node.leftFirst + 1;
        if (_bvh_cross_intersect(bvh, left, right))
            return true;
        stack.push_back(left);
        stack.push_back(right);
    }
    return false;
}

static void _check_and_exclude_bvh_node(const tinybvh::BVH&               bvh,
                                         uint32_t                           node_idx,
                                         uint32_t                           primary_idx,
                                         BoundingBoxf3&                     primary_bounds,
                                         double                             threshold_dist,
                                         const std::vector<GLVolume*>&      candidate_volumes,
                                         const std::vector<BoundingBoxf3>&  candidate_boxes,
                                         const std::vector<GLCanvas3D::AssemblePoseTarget>& candidate_targets,
                                         std::vector<bool>&                 include_flags)
{
    if (node_idx == primary_idx) {
        return;
    }

    const tinybvh::BVH::BVHNode& node = bvh.bvhNode[node_idx];
    if (node.isLeaf()) {
        const BoundingBoxf3 bounds         = _bvh_node_bounds(bvh, node_idx);
        const Vec3d         primary_center = primary_bounds.center();
        const double        dist           = (bounds.center() - primary_center).norm();
        const bool          intersects     = bounds.intersects(primary_bounds);
        if (intersects) {
            GLCanvas3D::s_bvh_primary_bounds.merge(bounds);
            primary_bounds = _expand_bounds(GLCanvas3D::s_bvh_primary_bounds, GLCanvas3D::s_expand_bvh_box_dist);
#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH merge leaf=%1% dist=%2% => primary expanded to min(%3%,%4%,%5%) max(%6%,%7%,%8%)") % node_idx %
                                           dist % primary_bounds.min.x() % primary_bounds.min.y() % primary_bounds.min.z() % primary_bounds.max.x() % primary_bounds.max.y() %
                                           primary_bounds.max.z();
#endif
            return;
        }

        if (dist > threshold_dist) {
            std::vector<uint32_t> prim_indices;
            _collect_bvh_subtree_prims(bvh, node_idx, prim_indices);

            std::string names;
            for (uint32_t pi : prim_indices) {
                if (pi < candidate_volumes.size()) {
                    if (!names.empty()) names += ", ";
                    names += candidate_volumes[pi]->name;
                }
            }
#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH exclude leaf=%1% name=[%2%] dist=%3%") % node_idx % names % dist;
#endif
            for (uint32_t pi : prim_indices) {
                if (pi < include_flags.size()) include_flags[pi] = false;
                if (pi < candidate_volumes.size()) {
                    GLVolume *vol     = candidate_volumes[pi];
                    const int oid     = vol->object_idx();
                    const int iid     = vol->instance_idx();
                    const int vid     = vol->volume_idx();
                    bool      already = false;
                    // One ModelObject holds many parts. Keep each isolated part, not one entry per object.
                    for (const auto &iv : GLCanvas3D::s_isolated_volumes) {
                        if (iv.obj_idx == oid && iv.instance_idx == iid && iv.volume_idx == vid) {
                            already = true;
                            break;
                        }
                    }
                    if (!already) {
                        GLCanvas3D::IsolatedVolumeInfo info;
                        info.obj_idx            = oid;
                        info.instance_idx       = iid;
                        info.volume_idx         = vid;
                        info.name               = vol->name;
                        info.world_box_assembly = candidate_boxes[pi];
                        if (pi < candidate_targets.size())
                            info.target = candidate_targets[pi];
                        GLCanvas3D::s_isolated_volumes.push_back(std::move(info));
                        const auto &back = GLCanvas3D::s_isolated_volumes.back();
                        BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH isolated: obj_idx=%1% name=%2% stored_obj_idx=%3% target_obj_id=%4% target_inst_id=%5% target_guid=%6%")
                                                       % oid % back.name % back.obj_idx % back.target.object_id % back.target.instance_id % back.target.part_guid;
                    }
                }
            }
        }
        return;
    }

    _check_and_exclude_bvh_node(bvh, node.leftFirst,     primary_idx, primary_bounds, threshold_dist, candidate_volumes, candidate_boxes, candidate_targets, include_flags);
    _check_and_exclude_bvh_node(bvh, node.leftFirst + 1, primary_idx, primary_bounds, threshold_dist, candidate_volumes, candidate_boxes, candidate_targets, include_flags);
}
constexpr double c_bvh_expand_dist = 3.0;
using IsolatedPartKey = std::tuple<int, int, int>; // (object_idx, instance_idx, volume_idx)
struct IsolatedPartKeyHash {
    size_t operator()(const IsolatedPartKey &key) const {
        size_t h = std::hash<int>{}(std::get<0>(key));
        h ^= std::hash<int>{}(std::get<1>(key)) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<int>{}(std::get<2>(key)) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};
static void _reclaim_isolated_volumes_by_bvh(
    const std::vector<GLVolume*>&                    candidate_volumes,
    const std::vector<BoundingBoxf3>&                candidate_boxes,
    std::vector<bool>&                               include_flags,
    const std::unordered_map<IsolatedPartKey, std::vector<size_t>, IsolatedPartKeyHash>& part_to_candidates,
    int&                                             out_iterations)
{
    constexpr int    max_reclaim_iters  = 3;
    constexpr uint32_t PRIMARY_PRIM = 0;
    out_iterations = 0;

    for (int iter = 0; iter < max_reclaim_iters; ++iter) {
        ++out_iterations;
        const size_t iso_count = GLCanvas3D::s_isolated_volumes.size();

        // Build AABB array: [0] = primary bounds, [1..iso_count] = isolated volumes
        std::vector<tinybvh::bvhvec4> iso_aabbs;
        iso_aabbs.reserve((1 + iso_count) * 2);

        {
            const BoundingBoxf3 pb = _expand_bounds(GLCanvas3D::s_bvh_primary_bounds, c_bvh_expand_dist);
            iso_aabbs.emplace_back((float) pb.min.x(), (float) pb.min.y(), (float) pb.min.z(), 0.0f);
            iso_aabbs.emplace_back((float) pb.max.x(), (float) pb.max.y(), (float) pb.max.z(), 0.0f);
        }
        for (const auto& iv : GLCanvas3D::s_isolated_volumes) {
            const BoundingBoxf3 eb = _expand_bounds(iv.world_box_assembly, c_bvh_expand_dist);
            iso_aabbs.emplace_back((float) eb.min.x(), (float) eb.min.y(), (float) eb.min.z(), 0.0f);
            iso_aabbs.emplace_back((float) eb.max.x(), (float) eb.max.y(), (float) eb.max.z(), 0.0f);
        }

        tinybvh::BVH iso_bvh;
        iso_bvh.BuildAABB(iso_aabbs.data(), (uint32_t) (1 + iso_count));

        GLCanvas3D::s_bvh_expanded_bounds = _expand_bounds(GLCanvas3D::s_bvh_primary_bounds, GLCanvas3D::s_expand_bvh_box_dist);
        std::vector<bool> reclaimed(iso_count, false);
        bool              reclaimed_any = false;

        auto reclaim_dfs = [&](auto&& self, uint32_t node_idx) -> void {
            const auto& node = iso_bvh.bvhNode[node_idx];
            BoundingBoxf3 node_box = _bvh_node_bounds(iso_bvh, node_idx);
            if (!node_box.intersects(GLCanvas3D::s_bvh_expanded_bounds))
                return;

            if (node.isLeaf()) {
                for (uint32_t i = 0; i < node.triCount; ++i) {
                    const uint32_t raw_pi = iso_bvh.primIdx[node.leftFirst + i];
                    if (raw_pi == PRIMARY_PRIM)
                        continue;
                    const uint32_t pi = raw_pi - 1; // map back to s_isolated_volumes index
                    if (pi >= iso_count || reclaimed[pi])
                        continue;
                    if (!GLCanvas3D::s_bvh_expanded_bounds.intersects(GLCanvas3D::s_isolated_volumes[pi].world_box_assembly))
                        continue;

                    reclaimed[pi]  = true;
                    reclaimed_any  = true;
                    const auto &iv = GLCanvas3D::s_isolated_volumes[pi];
                    const int   oid = iv.obj_idx;
                    // Reclaim only this part. Sibling volumes of the same object stay isolated.
                    auto map_it    = part_to_candidates.find(IsolatedPartKey(oid, iv.instance_idx, iv.volume_idx));
                    if (map_it != part_to_candidates.end()) {
                        for (size_t j : map_it->second) {
                            include_flags[j] = true;
                            GLCanvas3D::s_bvh_primary_bounds.merge(candidate_boxes[j]);
                        }
                    }
                    GLCanvas3D::s_bvh_expanded_bounds = _expand_bounds(GLCanvas3D::s_bvh_primary_bounds, GLCanvas3D::s_expand_bvh_box_dist);
#if !BBL_RELEASE_TO_PUBLIC
                    BOOST_LOG_TRIVIAL(info) << boost::format("assembly BVH: reclaimed isolated vol obj_idx=%1% name=%2% (bvh pass %3%)")
                        % oid % GLCanvas3D::s_isolated_volumes[pi].name % iter;
#endif
                }
                return;
            }
            self(self, node.leftFirst);
            self(self, node.leftFirst + 1);
        };
        reclaim_dfs(reclaim_dfs, 0);

        if (!reclaimed_any)
            break;

        std::vector<GLCanvas3D::IsolatedVolumeInfo> remaining;
        remaining.reserve(iso_count);
        for (size_t i = 0; i < iso_count; ++i) {
            if (!reclaimed[i])
                remaining.push_back(std::move(GLCanvas3D::s_isolated_volumes[i]));
        }
        GLCanvas3D::s_isolated_volumes = std::move(remaining);

        if (GLCanvas3D::s_isolated_volumes.empty())
            break;
    }
    GLCanvas3D::s_bvh_expanded_bounds = _expand_bounds(GLCanvas3D::s_bvh_primary_bounds, GLCanvas3D::s_expand_bvh_box_dist);
}


void GLCanvas3D::_filter_assembly_thumbnail_candidates_by_bvh(const std::vector<GLVolume*>& assemble_candidate_volumes,
    const std::vector<BoundingBoxf3>&  assemble_candidate_boxes,
    const std::vector<AssemblePoseTarget>& assemble_candidate_targets,
    bool                               skip_single_volume_bvh,
    bool                               rebuild_bvh,
    std::vector<bool>&                 include_candidate_volumes)
{
    if (skip_single_volume_bvh || !rebuild_bvh || assemble_candidate_volumes.size() <= 1) {
        return;
    }

    std::vector<BoundingBoxf3> expanded_boxes;
    expanded_boxes.reserve(assemble_candidate_boxes.size());
    for (const BoundingBoxf3& box : assemble_candidate_boxes)
        expanded_boxes.emplace_back(_expand_bounds(box, c_bvh_expand_dist));

    std::vector<tinybvh::bvhvec4> volume_aabbs;
    volume_aabbs.reserve(expanded_boxes.size() * 2);
    for (const BoundingBoxf3& box : expanded_boxes) {
        volume_aabbs.emplace_back((float)box.min.x(), (float)box.min.y(), (float)box.min.z(), 0.0f);
        volume_aabbs.emplace_back((float)box.max.x(), (float)box.max.y(), (float)box.max.z(), 0.0f);
    }

    tinybvh::BVH volume_bvh;
    volume_bvh.BuildAABB(volume_aabbs.data(), (uint32_t)assemble_candidate_volumes.size());

    BOOST_LOG_TRIVIAL(info) << "assembly thumbnail BVH tree:";
    auto dump_bvh_node = [&volume_bvh, &assemble_candidate_volumes](auto&& self, uint32_t node_idx, const std::string& prefix, bool is_last, bool is_root) -> void {
        const tinybvh::BVH::BVHNode& node         = volume_bvh.bvhNode[node_idx];
        const std::string            branch       = is_root ? "" : (is_last ? "`- " : "|- ");
        const std::string            child_prefix = is_root ? "" : prefix + (is_last ? "   " : "|  ");
        std::string                  node_name    = is_root ? "RootNode" : (node.isLeaf() ? "LeafNode_" : "MergeNode_") + std::to_string(node_idx);

        if (node.isLeaf()) {
            std::string volume_names;
            for (uint32_t i = 0; i < node.triCount; ++i) {
                const uint32_t prim_idx = volume_bvh.primIdx[node.leftFirst + i];
                if (prim_idx >= assemble_candidate_volumes.size()) {
                    continue;
                }
                if (!volume_names.empty()) {
                    volume_names += ", ";
                }
                volume_names += assemble_candidate_volumes[prim_idx]->name;
            }
            if (!volume_names.empty()) {
                node_name += " [" + volume_names + "]";
            }
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH %1%%2%") % prefix % (branch + node_name);
        BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH %1%min:%2%,%3%,%4%; max:%5%,%6%,%7%")
                                       % child_prefix % node.aabbMin.x % node.aabbMin.y % node.aabbMin.z % node.aabbMax.x % node.aabbMax.y %
                                       node.aabbMax.z;

        if (node.isLeaf()) {
            return;
        }

        self(self, node.leftFirst, child_prefix, false, false);
        self(self, node.leftFirst + 1, child_prefix, true, false);
    };
    dump_bvh_node(dump_bvh_node, 0, "", true, true);

    const bool has_intersection = _bvh_has_self_intersection(volume_bvh, 0, expanded_boxes);
    if (!has_intersection) {
        BOOST_LOG_TRIVIAL(info) << "assembly thumbnail BVH: no leaf pairs intersect, skipping (ratio=0)";
        s_assemble_candidate_volumes_size = 0;
        s_assemble_ratio        = 0;
        s_assemble_volume_ratio = 0;
        s_isolated_volumes.clear();
        return;
    }

    double max_leaf_volume = -1.0;
    uint32_t max_leaf_depth = 0;
    const uint32_t primary_idx = _find_largest_leaf_node_by_volume(volume_bvh, 0, 0, max_leaf_volume, max_leaf_depth);
    if (primary_idx == uint32_t(-1)) {
        return;
    }
    BoundingBoxf3 primary_bounds = _bvh_node_bounds(volume_bvh, primary_idx);
    s_first_primary_bounds = primary_bounds;

    const double        threshold_dist = 100.0;

    BOOST_LOG_TRIVIAL(info) << boost::format("assembly thumbnail BVH primary leaf=%1% volume=%2%") % primary_idx % max_leaf_volume;

    s_isolated_volumes.clear();
    s_isolated_notification_shown = false;
    s_far_from_origin_notification_shown = false;
    s_isolated_volumes.reserve(assemble_candidate_volumes.size());
    s_bvh_primary_bounds = primary_bounds;
    s_bvh_expanded_bounds = _expand_bounds(primary_bounds, s_expand_bvh_box_dist);

    _check_and_exclude_bvh_node(volume_bvh, 0, primary_idx, s_bvh_expanded_bounds, threshold_dist,
                                assemble_candidate_volumes, assemble_candidate_boxes, assemble_candidate_targets, include_candidate_volumes);

    if (!s_isolated_volumes.empty()) {
        std::unordered_map<IsolatedPartKey, std::vector<size_t>, IsolatedPartKeyHash> part_to_candidates;
        for (size_t j = 0; j < assemble_candidate_volumes.size(); ++j) {
            const GLVolume *gv = assemble_candidate_volumes[j];
            part_to_candidates[IsolatedPartKey(gv->object_idx(), gv->instance_idx(), gv->volume_idx())].push_back(j);
        }

        int reclaim_iters = 0;
        const auto reclaim_t0 = std::chrono::steady_clock::now();
        _reclaim_isolated_volumes_by_bvh(assemble_candidate_volumes, assemble_candidate_boxes,
                                         include_candidate_volumes, part_to_candidates, reclaim_iters);
        const auto reclaim_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - reclaim_t0).count();
        BOOST_LOG_TRIVIAL(info) << boost::format("assembly BVH: reclaim_isolated_by_bvh done in %1%ms, iterations=%2%, remaining_isolated=%3%")
            % reclaim_ms % reclaim_iters % s_isolated_volumes.size();
    }

    for (int i = (int) s_isolated_volumes.size() - 1; i >= 0; --i) {
        auto is_intersects = s_bvh_expanded_bounds.intersects(s_isolated_volumes[i].world_box_assembly);
        if (s_bvh_expanded_bounds.contains(s_isolated_volumes[i].world_box_assembly) || is_intersects) {
            BOOST_LOG_TRIVIAL(info) << boost::format("assembly BVH: removing false-positive isolated vol obj_idx=%1% (inside expanded bounds)") % s_isolated_volumes[i].obj_idx;
            s_isolated_volumes.erase(s_isolated_volumes.begin() + i);
        }
    }
    const double primary_bounds_volume = s_bvh_primary_bounds.volume();
    double total_volume = primary_bounds_volume;
    for (const IsolatedVolumeInfo& isolated_volume : s_isolated_volumes) {
        if (isolated_volume.world_box_assembly.defined) {
            total_volume += isolated_volume.world_box_assembly.volume();
        }
    }
    s_assemble_volume_ratio = int(primary_bounds_volume * 100.0 / total_volume + 0.01);
}

static long long s_last_bvh_filter_ms = 0;

void GLCanvas3D::_render_assembly_thumbnail_internal(ThumbnailData& thumbnail_data, const ThumbnailsParams& thumbnail_params,
    PartPlateList& partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<std::array<float, 4>>& extruder_colors,
    const std::shared_ptr<GLShaderProgram>& shader,
    Camera::EType                      camera_type,
    Camera::ViewAngleType              camera_view_angle_type,
    bool                               for_picking,
    bool                               ban_light,
    const ExtraThumbData&              extra_thumb_data)
{
    bool is_assemble_view_thumbnail = extra_thumb_data.canvas_type == ECanvasType::CanvasAssembleView;
    if (!is_assemble_view_thumbnail) {
        return;
    }
    const auto render_assembly_t0 = std::chrono::steady_clock::now();
    //BBS modify visible calc function
    static std::array<float, 4>       curr_color;
    static const std::array<float, 4> orange = { 0.923f, 0.504f, 0.264f, 1.0f };
    static const std::array<float, 4> gray = { 0.64f, 0.64f, 0.64f, 1.0f };
    GLVolumePtrs                      visible_volumes;

    struct VolumeTransformBackup {
        GLVolume*                volume{ nullptr };
        Geometry::Transformation instance_transformation;
        Geometry::Transformation volume_transformation;
        Vec3d                    offset_to_assembly{ 0.0, 0.0, 0.0 };
    };
    std::vector<VolumeTransformBackup> assemble_volume_backups;
    auto restore_assemble_volume_transforms = [&assemble_volume_backups]() {
        for (const VolumeTransformBackup& backup : assemble_volume_backups) {
            backup.volume->set_instance_transformation(backup.instance_transformation);
            backup.volume->set_volume_transformation(backup.volume_transformation);
            backup.volume->set_offset_to_assembly(backup.offset_to_assembly);
        }
    };
    std::vector<std::pair<GLVolume*, Vec3d>> thumbnail_offset_backups;
    auto restore_thumbnail_offsets = [&thumbnail_offset_backups]() {
        for (const auto& backup : thumbnail_offset_backups) {
            backup.first->set_instance_offset(backup.second);
        }
    };

    BoundingBoxf3                     plate_build_volume;
    if (thumbnail_params.use_plate_box) {
        int           plate_idx = thumbnail_params.plate_id;
        PartPlate* plate = partplate_list.get_plate(plate_idx);
        plate_build_volume      = plate->get_build_volume();

        for (GLVolume* vol : volumes.volumes) {
            if (!vol->is_modifier
                && !vol->is_wipe_tower
                && (!thumbnail_params.parts_only || vol->composite_id.volume_id >= 0)
                && (vol->partly_inside || is_volume_in_plate_boundingbox(*vol, plate_idx, plate_build_volume))) {
                    visible_volumes.emplace_back(vol);
            }
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: plate_idx %1% volumes size %2%, shader %3%, use_top_view=%4%, for_picking=%5%") % plate_idx %
            visible_volumes.size() % shader.get() % (int)camera_view_angle_type % for_picking;
    }
    else {
        std::vector<GLVolume *>     assemble_candidate_volumes;
        std::vector<BoundingBoxf3>  assemble_candidate_boxes;
        std::vector<AssemblePoseTarget> assemble_candidate_targets;
        bool skip_single_volume_bvh = volumes.volumes.size() == 1 && !volumes.volumes.front()->is_modifier && !volumes.volumes.front()->is_wipe_tower;
        if (!s_enable_bvh) {
            skip_single_volume_bvh = true;
        }
        assemble_candidate_volumes.reserve(volumes.volumes.size());
        assemble_candidate_boxes.reserve(volumes.volumes.size());
        assemble_candidate_targets.reserve(volumes.volumes.size());

        struct AssemblyVolumeRef {
            ModelObject *object{nullptr};
            ModelVolume *volume{nullptr};
        };
        ModelObjectPtrs &prepare_objects = wxGetApp().plater()->model().objects;
        const bool using_assemble_model = &model_objects != &prepare_objects && !model_objects.empty();

        std::unordered_map<size_t, AssemblyVolumeRef> target_by_volume_id;
        std::unordered_map<std::string, AssemblyVolumeRef> target_by_guid;
        for (ModelObject *object : model_objects) {
            if (object == nullptr)
                continue;
            for (ModelVolume *volume : object->volumes) {
                if (volume == nullptr || !volume->is_model_part())
                    continue;
                AssemblyVolumeRef ref{object, volume};
                target_by_volume_id.emplace(volume->id().id, ref);
                if (!volume->assembly_src_guid().empty())
                    target_by_guid.emplace(volume->assembly_src_guid(), ref);
                if (!volume->part_guid().empty())
                    target_by_guid.emplace(volume->part_guid(), ref);
            }
        }

        std::unordered_map<size_t, ModelVolume *> prepare_by_volume_id;
        for (ModelObject *object : prepare_objects) {
            if (object == nullptr)
                continue;
            for (ModelVolume *volume : object->volumes)
                if (volume != nullptr && volume->is_model_part())
                    prepare_by_volume_id.emplace(volume->id().id, volume);
        }

        // Heal missing assemble poses on the prepare model before reading them.
        // Without this, a freshly added primitive can keep the bed (empty_cell) pose on the
        // GLVolume when resolve fails, so the assembly thumbnail shows objects far apart.
        for (ModelObject *po : prepare_objects) {
            if (po == nullptr || po->instances.empty())
                continue;
            bool needs_pos = false;
            for (ModelInstance *inst : po->instances) {
                if (inst != nullptr && !inst->is_assemble_initialized()) {
                    needs_pos = true;
                    break;
                }
            }
            if (needs_pos)
                wxGetApp().plater()->model().set_assembly_pos(po);
            wxGetApp().plater()->ensure_model_object_volume_assemble_initialized(po);
        }

        auto instance_for_volume = [](ModelObject *object, const GLVolume *vol) -> ModelInstance * {
            if (object == nullptr || object->instances.empty())
                return nullptr;
            for (ModelInstance *instance : object->instances)
                if (instance != nullptr && instance->id().id == vol->geometry_id.second)
                    return instance;
            const int inst_idx = vol->instance_idx();
            if (inst_idx >= 0 && inst_idx < (int) object->instances.size())
                return object->instances[inst_idx];
            return object->instances.front();
        };

        auto resolve_assembly_volume_ref = [&](const GLVolume *vol) -> AssemblyVolumeRef {
            auto prepare_it = prepare_by_volume_id.find(vol->geometry_id.first);
            if (prepare_it != prepare_by_volume_id.end()) {
                ModelVolume *prepare_volume = prepare_it->second;
                if (prepare_volume != nullptr)
                    prepare_volume->ensure_part_guid();//need
                const std::string &guid = prepare_volume != nullptr && !prepare_volume->assembly_src_guid().empty() ?
                    prepare_volume->assembly_src_guid() : (prepare_volume ? prepare_volume->part_guid() : std::string());
                if (!guid.empty()) {
                    auto target_by_guid_it = target_by_guid.find(guid);
                    if (target_by_guid_it != target_by_guid.end())
                        return target_by_guid_it->second;
                }
                // Before assemble_model exists, prepare IS the target.
                if (!using_assemble_model && prepare_volume != nullptr) {
                    ModelObject *po = prepare_volume->get_object();
                    if (po != nullptr)
                        return AssemblyVolumeRef{po, prepare_volume};
                }
            }

            auto target_by_id_it = target_by_volume_id.find(vol->geometry_id.first);
            if (target_by_id_it != target_by_volume_id.end())
                return target_by_id_it->second;

            // GLVolumes on the prepare canvas always index the prepare model.
            const int obj_idx = vol->object_idx();
            const int vol_idx = vol->volume_idx();
            if (obj_idx >= 0 && obj_idx < (int) prepare_objects.size()) {
                ModelObject *po = prepare_objects[obj_idx];
                if (po != nullptr && vol_idx >= 0 && vol_idx < (int) po->volumes.size() && po->volumes[vol_idx] != nullptr) {
                    ModelVolume *pv = po->volumes[vol_idx];
                    if (pv->is_model_part()) {
                        pv->ensure_part_guid();
                        if (!pv->part_guid().empty()) {
                            auto git = target_by_guid.find(pv->part_guid());
                            if (git != target_by_guid.end())
                                return git->second;
                        }
                        if (!using_assemble_model)
                            return AssemblyVolumeRef{po, pv};
                    }
                }
            }
            // Last-resort: index into whichever model_objects we were given.
            if (obj_idx >= 0 && obj_idx < (int) model_objects.size()) {
                ModelObject *object = model_objects[obj_idx];
                if (object != nullptr && vol_idx >= 0 && vol_idx < (int) object->volumes.size())
                    return AssemblyVolumeRef{object, object->volumes[vol_idx]};
            }
            return {};
        };

        for (GLVolume *vol : volumes.volumes) {
            // Match plate-thumbnail path (is_volume_in_plate_boundingbox): skip unprintable
            // instances so they neither render nor skew BVH / assemble-ratio.
            if (vol->is_modifier || vol->is_wipe_tower || !vol->printable) {
                continue;
            }

            AssemblyVolumeRef ref = resolve_assembly_volume_ref(vol);
            ModelInstance *instance = instance_for_volume(ref.object, vol);
            // Never keep the prepare-canvas bed pose in the assembly thumbnail: that is what
            // makes freshly added primitives appear far apart (empty_cell spacing) until the
            // user enters the assembly view and derive/sync rebuilds reliable assemble poses.
            if (ref.volume == nullptr || instance == nullptr) {
                BOOST_LOG_TRIVIAL(warning) << "assembly thumbnail: failed to resolve assemble pose for GLVolume"
                    << " obj=" << vol->object_idx() << " vol=" << vol->volume_idx()
                    << " geometry_id=" << vol->geometry_id.first;
                continue;
            }
            if (!instance->is_assemble_initialized()) {
                // Heal on the Model that owns this object (prepare before first enter,
                // assemble_model afterwards). Passing an assemble object into prepare
                // model::set_assembly_pos would walk the wrong object list.
                if (using_assemble_model)
                    wxGetApp().plater()->assemble_model().set_assembly_pos(ref.object);
                else if (ref.object != nullptr)
                    wxGetApp().plater()->model().set_assembly_pos(ref.object);
            }
            if (!ref.volume->is_assemble_initialized())
                ref.volume->set_assemble_transformation(ref.volume->get_transformation());

            assemble_volume_backups.emplace_back(
                VolumeTransformBackup{vol, vol->get_instance_transformation(), vol->get_volume_transformation(), vol->get_offset_to_assembly()});
            vol->set_instance_transformation(instance->get_assemble_transformation());
            // Assembly thumbnail uses per-volume assemble matrix (falls back when not initialized).
            vol->set_volume_transformation(ref.volume->get_assemble_transformation());
            vol->set_offset_to_assembly(instance->get_offset_to_assembly());
            assemble_candidate_volumes.emplace_back(vol);
            assemble_candidate_boxes.emplace_back(vol->transformed_bounding_box());
            // Record who really owns the assemble pose. This is the only identity that survives the
            // prepare/assembly object-list divergence; GLVolume indices address the prepare model here.
            AssemblePoseTarget target;
            target.object_id   = ref.object->id().id;
            target.instance_id = instance->id().id;
            target.part_guid   = !ref.volume->assembly_src_guid().empty() ? ref.volume->assembly_src_guid() : ref.volume->part_guid();
            assemble_candidate_targets.emplace_back(std::move(target));
        }
        s_assemble_candidate_volumes_size = assemble_candidate_volumes.size();
        std::vector<bool> include_candidate_volumes(assemble_candidate_volumes.size(), true);
        const auto bvh_t0 = std::chrono::steady_clock::now();
        _filter_assembly_thumbnail_candidates_by_bvh(assemble_candidate_volumes, assemble_candidate_boxes, assemble_candidate_targets, skip_single_volume_bvh, extra_thumb_data.rebuild_bvh, include_candidate_volumes);
        s_last_bvh_filter_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - bvh_t0).count();

        for (size_t i = 0; i < assemble_candidate_volumes.size(); ++i) {
            if (include_candidate_volumes[i]) {
                visible_volumes.emplace_back(assemble_candidate_volumes[i]);
            }
        }
    }
    // Translate to positive space for thumbnail rendering (same idea as ObjColorDialog).
    BoundingBoxf3 visible_raw_box;
    if (!visible_volumes.empty()) {
        for (const GLVolume* vol : visible_volumes) {
            visible_raw_box.merge(vol->transformed_bounding_box());
        }
    }
    if (visible_raw_box.defined &&
        (visible_raw_box.min.x() < 0.0 || visible_raw_box.min.y() < 0.0 || visible_raw_box.min.z() < 0.0)) {
        const Vec3d thumbnail_offset(
            visible_raw_box.min.x() < 0.0 ? -visible_raw_box.min.x() : 0.0,
            visible_raw_box.min.y() < 0.0 ? -visible_raw_box.min.y() : 0.0,
            visible_raw_box.min.z() < 0.0 ? -visible_raw_box.min.z() : 0.0);
        thumbnail_offset_backups.reserve(visible_volumes.size());
        for (GLVolume* vol : visible_volumes) {
            const Vec3d old_offset = vol->get_instance_offset();
            thumbnail_offset_backups.emplace_back(vol, old_offset);
            vol->set_instance_offset(old_offset + thumbnail_offset);
        }
    }

    //BoundingBoxf3 volumes_box = plate_build_volume;
    BoundingBoxf3 volumes_box;
    volumes_box.min.z() = 0;
    volumes_box.max.z() = 0;
    if (!visible_volumes.empty()) {
        for (const GLVolume* vol : visible_volumes) {
            volumes_box.merge(vol->transformed_bounding_box());
        }
    }
    volumes_box.min.z() = -Slic3r::BuildVolume::SceneEpsilon;
    double width = volumes_box.max.x() - volumes_box.min.x();
    double depth = volumes_box.max.y() - volumes_box.min.y();
    double height = volumes_box.max.z() - volumes_box.min.z();
    volumes_box.max.x() = volumes_box.max.x() + width * 0.1f;
    volumes_box.min.x() = volumes_box.min.x() - width * 0.1f;
    volumes_box.max.y() = volumes_box.max.y() + depth * 0.1f;
    volumes_box.min.y() = volumes_box.min.y() - depth * 0.1f;
    volumes_box.max.z() = volumes_box.max.z() + height * 0.2f;
    volumes_box.min.z() = volumes_box.min.z() - height * 0.2f;

    Camera camera;
    camera.set_type(camera_type);
    //BBS modify scene box to plate scene bounding box
    if (thumbnail_params.use_plate_box) {
        camera.set_scene_box(plate_build_volume);
    }
    camera.apply_viewport(0, 0, thumbnail_data.width, thumbnail_data.height);
    {//BBS: use original iso view for thumbnail
        camera.select_view(camera_view_angle_type);
        camera.zoom_to_box(volumes_box);
    }

    if (thumbnail_params.use_plate_box) {
        camera.apply_projection(plate_build_volume);
    }
    else {
        camera.apply_projection(volumes_box);
    }
    //GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (!shader) {
        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail with invalid shader");
        restore_thumbnail_offsets();
        restore_assemble_volume_transforms();
        return;
    }
    //set background
    {
        const auto& bg_color = thumbnail_params.background_color;
        glsafe(::glClearColor(bg_color.x(), bg_color.y(), bg_color.z(), bg_color.w()));
    }

    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    glsafe(::glEnable(GL_DEPTH_TEST));
    if (ban_light) {
        glsafe(::glDisable(GL_BLEND));
    }

    const auto& view_matrix = camera.get_view_matrix();
    const auto& projection_matrix = camera.get_projection_matrix();
    shader->set_uniform("ban_light", ban_light);
    {//render
        shader->set_uniform("emission_factor", 0.1f);
        for (GLVolume* vol : visible_volumes) {
            //BBS set render color for thumbnails
            curr_color[0] = vol->color[0];
            curr_color[1] = vol->color[1];
            curr_color[2] = vol->color[2];
            curr_color[3] = vol->color[3];

            std::array<float, 4> new_color = adjust_color_for_rendering(curr_color);
            if (ban_light) {
                new_color[3] = (255 - (vol->extruder_id - 1)) / 255.0f;
            }
            shader->set_uniform("uniform_color", new_color);
            shader->set_uniform("volume_world_matrix", vol->world_matrix());
            //BBS set all volume to orange
            //shader->set_uniform("uniform_color", orange);
            /*if (plate_idx > 0) {
                shader->set_uniform("uniform_color", orange);
            }
            else {
                shader->set_uniform("uniform_color", (vol->printable && !vol->is_outside) ? orange : gray);
            }*/
            // the volume may have been deactivated by an active gizmo
            bool is_active = vol->is_active;
            vol->is_active = true;
            const Transform3d matrix = view_matrix * vol->world_matrix();
            shader->set_uniform("view_model_matrix", matrix);
            shader->set_uniform("projection_matrix", projection_matrix);
            shader->set_uniform("normal_matrix", (Matrix3d)matrix.matrix().block(0, 0, 3, 3).inverse().transpose());
            vol->simple_render(shader, model_objects, extruder_colors, ban_light);
            vol->is_active = is_active;
        }
    }
    glsafe(::glDisable(GL_DEPTH_TEST));
    restore_thumbnail_offsets();
    restore_assemble_volume_transforms();

    BOOST_LOG_TRIVIAL(info) << boost::format("render assembly thumbnail: finished, total=%1%ms, bvh_filter=%2%ms")
                                   % std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - render_assembly_t0).count()
                                   % s_last_bvh_filter_ms;
}

void GLCanvas3D::_render_custom_thumbnail_internal(ThumbnailData &                         thumbnail_data,
                                            const ThumbnailsParams &                thumbnail_params,
                                            PartPlateList &                         partplate_list,
                                            ModelObjectPtrs &                       model_objects,
                                            const GLVolumeCollection &              volumes,
                                            std::vector<std::array<float, 4>> &     extruder_colors,
                                            const std::shared_ptr<GLShaderProgram> &shader,
                                            Camera::EType                           camera_type,
                                            Camera::ViewAngleType                   camera_view_angle_type,
                                            bool                                    for_picking,
                                                   bool                                    ban_light,
                                                   const ExtraThumbData&                   extra_thumb_data)
{
    static std::array<float, 4>       curr_color;
    static const std::array<float, 4> orange = {0.923f, 0.504f, 0.264f, 1.0f};
    static const std::array<float, 4> gray   = {0.64f, 0.64f, 0.64f, 1.0f};
    GLVolumePtrs                      visible_volumes;
    GLVolumePtrs                      visible_render_mesh_volumes;
    GLVolumePtrs                      visible_render_vertice_volumes;
    BoundingBoxf3                     plate_build_volume;
    if (thumbnail_params.use_plate_box) {
        int        plate_idx = thumbnail_params.plate_id;
        PartPlate *plate     = partplate_list.get_plate(plate_idx);
        plate_build_volume   = plate->get_build_volume();

        for (GLVolume *vol : volumes.volumes) {
            if (!vol->is_modifier && !vol->is_wipe_tower && (!thumbnail_params.parts_only || vol->composite_id.volume_id >= 0) &&
                (vol->partly_inside || is_volume_in_plate_boundingbox(*vol, plate_idx, plate_build_volume))) {
                visible_volumes.emplace_back(vol);
                if (vol->get_origin_mesh_or_vertice_render()) {
                    visible_render_mesh_volumes.emplace_back(vol);
                } else {
                    visible_render_vertice_volumes.emplace_back(vol);
                }
            }
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: plate_idx %1% volumes size %2%,  use_top_view=%3%, for_picking=%4%") % plate_idx %
                                       visible_volumes.size() %  (int) camera_view_angle_type % for_picking;
    } else {
        visible_volumes = volumes.volumes;
        for (GLVolume *vol : volumes.volumes) {
            if (vol->get_origin_mesh_or_vertice_render()) {
                visible_render_mesh_volumes.emplace_back(vol);
            } else {
                visible_render_vertice_volumes.emplace_back(vol);
            }
        }
    }
    // BoundingBoxf3 volumes_box = plate_build_volume;
    BoundingBoxf3 volumes_box;
    volumes_box.min.z() = 0;
    volumes_box.max.z() = 0;
    if (!visible_volumes.empty()) {
        for (const GLVolume *vol : visible_volumes) {
            volumes_box.merge(vol->transformed_bounding_box());
        }
    }
    volumes_box.min.z() = -Slic3r::BuildVolume::SceneEpsilon;
    double width        = volumes_box.max.x() - volumes_box.min.x();
    double depth        = volumes_box.max.y() - volumes_box.min.y();
    double height       = volumes_box.max.z() - volumes_box.min.z();
    volumes_box.max.x() = volumes_box.max.x() + width * 0.1f;
    volumes_box.min.x() = volumes_box.min.x() - width * 0.1f;
    volumes_box.max.y() = volumes_box.max.y() + depth * 0.1f;
    volumes_box.min.y() = volumes_box.min.y() - depth * 0.1f;
    volumes_box.max.z() = volumes_box.max.z() + height * 0.2f;
    volumes_box.min.z() = volumes_box.min.z() - height * 0.2f;

    Camera camera;
    camera.set_type(camera_type);

    if (thumbnail_params.use_plate_box) { camera.set_scene_box(plate_build_volume); }

    camera.apply_viewport(0, 0, thumbnail_data.width, thumbnail_data.height);

    if (camera_view_angle_type == Camera::ViewAngleType::Top_Plate) {
        float  center_x   = (plate_build_volume.max(0) + plate_build_volume.min(0)) / 2;
        float  center_y   = (plate_build_volume.max(1) + plate_build_volume.min(1)) / 2;
        float  distance_z = plate_build_volume.max(2) - plate_build_volume.min(2);
        Vec3d  center(center_x, center_y, 0.f);
        double zoom_ratio, scale_x, scale_y;

        scale_x    = ((double) thumbnail_data.width) / (plate_build_volume.max(0) - plate_build_volume.min(0));
        scale_y    = ((double) thumbnail_data.height) / (plate_build_volume.max(1) - plate_build_volume.min(1));
        zoom_ratio = (scale_x <= scale_y) ? scale_x : scale_y;
        camera.look_at(center + distance_z * Vec3d::UnitZ(), center, Vec3d::UnitY());
        camera.set_zoom(zoom_ratio);
        // camera.select_view("top");
    } else {
        camera.select_view(camera_view_angle_type);
        camera.zoom_to_box(volumes_box);
    }

    if (thumbnail_params.use_plate_box) {
        camera.apply_projection(plate_build_volume);
    } else {
        camera.apply_projection(volumes_box);
    }

    if (for_picking)
        glsafe(::glClearColor(0.f, 0.f, 0.f, 0.f));
    else {
        const auto &bg_color = thumbnail_params.background_color;
        glsafe(::glClearColor(bg_color.x(), bg_color.y(), bg_color.z(), bg_color.w()));
    }

    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    glsafe(::glEnable(GL_DEPTH_TEST));
    if (ban_light) { glsafe(::glDisable(GL_BLEND)); }

    const auto &view_matrix       = camera.get_view_matrix();
    const auto &projection_matrix = camera.get_projection_matrix();
    const auto &ogl_manager     = wxGetApp().get_opengl_manager();

    std::vector<GLModel> glmodels;
    if (visible_render_mesh_volumes.size() > 0) {
        auto new_shader = ogl_manager->get_shader("thumbnail");
        ogl_manager->bind_shader(new_shader);
        new_shader->set_uniform("ban_light", ban_light);
        new_shader->set_uniform("emission_factor", 0.1f);
        for (GLVolume *vol : visible_render_mesh_volumes) {
            new_shader->set_uniform("volume_world_matrix", vol->world_matrix());
            const Transform3d matrix = view_matrix * vol->world_matrix();
            new_shader->set_uniform("view_model_matrix", matrix);
            new_shader->set_uniform("projection_matrix", projection_matrix);
            new_shader->set_uniform("normal_matrix", (Matrix3d) matrix.matrix().block(0, 0, 3, 3).inverse().transpose());

            if (vol->object_idx() >= 0 && vol->volume_idx() >= 0) {
                int obj_idx   = vol->object_idx();
                int vol_idx   = vol->volume_idx();
                if (obj_idx < (int)model_objects.size()) {
                    const ModelObject* mo = model_objects[obj_idx];
                    if (vol_idx < (int)mo->volumes.size()) {
                        ModelVolume* mv = mo->volumes[vol_idx];
                        if(mv->get_origin_mesh_or_vertice_render() && mv->origin_render_info_ptr) {
                            for (int i = 0; i < mv->origin_render_info_ptr->mesh_with_colors.size(); i++) {
                                auto&    temp_pair = mv->origin_render_info_ptr->mesh_with_colors[i];
                                GLModel temp_render_model;
                                temp_render_model.init_from(temp_pair.first.its);
                                std::array<float, 4> new_color = adjust_color_for_rendering(temp_pair.second);
                                temp_render_model.set_color(ColorRGBA(new_color)); // shader->set_uniform("uniform_color", new_color);
                                temp_render_model.render_geometry();
                                glmodels.emplace_back(temp_render_model);
                            }
                        }
                    }
                }
            }
        }
    }
    if (visible_render_vertice_volumes.size() > 0) {
        auto new_shader = ogl_manager->get_shader("thumbnailWithColor");
        ogl_manager->bind_shader(new_shader);
        new_shader->set_uniform("ban_light", ban_light);
        new_shader->set_uniform("emission_factor", 0.1f);
        for (GLVolume *vol : visible_render_vertice_volumes) {
            new_shader->set_uniform("volume_world_matrix", vol->world_matrix());
            const Transform3d matrix = view_matrix * vol->world_matrix();
            new_shader->set_uniform("view_model_matrix", matrix);
            new_shader->set_uniform("projection_matrix", projection_matrix);
            new_shader->set_uniform("normal_matrix", (Matrix3d) matrix.matrix().block(0, 0, 3, 3).inverse().transpose());

            if (vol->object_idx() >= 0 && vol->volume_idx() >= 0) {
                int obj_idx = vol->object_idx();
                int vol_idx = vol->volume_idx();
                if (obj_idx < (int) model_objects.size()) {
                    const ModelObject *mo = model_objects[obj_idx];
                    if (vol_idx < (int) mo->volumes.size()) {
                        ModelVolume *mv = mo->volumes[vol_idx];
                        if (!mv->get_origin_mesh_or_vertice_render() && mv->origin_render_info_ptr) {
                            auto &  temp_pair = mv->origin_render_info_ptr->vertices_with_colors;
                            if (temp_pair.first.its.vertices.size() == temp_pair.second.size()) {
                                GLModel temp_render_model;
                                temp_render_model.init_from_its_and_color(temp_pair.first.its, temp_pair.second);
                                temp_render_model.render_geometry_with_vertice_color();
                                glmodels.emplace_back(temp_render_model);
                            }
                        }
                    }
                }
            }
        }
    }

    glsafe(::glDisable(GL_DEPTH_TEST));

    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: finished");
}

void GLCanvas3D::_update_brittle_filament_warning(PartPlate *plate, const DynamicPrintConfig &config)
{
    bool brittle_present = plate != nullptr && plate->check_brittle_filament(config);
    _set_warning_notification(EWarning::BrittleFilament, brittle_present);
}

void GLCanvas3D::update_all_objects_unprintable_warning()
{
    if (m_canvas_type == ECanvasType::CanvasAssembleView)
        return;
    if (!wxGetApp().plater())
        return;

    PartPlate *cur_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    const bool show = cur_plate != nullptr && !cur_plate->empty() && cur_plate->is_all_instances_unprintable();
    _set_warning_notification(EWarning::AllObjectsUnprintable, show);
}

void GLCanvas3D::_set_warning_notification(EWarning warning, bool state)
{
    using NotificationLevel = NotificationManager::NotificationLevel;
    enum ErrorType{
        PLATER_WARNING,
        PLATER_ERROR,
        SLICING_SERIOUS_WARNING,
        SLICING_ERROR,
        SLICING_LIMIT_ERROR,
        SLICING_HEIGHT_OUTSIDE
    };
    std::string gc2_pt = wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
    std::string gc2_dep = DevPrinterConfigUtil::get_toolhead_display_name(gc2_pt, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::LowerCase);
    std::string gc2_main = DevPrinterConfigUtil::get_toolhead_display_name(gc2_pt, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::LowerCase);
    const std::vector<std::string> extruder_name_list= {_u8L(gc2_dep.c_str()), _u8L(gc2_main.c_str())};  // in ui, we treat extruder as nozzle
    std::string text;
    ErrorType error = ErrorType::PLATER_WARNING;
    const ModelObject* conflictObj=nullptr;
    const auto& t_gocde_viewer = get_gcode_viewer();
    switch (warning) {
    case EWarning::GCodeConflict: {
        static std::string prevConflictText;
        text  = prevConflictText;
        error = ErrorType::SLICING_SERIOUS_WARNING;
        const auto& t_conflict_result = t_gocde_viewer.get_conflict_result();
        if (!t_conflict_result.has_value()) { break; }
        std::string objName1 = t_conflict_result.value()._objName1;
        std::string objName2 = t_conflict_result.value()._objName2;
        double      height   = t_conflict_result.value()._height;
        int         layer    = t_conflict_result.value().layer;
        text = (boost::format(_u8L("Conflicts of gcode paths have been found at layer %d. Please separate the conflicted objects farther (%s <-> %s).")) % (layer + 1) %
                objName1 % objName2)
                   .str();
        prevConflictText        = text;
        const PrintObject *obj2 = reinterpret_cast<const PrintObject *>(t_conflict_result.value()._obj2);
        conflictObj             = obj2->model_object();
        break;
    }
    case EWarning::ObjectOutside:      text = _u8L("An object is layed over the boundary of plate."); break;
    case EWarning::ToolHeightOutside:  text = _u8L("A G-code path goes beyond the max print height."); error = ErrorType::SLICING_ERROR; break;
    case EWarning::ToolpathOutside:    text = _u8L("A G-code path goes beyond the boundary of plate."); error = ErrorType::SLICING_ERROR; break;
    case EWarning::TPUPrintableError: {
        text = _u8L("Not support printing 2 or more TPU filaments.");
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::FilamentPrintableError: {
        text  = filament_printable_error_msg.ToUTF8();
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::PrintedWeightOverLimitWarn: {
        text  = _u8L("The total printed weight exceeds this printer's recommended capacity and may cause slower printing or print defects.");
        error = ErrorType::PLATER_WARNING;
        break;
    }
    case EWarning::LeftExtruderPrintableError:
    case EWarning::RightExtruderPrintableError: {
        error = ErrorType::PLATER_ERROR;
        break;
    }
    case EWarning::MultiExtruderPrintableError: {
        const auto& t_gcode_check_result = t_gocde_viewer.get_gcode_check_result();
        for (auto error_iter = t_gcode_check_result.print_area_error_infos.begin(); error_iter != t_gcode_check_result.print_area_error_infos.end(); ++error_iter) {
            if (error_iter != t_gcode_check_result.print_area_error_infos.begin()) {
                text += "\n";
            }
            int extruder_id = error_iter->first + 1; // change extruder id to 1 based
            std::string filaments;
            std::vector<int> slice_error_object_idxs;
            for (size_t i = 0; i < error_iter->second.size(); ++i) {
                if (i > 0) {
                    filaments += ", ";
                }
                int filament_id = error_iter->second[i].first + 1; // change filament id to 1 based
                int object_label_id = error_iter->second[i].second;

                filaments += std::to_string(filament_id);
                for (int object_idx = 0; object_idx < (int) m_model->objects.size(); ++object_idx) {
                    const ModelObject *model_object = m_model->objects[object_idx];
                    for (int instance_idx = 0; instance_idx < (int) model_object->instances.size(); ++instance_idx) {
                        const ModelInstance *model_instance = model_object->instances[instance_idx];
                        auto                 expect_id      = model_instance->get_labeled_id();
                        if (object_label_id == expect_id) {
                            slice_error_object_idxs.emplace_back(object_idx);
                        }
                    }
                }
            }
            for (GLVolume *volume : t_gocde_viewer.get_shells().volumes.volumes) {
                for (auto obj_idx : slice_error_object_idxs) {
                    if (volume->object_idx() == obj_idx) {
                        volume->slice_error = true;
                        volume->selected    = true;
                    }
                }
            }
            std::string extruder_name = extruder_name_list[extruder_id-1];
            if (error_iter->second.size() == 1) {
                text += (boost::format(_u8L("Filament %s is placed in the %s, but the generated G-code path exceeds the printable range of the %s.")) %filaments %extruder_name %extruder_name).str();
            }
            else {
                text += (boost::format(_u8L("Filaments %s is placed in the %s, but the generated G-code path exceeds the printable range of the %s.")) %filaments %extruder_name %extruder_name).str();
            }
        }
        error = ErrorType::SLICING_LIMIT_ERROR;
        break;
    }
    case EWarning::MultiExtruderHeightOutside: {
        const auto& t_gcode_check_result = t_gocde_viewer.get_gcode_check_result();
        for (auto error_iter = t_gcode_check_result.print_height_error_infos.begin(); error_iter != t_gcode_check_result.print_height_error_infos.end(); ++error_iter) {
            if (error_iter != t_gcode_check_result.print_height_error_infos.begin()) {
                text += "\n";
            }
            int              extruder_id = error_iter->first + 1; // change extruder id to 1 based
            std::set<int>    filament_ids;
            std::vector<int> slice_error_object_idxs;
            for (size_t i = 0; i < error_iter->second.size(); ++i) {
                int filament_id     = error_iter->second[i].first + 1; // change filament id to 1 based
                int object_label_id = error_iter->second[i].second;
                filament_ids.insert(filament_id);
                for (int object_idx = 0; object_idx < (int) m_model->objects.size(); ++object_idx) {
                    const ModelObject *model_object = m_model->objects[object_idx];
                    for (int instance_idx = 0; instance_idx < (int) model_object->instances.size(); ++instance_idx) {
                        const ModelInstance *model_instance = model_object->instances[instance_idx];
                        auto                 expect_id      = model_instance->get_labeled_id();
                        if (object_label_id == expect_id) {
                            slice_error_object_idxs.emplace_back(object_idx);
                        }
                    }
                }
            }

            std::string filaments;
            int         index = 0;
            for (auto filament_id : filament_ids) {
                if (index > 0) {
                    filaments += ", ";
                }
                filaments += std::to_string(filament_id);
                ++index;
            }

            for (GLVolume* volume : t_gocde_viewer.get_shells().volumes.volumes) {
                for (auto obj_idx : slice_error_object_idxs) {
                    if (volume->object_idx() == obj_idx) {
                        volume->slice_error = true;
                        volume->selected    = true;
                    }
                }
            }
            std::string extruder_name = extruder_name_list[extruder_id-1];
            if (error_iter->second.size() == 1) {
                text += (boost::format(_u8L("Filament %s is placed in the %s, but the generated G-code path exceeds the printable height of the %s.")) % filaments % extruder_name % extruder_name).str();
            } else {
                text += (boost::format(_u8L("Filaments %s is placed in the %s, but the generated G-code path exceeds the printable height of the %s.")) % filaments % extruder_name % extruder_name).str();
            }
        }
        if (!text.empty()) {
            text += "\n";
            text += _u8L("Open wiki for more information.");
        }
        error = ErrorType::SLICING_HEIGHT_OUTSIDE;
        break;
    }

    // BBS: remove _u8L() for SLA
    case EWarning::SlaSupportsOutside: text = ("SLA supports outside the print area were detected."); error = ErrorType::PLATER_ERROR; break;
    case EWarning::SomethingNotShown:  text = _u8L("Only the object being edited is visible."); break;
    case EWarning::ObjectClashed:
        error = ErrorType::PLATER_ERROR;
        break;
    case EWarning::ObjectLimited:
        text = get_object_limited_text();
        break;
    case EWarning::FilamentUnPrintableOnFirstLayer: {
        std::string             warning;
        const auto& t_tilament_result_conflict = t_gocde_viewer.get_filament_printable_result();
        const std::vector<int>& conflict_filament = t_tilament_result_conflict.conflict_filament;
        auto                    iter              = conflict_filament.begin();
        for (int filament : conflict_filament) {
            warning += std::to_string(filament + 1);
            warning += " ";
        }
        text  = (boost::format(_u8L("filaments %s cannot be printed directly on the surface of this plate.")) % warning).str();
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::MixUsePLAAndPETG:
        text = _u8L("PLA and PETG filaments detected in the mixture. Adjust parameters according to the Wiki to ensure print quality.");
        break;
    case EWarning::BrittleFilament:
        text = _u8L("Detected brittle filament (e.g., PPS-CF). Please place the models at the center of the heated bed. Printing near the edge may cause the filament to bend "
                    "excessively and break inside the tube.");
        break;
    case EWarning::MultiFilaNoWipeTower:
        text = _u8L("The prime tower improves multi-color print quality and is recommended.");
        break;
    case EWarning::PrimeTowerOutside:
        text  = _u8L("The prime tower extends beyond the plate boundary.");
        break;
    case EWarning::NozzleFilamentIncompatible: {
        text = _u8L(get_nozzle_filament_incompatible_text());
        break;
    }
    case EWarning::MixtureFilamentIncompatible: {
        text = _u8L(get_filament_mixture_warning_text());
        break;
    }
    case EWarning::FilamentNozzleFlowIncompatible: {
        text = _u8L(get_filament_flow_warning_text());
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::TpuNozzleMultipleFilaments: {
        text = _u8L(get_tpu_nozzle_multi_filaments_warning_text());
        break;
    }
    case EWarning::HighTempNeedWrappingDetection: {
        text = _u8L(get_high_temp_wrapping_warning_text());
        break;
    }
    case EWarning::SingleExtruderMixedFilament: {
        text = _u8L(get_single_extruder_mixed_filament_warning_text());
        break;
    }
    case EWarning::AllObjectsUnprintable:
        text = _u8L("All objects on the plate are unprintable, please check the printable settings in the object list.");
        break;
    case EWarning::FlushingVolumeZero:
        text = _u8L("Partial flushing volume set to 0. Multi-color printing may cause color mixing in models. Please redjust flushing settings.");
        error = ErrorType::SLICING_ERROR;
        break;
    }
    //BBS: this may happened when exit the app, plater is null
    if (!wxGetApp().plater())
        return;
    auto& notification_manager = *wxGetApp().plater()->get_notification_manager();

    switch (error)
    {
    case PLATER_WARNING:
        if (warning == EWarning::MixUsePLAAndPETG) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLMixUsePLAAndPETG, NotificationLevel::WarningNotificationLevel, text, _u8L("Wiki for details"),
                    [](wxEvtHandler*) {
                        std::string language = wxGetApp().app_config->get("language");
                        wxString    region = L"en";
                        if (language.find("zh") == 0)
                        	region = L"zh";
                        wxGetApp().open_browser_with_warning_dialog(wxString::Format(L"https://wiki.bambulab.com/%s/filament-acc/filament/h2d-pla-and-petg-mutual-support", region));
                        return false;
                    });
            }
            else
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLMixUsePLAAndPETG, NotificationLevel::WarningNotificationLevel);
        } else if (warning == EWarning::BrittleFilament) {
            if (state) {
                notification_manager.show_brittle_filament_notification(text, _u8L("Wiki for details"), [](wxEvtHandler *) {
                    std::string language = wxGetApp().app_config->get("language");
                    wxString    region   = (language.find("zh") == 0) ? "zh" : "en";
                    wxGetApp().open_browser_with_warning_dialog(wxString::Format("https://wiki.bambulab.com/%s/x2d-pro/manual/PPA-PPS-printing-guide", region));
                    return false;
                });
            } else
                notification_manager.close_brittle_filament_notification();
        } else if (warning == EWarning::MultiFilaNoWipeTower) {
            if (state) {
                notification_manager.push_notification(NotificationType::BBLMultiFilaNoWipeTower, NotificationLevel::HintNotificationLevel, text, _u8L("Jump to: Prime tower"),
                                                       [](wxEvtHandler *) {
                                                           wxGetApp().sidebar().jump_to_option("enable_prime_tower", Preset::TYPE_PRINT, L"");
                                                           return false;
                                                       });
            } else {
                notification_manager.close_notification_of_type(NotificationType::BBLMultiFilaNoWipeTower);
            }
        } else if (warning == EWarning::NozzleFilamentIncompatible) {
            if(state){
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::WarningNotificationLevel, text);
            }
            else{
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::WarningNotificationLevel);
            }
        } else if (warning == EWarning::TpuNozzleMultipleFilaments) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLTpuNozzleHasMultiFilament, NotificationLevel::WarningNotificationLevel, text);
            } else {
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLTpuNozzleHasMultiFilament, NotificationLevel::WarningNotificationLevel);
            }
        } else if (warning == EWarning::PrintedWeightOverLimitWarn) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLPrintedWeightOverLimitWarn, NotificationLevel::WarningNotificationLevel, text);
            } else {
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLPrintedWeightOverLimitWarn, NotificationLevel::WarningNotificationLevel);
            }
        } else if (warning == EWarning::HighTempNeedWrappingDetection) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLHighTempNeedWrappingDetection, NotificationLevel::WarningNotificationLevel, text,
                    _u8L("Enable Clumping Detection"),
                    [](wxEvtHandler *) {
                        if (Tab *tab = wxGetApp().get_tab(Preset::TYPE_PRINT)) {
                            DynamicPrintConfig cfg;
                            cfg.set_key_value("enable_wrapping_detection", new ConfigOptionBool(true));
                            tab->load_config(cfg);
                            tab->on_value_change("enable_wrapping_detection", boost::any(true));
                        }
                        wxGetApp().sidebar().jump_to_option("enable_wrapping_detection", Preset::TYPE_PRINT, L"");
                        return false;
                    });
            } else {
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLHighTempNeedWrappingDetection, NotificationLevel::WarningNotificationLevel);
            }
        } else if (warning == EWarning::SingleExtruderMixedFilament) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(
                    NotificationType::BBLSingleExtruderMixedFilamentRisk,
                    NotificationLevel::WarningNotificationLevel,
                    text);
            } else {
                notification_manager.close_slicing_customize_error_notification(
                    NotificationType::BBLSingleExtruderMixedFilamentRisk,
                    NotificationLevel::WarningNotificationLevel);
            }
        } else {
            if (state)
                notification_manager.push_plater_warning_notification(text);
            else
                notification_manager.close_plater_warning_notification(text);
        }
        break;
    case PLATER_ERROR:
        if (warning == EWarning::LeftExtruderPrintableError) {
            if (state) {
                if (auto left_str = get_left_extruder_unprintable_text(); !left_str.empty())
                    notification_manager.bbl_show_filament_map_invalid_notification_before_slice(NotificationType::LeftExtruderUnprintableError, left_str);
            }
            else {
                notification_manager.bbl_close_filament_map_invalid_notification_before_slice(NotificationType::LeftExtruderUnprintableError);
            }
        }
        else if (warning == EWarning::RightExtruderPrintableError) {
            if (state) {
                if (auto right_str = get_right_extruder_unprintable_text(); !right_str.empty())
                    notification_manager.bbl_show_filament_map_invalid_notification_before_slice(NotificationType::RightExtruderUnprintableError, right_str);
            }
            else {
                notification_manager.bbl_close_filament_map_invalid_notification_before_slice(NotificationType::RightExtruderUnprintableError);
            }
        }
        else if (warning == EWarning::ObjectClashed) {
            auto str = get_object_clashed_text();
            if(state){
                if (!str.empty())
                    notification_manager.push_plater_error_notification(str);
            }
            else{
                notification_manager.close_plater_error_notification(str);
            }
        }
        else {
            if (state)
                notification_manager.push_plater_error_notification(text);
            else
                notification_manager.close_plater_error_notification(text);
        }
        break;
    case SLICING_SERIOUS_WARNING:
        if (state)
            notification_manager.push_slicing_serious_warning_notification(text, conflictObj ? std::vector<ModelObject const*>{conflictObj} : std::vector<ModelObject const*>{});
        else
            notification_manager.close_slicing_serious_warning_notification(text);
        break;
    case SLICING_ERROR:
        if (warning == EWarning::FilamentUnPrintableOnFirstLayer) {
            if (state) {
                notification_manager.bbl_show_bed_filament_incompatible_notification(text);
            }
            else {
                notification_manager.bbl_close_bed_filament_incompatible_notification();
            }
        }
        else if (warning == EWarning::FilamentPrintableError) {
            if (state){
                const auto full_config = wxGetApp().preset_bundle->full_config();
                // The regroup link opens nothing when grouping is skipped, so only offer it when grouping is available.
                PartPlate *curr_plate = wxGetApp().plater() ? wxGetApp().plater()->get_partplate_list().get_curr_plate() : nullptr;
                const bool show_regroup_link = curr_plate &&
                    curr_plate->all_used_filaments_have_groupable_nozzle() &&
                    !should_skip_filament_grouping(full_config);
                if (!show_regroup_link) {
                    notification_manager.push_slicing_customize_error_notification(NotificationType::BBLFilamentPrintableError, NotificationLevel::ErrorNotificationLevel, text);
                } else {
                    auto callback = [](wxEvtHandler*) {
                        auto plater = wxGetApp().plater();
                        auto partplate = plater->get_partplate_list().get_curr_plate();
                        try_pop_up_before_slice(false, plater, partplate, true, true); // ignore the return value
                        return false;
                    };
                    notification_manager.push_slicing_customize_error_notification(NotificationType::BBLFilamentPrintableError, NotificationLevel::ErrorNotificationLevel, text,  _u8L("Click here to regroup"), callback);
                }
            }
            else
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLFilamentPrintableError, NotificationLevel::ErrorNotificationLevel);
        }
        else if (warning == EWarning::FlushingVolumeZero) {
            if (state) {
                auto callback = [](wxEvtHandler *) {
                    auto                              plater              = wxGetApp().plater();
                    const wxEventTypeTag<SimpleEvent> EVT_SCHEDULE_BACKGROUND_PROCESS(wxNewEventType());
                    open_flushing_dialog(plater, SimpleEvent(EVT_SCHEDULE_BACKGROUND_PROCESS, plater));
                    plater->get_view3D_canvas3D()->reload_scene(true);
                    return false;
                };
                notification_manager.push_flushing_volume_error_notification(NotificationType::BBLFlushingVolumeZero, NotificationLevel::WarningNotificationLevel, text, _u8L("Flushing Volume"), callback);
            } else
                notification_manager.close_flushing_volume_error_notification(NotificationType::BBLFlushingVolumeZero, NotificationLevel::WarningNotificationLevel);
        }
        else if (warning == EWarning::FilamentNozzleFlowIncompatible) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::ErrorNotificationLevel, text);
            } else {
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::ErrorNotificationLevel);
            }
        }
        else {
            if (state)
                notification_manager.push_slicing_error_notification(text, conflictObj ? std::vector<ModelObject const*>{conflictObj} : std::vector<ModelObject const*>{});
            else
                notification_manager.close_slicing_error_notification(text);
        }
        break;
    case SLICING_LIMIT_ERROR:
        if (state)
            notification_manager.bbl_show_filament_map_invalid_notification_after_slice(NotificationType::BBLSliceLimitError, text);
        else
            notification_manager.bbl_close_filament_map_invalid_notification_after_slice(NotificationType::BBLSliceLimitError);
        break;
    case SLICING_HEIGHT_OUTSIDE:
        if (state)
            notification_manager.push_slicing_customize_error_notification(NotificationType::BBLSliceMultiExtruderHeightOutside, NotificationLevel::ErrorNotificationLevel, text);
        else
            notification_manager.close_slicing_customize_error_notification(NotificationType::BBLSliceMultiExtruderHeightOutside, NotificationLevel::ErrorNotificationLevel);
        break;
    default:
        break;
    }
}

bool GLCanvas3D::is_flushing_matrix_error() {

    const auto                &project_config = wxGetApp().preset_bundle->project_config;
    const auto                *matrix_opt     = project_config.option<ConfigOptionFloats>("flush_volumes_matrix");
    const auto                *mode_opt       = project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode");
    if (!matrix_opt || !mode_opt)
        return false;

    bool                       use_fast          = mode_opt->value == PrimeVolumeMode::pvmFast;
    const auto                *multiplier_opt    = project_config.option<ConfigOptionFloats>(use_fast ? "flush_multiplier_fast" : "flush_multiplier");
    if (!multiplier_opt)
        return false;

    const std::vector<double> &config_matrix     = matrix_opt->values;
    const std::vector<double> &config_multiplier = multiplier_opt->values;
    if (config_multiplier.empty() || config_matrix.empty() || config_matrix.size() % config_multiplier.size() != 0)
        return false;

    for (auto multiplier : config_multiplier) {
        if (multiplier == 0 && config_matrix.size() >= config_multiplier.size() * 4) return true;
    }

    int  matrix_len = config_matrix.size() / config_multiplier.size();
    int  row_len    = std::sqrt(matrix_len);
    if (matrix_len <= 0 || row_len <= 0 || row_len * row_len != matrix_len)
        return false;

    for (int i = 0; i < config_matrix.size(); i++)
    {
        int relative_id = i % matrix_len;
        int row_id      = relative_id / row_len;
        int col_id      = relative_id % row_len;
        if (row_id != col_id && config_matrix[i] == 0) return true;
    }
    return false;
}

bool GLCanvas3D::_is_any_volume_outside() const
{
    for (const GLVolume* volume : m_volumes.volumes) {
        if (volume != nullptr && volume->is_outside)
            return true;
    }

    return false;
}

void GLCanvas3D::_update_selection_from_hover()
{
    bool ctrl_pressed = wxGetKeyState(WXK_CONTROL);

    if (m_hover_volume_idxs.empty()) {
        if (!ctrl_pressed && (m_rectangle_selection.get_state() == GLSelectionRectangle::Select))
            m_selection.remove_all();

        return;
    }

    GLSelectionRectangle::EState state = m_rectangle_selection.get_state();

    bool hover_modifiers_only = true;
    for (int i : m_hover_volume_idxs) {
        if (!m_volumes.volumes[i]->is_modifier) {
            hover_modifiers_only = false;
            break;
        }
    }

    bool selection_changed = false;
    if (state == GLSelectionRectangle::Select) {
        bool contains_all = true;
        for (int i : m_hover_volume_idxs) {
            if (!m_selection.contains_volume((unsigned int)i)) {
                contains_all = false;
                break;
            }
        }

        // the selection is going to be modified (Add)
        if (!contains_all) {
            wxGetApp().plater()->take_snapshot(std::string("Select by rectangle"), UndoRedo::SnapshotType::Selection);
            selection_changed = true;
        }
    }
    else {
        bool contains_any = false;
        for (int i : m_hover_volume_idxs) {
            if (m_selection.contains_volume((unsigned int)i)) {
                contains_any = true;
                break;
            }
        }

        // the selection is going to be modified (Remove)
        if (contains_any) {
            wxGetApp().plater()->take_snapshot(std::string("Unselect by rectangle"), UndoRedo::SnapshotType::Selection);
            selection_changed = true;
        }
    }

    if (!selection_changed)
        return;

    Plater::SuppressSnapshots suppress(wxGetApp().plater());

    if ((state == GLSelectionRectangle::Select) && !ctrl_pressed)
        m_selection.clear();

    for (int i : m_hover_volume_idxs) {
        if (state == GLSelectionRectangle::Select) {
            if (hover_modifiers_only) {
                const GLVolume& v = *m_volumes.volumes[i];
                m_selection.add_volume(v.object_idx(), v.volume_idx(), v.instance_idx(), false);
            }
            else
                m_selection.add(i, false);
        }
        else
            m_selection.remove(i);
    }

    if (m_selection.is_empty())
        m_gizmos.reset_all_states();
    else
        m_gizmos.refresh_on_off_state();

    m_gizmos.update_data();
    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
    m_dirty = true;
}

bool GLCanvas3D::_deactivate_arrange_menu()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return false;
    }
    if (p_main_toolbar->is_item_pressed("arrange")) {
        p_main_toolbar->force_right_action(p_main_toolbar->get_item_id("arrange"), *this);
        return true;
    }

    return false;
}

//BBS: add deactivate orient menu
bool GLCanvas3D::_deactivate_orient_menu()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return false;
    }
    if (p_main_toolbar->is_item_pressed("orient")) {
        p_main_toolbar->force_right_action(p_main_toolbar->get_item_id("orient"), *this);
        return true;
    }

    return false;
}

//BBS: add deactivate layersediting menu
bool GLCanvas3D::_deactivate_layersediting_menu()
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return false;
    }
    if (p_main_toolbar->is_item_pressed("layersediting")) {
        p_main_toolbar->force_right_action(p_main_toolbar->get_item_id("layersediting"), *this);
        return true;
    }

    return false;
}

bool GLCanvas3D::_deactivate_collapse_toolbar_items()
{
    GLToolbar& collapse_toolbar = wxGetApp().plater()->get_collapse_toolbar();
    if (collapse_toolbar.is_item_pressed("print")) {
        collapse_toolbar.force_left_action(collapse_toolbar.get_item_id("print"), *this);
        return true;
    }

    return false;
}

void GLCanvas3D::highlight_toolbar_item(const std::string& item_name)
{
    const auto& p_main_toolbar = get_main_toolbar();
    if (!p_main_toolbar) {
        return;
    }
    std::shared_ptr<GLToolbarItem> item = p_main_toolbar->get_item(item_name);
    if (!item || !item->is_visible())
        return;
    m_toolbar_highlighter.init(item, this);
}

void GLCanvas3D::highlight_gizmo(const std::string& gizmo_name)
{
    GLGizmosManager::EType gizmo = m_gizmos.get_gizmo_from_name(gizmo_name);
    if(gizmo == GLGizmosManager::EType::Undefined)
        return;
    m_gizmo_highlighter.init(&m_gizmos, gizmo, this);
}

const Print* GLCanvas3D::fff_print() const
{
    return (m_process == nullptr) ? nullptr : m_process->fff_print();
}

const SLAPrint* GLCanvas3D::sla_print() const
{
    return (m_process == nullptr) ? nullptr : m_process->sla_print();
}

void GLCanvas3D::WipeTowerInfo::apply_wipe_tower() const
{
    if (m_plate_idx >= wxGetApp().plater()->get_partplate_list().get_plate_count()) {
        BOOST_LOG_TRIVIAL(error) << "Invalid plate index: " << m_plate_idx << ">=" << wxGetApp().plater()->get_partplate_list().get_plate_count();
        return;
    }
    // BBS: add partplate logic
    DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
    Vec3d plate_origin = wxGetApp().plater()->get_partplate_list().get_plate(m_plate_idx)->get_origin();
    ConfigOptionFloat wipe_tower_x(m_pos(X) - plate_origin(0));
    ConfigOptionFloat wipe_tower_y(m_pos(Y) - plate_origin(1));

    ConfigOptionFloats* wipe_tower_x_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_x", true);
    ConfigOptionFloats* wipe_tower_y_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_y", true);
    wipe_tower_x_opt->set_at(&wipe_tower_x, m_plate_idx, 0);
    wipe_tower_y_opt->set_at(&wipe_tower_y, m_plate_idx, 0);

    //q->update();
}

void GLCanvas3D::RenderTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), RenderTimerEvent( EVT_GLCANVAS_RENDER_TIMER, *this));
}

void GLCanvas3D::ToolbarHighlighterTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), ToolbarHighlighterTimerEvent(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, *this));
}

void GLCanvas3D::GizmoHighlighterTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), GizmoHighlighterTimerEvent(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, *this));
}

GLCanvas3D::RenderPipelineStageModifier::RenderPipelineStageModifier(GLCanvas3D& canvas, ERenderPipelineStage stage)
    : m_canvas(canvas)
{
    m_canvas._push_render_stage(stage);
}

GLCanvas3D::RenderPipelineStageModifier::~RenderPipelineStageModifier()
{
    m_canvas._pop_render_stage();
}

void GLCanvas3D::ToolbarHighlighter::set_timer_owner(wxEvtHandler* owner, int timerid/* = wxID_ANY*/)
{
    m_timer.SetOwner(owner, timerid);
}

void GLCanvas3D::ToolbarHighlighter::init(const std::shared_ptr<GLToolbarItem>& toolbar_item, GLCanvas3D* canvas)
{
    if (m_timer.IsRunning())
        invalidate();
    if (!toolbar_item || !canvas)
        return;

    m_timer.Start(300, false);

    m_toolbar_item = toolbar_item;
    m_canvas       = canvas;
}

void GLCanvas3D::ToolbarHighlighter::invalidate()
{
    m_timer.Stop();

    if (const auto& p_toolbar_item = m_toolbar_item.lock()) {
        p_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::NotHighlighted);
    }
    m_toolbar_item.reset();
    m_blink_counter = 0;
    m_render_arrow = false;
}

void GLCanvas3D::ToolbarHighlighter::blink()
{
    const auto& p_toolbar_item = m_toolbar_item.lock();
    if (p_toolbar_item) {
        char state = p_toolbar_item->get_highlight();
        if (state != (char)GLToolbarItem::EHighlightState::HighlightedShown)
            p_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::HighlightedShown);
        else
            p_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::HighlightedHidden);

        m_render_arrow = !m_render_arrow;
        m_canvas->set_as_dirty();
    }
    else
        invalidate();

    if ((++m_blink_counter) >= 11)
        invalidate();
}

void GLCanvas3D::GizmoHighlighter::set_timer_owner(wxEvtHandler* owner, int timerid/* = wxID_ANY*/)
{
    m_timer.SetOwner(owner, timerid);
}

void GLCanvas3D::GizmoHighlighter::init(GLGizmosManager* manager, GLGizmosManager::EType gizmo, GLCanvas3D* canvas)
{
    if (m_timer.IsRunning())
        invalidate();
    if (!gizmo || !canvas)
        return;

    m_timer.Start(300, false);

    m_gizmo_manager = manager;
    m_gizmo_type    = gizmo;
    m_canvas        = canvas;
}

void GLCanvas3D::GizmoHighlighter::invalidate()
{
    m_timer.Stop();

    if (m_gizmo_manager) {
        m_gizmo_manager->set_highlight(GLGizmosManager::EType::Undefined, false);
    }
    m_gizmo_manager = nullptr;
    m_gizmo_type = GLGizmosManager::EType::Undefined;
    m_blink_counter = 0;
    m_render_arrow = false;
}

void GLCanvas3D::GizmoHighlighter::blink()
{
    if (m_gizmo_manager) {
        if (m_blink_counter % 2 == 0)
            m_gizmo_manager->set_highlight(m_gizmo_type, true);
        else
            m_gizmo_manager->set_highlight(m_gizmo_type, false);

        m_render_arrow = !m_render_arrow;
        m_canvas->set_as_dirty();
    }
    else
        invalidate();

    if ((++m_blink_counter) >= 11)
        invalidate();
}

const ModelVolume *get_model_volume(const GLVolume &v, const Model &model)
{
    const ModelVolume * ret = nullptr;

    if (v.object_idx() < (int)model.objects.size()) {
        const ModelObject *obj = model.objects[v.object_idx()];
        if (v.volume_idx() < (int)obj->volumes.size())
            ret = obj->volumes[v.volume_idx()];
    }

    return ret;
}

ModelVolume *get_model_volume(const ObjectID &volume_id, const ModelObjectPtrs &objects)
{
    for (const ModelObject *obj : objects)
        for (ModelVolume *vol : obj->volumes)
            if (vol->id() == volume_id)
                return vol;
    return nullptr;
}

ModelVolume *get_model_volume(const GLVolume &v, const ModelObject& object) {
    if (v.volume_idx() < 0)
        return nullptr;

    size_t volume_idx = static_cast<size_t>(v.volume_idx());
    if (volume_idx >= object.volumes.size())
        return nullptr;

    return object.volumes[volume_idx];
}

ModelVolume *get_selected_model_volume(const GLCanvas3D &canvas)
{
    auto gl_volume = get_selected_gl_volume(canvas);
    if (gl_volume) {
        return get_model_volume(*gl_volume, canvas.get_model()->objects);
    }
    return nullptr;
}

ModelVolume *get_model_volume(const GLVolume &v, const ModelObjectPtrs &objects)
{
    if (v.object_idx() < 0)
        return nullptr;
    size_t objext_idx = static_cast<size_t>(v.object_idx());
    if (objext_idx >= objects.size())
        return nullptr;
    if (objects[objext_idx] == nullptr)
        return nullptr;
    return get_model_volume(v, *objects[objext_idx]);
}

GLVolume *get_first_hovered_gl_volume(const GLCanvas3D &canvas)
{
    int hovered_id_signed =  canvas.get_first_hover_volume_idx();
    if (hovered_id_signed < 0)
        return nullptr;

    size_t              hovered_id = static_cast<size_t>(hovered_id_signed);
    const GLVolumePtrs &volumes    = canvas.get_volumes().volumes;
    if (hovered_id >= volumes.size())
        return nullptr;

    return volumes[hovered_id];
}

GLVolume *get_selected_gl_volume(const GLCanvas3D &canvas)
{
    const GLVolume *gl_volume = get_selected_gl_volume(canvas.get_selection());
    if (gl_volume == nullptr) return nullptr;

    const GLVolumePtrs &gl_volumes = canvas.get_volumes().volumes;
    for (GLVolume *v : gl_volumes)
        if (v->composite_id == gl_volume->composite_id) return v;
    return nullptr;
}

ModelObject *get_selected_model_object(GLCanvas3D &canvas) {
    auto v = get_selected_gl_volume(canvas);
    if (v) {
        auto mo = get_model_object(*v, canvas.get_model()->objects);
        return mo;
    }
    else {
        int out_object_idx;
        return canvas.get_selection().get_selected_single_object(out_object_idx);
    }
    return nullptr;
}

ModelObject *get_model_object(const GLVolume &gl_volume, const Model &model) { return get_model_object(gl_volume, model.objects); }

ModelObject *get_model_object(const GLVolume &gl_volume, const ModelObjectPtrs &objects)
{
    if (gl_volume.object_idx() < 0) return nullptr;
    size_t objext_idx = static_cast<size_t>(gl_volume.object_idx());
    if (objext_idx >= objects.size()) return nullptr;
    return objects[objext_idx];
}

ModelInstance *get_model_instance(const GLVolume &gl_volume, const Model &model) { return get_model_instance(gl_volume, model.objects); }

ModelInstance *get_model_instance(const GLVolume &gl_volume, const ModelObjectPtrs &objects)
{
    if (gl_volume.instance_idx() < 0) return nullptr;
    ModelObject *object = get_model_object(gl_volume, objects);
    return get_model_instance(gl_volume, *object);
}

ModelInstance *get_model_instance(const GLVolume &gl_volume, const ModelObject &object)
{
    if (gl_volume.instance_idx() < 0) return nullptr;
    size_t instance_idx = static_cast<size_t>(gl_volume.instance_idx());
    if (instance_idx >= object.instances.size()) return nullptr;
    return object.instances[instance_idx];
}

} // namespace GUI
} // namespace Slic3r
