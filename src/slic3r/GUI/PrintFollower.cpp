#include "PrintFollower.hpp"

#include <algorithm>
#include <cmath>

#include <imgui/imgui.h>
#include <wx/timer.h>

#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "IMSlider.hpp"
#include "GCodeViewer.hpp"
#include "ImGuiWrapper.hpp"
#include "format.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"

namespace Slic3r {
namespace GUI {

namespace {
constexpr int POLL_INTERVAL_MS = 1000;

wxString format_duration(int seconds)
{
    if (seconds <= 0)
        return {};
    const int hours   = seconds / 3600;
    const int minutes = (seconds % 3600) / 60;
    if (hours > 0)
        return wxString::Format("%dh%02dm", hours, minutes);
    return wxString::Format("%dm", std::max(minutes, 1));
}
} // namespace

PrintFollower::PrintFollower() = default;

PrintFollower::~PrintFollower()
{
    if (m_poll_timer)
        m_poll_timer->Stop();
}

void PrintFollower::set_enabled(GLCanvas3D& canvas, bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    m_canvas  = &canvas;
    // Re-apply the printer's layer right away the next time update() runs.
    m_applied_index = -1;
    m_applied_dev_id.clear();

    if (!m_poll_timer) {
        m_poll_timer = std::make_unique<wxTimer>();
        m_poll_timer->Bind(wxEVT_TIMER, [this](wxTimerEvent&) { on_poll(); });
    }
    if (enabled) {
        m_printer = read_selected_printer();
        m_poll_timer->Start(POLL_INTERVAL_MS);
    } else {
        m_poll_timer->Stop();
    }
    canvas.set_as_dirty();
}

bool PrintFollower::PrinterSnapshot::same_display(const PrinterSnapshot& o) const
{
    return has_machine == o.has_machine && connected == o.connected && printing == o.printing &&
           layer_supported == o.layer_supported && dev_id == o.dev_id && printer_name == o.printer_name &&
           task_name == o.task_name && status == o.status && layer == o.layer && total_layers == o.total_layers &&
           percent == o.percent && left_seconds / 60 == o.left_seconds / 60;
}

void PrintFollower::on_poll()
{
    if (!m_enabled || m_canvas == nullptr)
        return;
    PrinterSnapshot snap = read_selected_printer();
    if (snap.same_display(m_printer))
        return;
    m_printer = std::move(snap);
    m_canvas->set_as_dirty();
    wxWakeUpIdle();
}

int PrintFollower::layer_to_slider_index(int printer_layer, int printer_total, int slider_max)
{
    if (printer_layer <= 0 || slider_max < 0)
        return -1;

    const int slider_layers = slider_max + 1;
    int index;
    if (printer_total <= 0 || printer_total == slider_layers)
        index = printer_layer - 1;
    else
        index = static_cast<int>(std::lround(static_cast<double>(printer_layer) / printer_total * slider_layers)) - 1;

    return std::clamp(index, 0, slider_max);
}

PrintFollower::PrinterSnapshot PrintFollower::read_selected_printer()
{
    PrinterSnapshot snap;

    DeviceManager* dev_manager = wxGetApp().getDeviceManager();
    if (dev_manager == nullptr)
        return snap;
    MachineObject* obj = dev_manager->get_selected_machine();
    if (obj == nullptr)
        return snap;

    snap.has_machine     = true;
    snap.connected       = obj->is_connected();
    snap.dev_id          = obj->get_dev_id();
    snap.printer_name    = obj->get_dev_name();
    snap.status          = obj->print_status;
    snap.printing        = obj->is_in_printing();
    snap.task_name       = obj->subtask_name;
    snap.layer_supported = obj->is_support_layer_num;
    snap.layer           = obj->curr_layer;
    snap.total_layers    = obj->total_layers;
    snap.percent         = obj->mc_print_percent;
    snap.left_seconds    = obj->mc_left_time;
    return snap;
}

void PrintFollower::update(gcode::GCodeViewer& viewer)
{
    const bool following = m_enabled && m_printer.connected && m_printer.printing && m_printer.layer_supported && m_printer.layer > 0;
    viewer.set_highlight_top_layer(following);

    IMSlider* layers_slider = viewer.get_layers_slider();
    if (!m_enabled || layers_slider == nullptr)
        return;

    m_slider_layers = layers_slider->GetMaxValue() + 1;

    if (!m_printer.connected || !m_printer.printing || !m_printer.layer_supported)
        return;

    const int index = layer_to_slider_index(m_printer.layer, m_printer.total_layers, layers_slider->GetMaxValue());
    if (index < 0)
        return;
    // Only move the slider when the printer moves on, so the user can still scrub between updates.
    if (index == m_applied_index && m_printer.dev_id == m_applied_dev_id)
        return;

    if (layers_slider->is_one_layer())
        layers_slider->SetLowerValue(index);
    else
        layers_slider->SetLowerValue(layers_slider->GetMinValue());
    layers_slider->SetHigherValue(index);
    layers_slider->set_as_dirty();

    m_applied_index  = index;
    m_applied_dev_id = m_printer.dev_id;
}

void PrintFollower::render(GLCanvas3D& canvas, float left_offset, bool has_gcode)
{
    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const bool    dark  = GUI_App::dark_mode();

    const float margin = 10.0f * canvas.get_scale();
    imgui.set_next_window_pos(left_offset + margin, margin, ImGuiCond_Always, 0.0f, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
    imgui.begin(std::string("##print_follower"),
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);

    bool enabled = m_enabled;
    if (imgui.bbl_checkbox(_L("Follow printer"), enabled, true, dark))
        set_enabled(canvas, enabled);

    if (m_enabled) {
        const PrinterSnapshot& p = m_printer;
        wxString line;
        ImVec4   color = dark ? ImGuiWrapper::COL_WHITE : ImVec4(0.2f, 0.2f, 0.2f, 1.0f);

        if (!p.has_machine) {
            line  = _L("No printer selected. Pick one in the Device tab.");
            color = ImGuiWrapper::COL_ORANGE_LIGHT;
        } else if (!p.connected) {
            line  = format_wxstr(_L("%1%: offline"), p.printer_name);
            color = ImGuiWrapper::COL_ORANGE_LIGHT;
        } else if (!p.printing) {
            line = format_wxstr(_L("%1%: not printing"), p.printer_name);
        } else if (!p.layer_supported) {
            line  = format_wxstr(_L("%1%: this printer does not report the current layer"), p.printer_name);
            color = ImGuiWrapper::COL_ORANGE_LIGHT;
        } else if (p.layer <= 0) {
            line = format_wxstr(_L("%1%: preparing (%2%)"), p.printer_name, p.status);
        } else {
            line = format_wxstr(_L("%1%: layer %2% / %3%  ·  %4%%%"), p.printer_name, p.layer, p.total_layers, p.percent);
            const wxString left = format_duration(p.left_seconds);
            if (!left.empty())
                line += "  ·  " + format_wxstr(_L("%1% left"), left);
            color = ImGuiWrapper::COL_GREEN_LIGHT;
        }
        ImGui::TextColored(color, "%s", into_u8(line).c_str());

        if (!has_gcode)
            ImGui::TextColored(ImGuiWrapper::COL_ORANGE_LIGHT, "%s",
                               into_u8(_L("Open and slice the plate that is being printed to see it here.")).c_str());

        if (p.printing && !p.task_name.empty())
            ImGui::TextDisabled("%s", p.task_name.c_str());

        if (has_gcode && p.printing && p.layer_supported && p.total_layers > 0 && m_slider_layers > 0 && p.total_layers != m_slider_layers) {
            const wxString warn = format_wxstr(_L("The printer has %1% layers, this preview has %2%. Showing the position proportionally: is this the file being printed?"),
                                               p.total_layers, m_slider_layers);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 360.0f);
            ImGui::TextColored(ImGuiWrapper::COL_ORANGE_LIGHT, "%s", into_u8(warn).c_str());
            ImGui::PopTextWrapPos();
        }
    }

    imgui.end();
    ImGui::PopStyleVar();
}

} // namespace GUI
} // namespace Slic3r
