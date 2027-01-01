#ifndef slic3r_GUI_PrintFollower_hpp_
#define slic3r_GUI_PrintFollower_hpp_

#include <memory>
#include <string>

class wxTimer;

namespace Slic3r {
namespace GUI {

class GLCanvas3D;
class IMSlider;
namespace gcode { class GCodeViewer; }

// "Follow printer" mode for the Preview tab.
//
// While enabled, the layers slider of the G-code preview tracks the layer the
// selected printer reports over MQTT (MachineObject::curr_layer), so the 3D view
// shows the part exactly as far as it has been printed. The slider is only moved
// when the printer reports a new layer, so the user can still scrub in between.
class PrintFollower
{
public:
    PrintFollower();
    ~PrintFollower();

    bool is_enabled() const { return m_enabled; }
    void set_enabled(GLCanvas3D& canvas, bool enabled);

    // Call once per Preview frame (with G-code loaded), before the sliders' dirty flags are processed.
    // While following a print, the layer being printed is drawn in color and the printed ones in grey.
    void update(gcode::GCodeViewer& viewer);

    // Draws the small "Follow printer" panel at the top left of the Preview canvas,
    // left_offset pixels from the left edge (to clear the plate list).
    // has_gcode is false while the plate has not been sliced yet.
    void render(GLCanvas3D& canvas, float left_offset, bool has_gcode);

    // Maps the printer's 1-based layer number (out of printer_total layers) to an
    // index of the layers slider, whose indices run from 0 to slider_max.
    // When the layer counts differ (e.g. another file is printing), the position
    // is scaled proportionally. Returns -1 when there is nothing to show.
    static int layer_to_slider_index(int printer_layer, int printer_total, int slider_max);

private:
    struct PrinterSnapshot
    {
        bool        has_machine{ false };
        bool        connected{ false };
        bool        printing{ false };
        bool        layer_supported{ false };
        std::string dev_id;
        std::string printer_name;
        std::string task_name;
        std::string status;
        int         layer{ 0 };
        int         total_layers{ 0 };
        int         percent{ 0 };
        int         left_seconds{ 0 };

        bool same_display(const PrinterSnapshot& o) const;
    };

    static PrinterSnapshot read_selected_printer();
    void on_poll();

    // MQTT pushes update MachineObject in the background but never repaint the
    // Preview, so while following we poll the printer and repaint on change.
    std::unique_ptr<wxTimer> m_poll_timer;
    GLCanvas3D*     m_canvas{ nullptr };
    bool            m_enabled{ false };
    int             m_applied_index{ -1 };
    std::string     m_applied_dev_id;
    int             m_slider_layers{ 0 };
    PrinterSnapshot m_printer;
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_GUI_PrintFollower_hpp_
