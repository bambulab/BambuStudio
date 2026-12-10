#include <catch2/catch.hpp>

#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

#include <boost/filesystem.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

struct FloatingShellMoves
{
    size_t total   = 0; // extrusion moves inside "Floating vertical shell"
    size_t slowed  = 0; // of those, the ones inside a "; Slow Down" block (bridge speed)
};

FloatingShellMoves count_floating_shell_moves(const std::string &gcode)
{
    FloatingShellMoves moves;
    bool in_floating_shell = false;
    bool in_slow_down      = false;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind("; FEATURE:", 0) == 0)
            in_floating_shell = line.find("Floating vertical shell") != std::string::npos;
        else if (line.rfind("; Slow Down Start", 0) == 0)
            in_slow_down = true;
        else if (line.rfind("; Slow Down End", 0) == 0)
            in_slow_down = false;
        else if (in_floating_shell && line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos) {
            ++moves.total;
            if (in_slow_down)
                ++moves.slowed;
        }
    }
    return moves;
}

} // namespace

// A cone narrows every layer, so ensure_vertical_shell_thickness adds narrow solid bands along its wall that sit
// on the sparse infill of the layer below. Those bands are filled as closed concentric loops; the stretches over
// sparse infill must be printed at bridge speed, or the filament doesn't bond and stays on the nozzle.
TEST_CASE("Floating vertical shell loops over sparse infill are printed at bridge speed", "[FloatingVerticalShell]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // full_print_config() copies enum-vector defaults without their keys map, and exporting G-code serializes
    // every option; rebuild those options from their definitions, which set the map.
    for (const std::string &key : config.keys())
        if (const ConfigOptionDef *def = config.def()->get(key); def != nullptr && def->type == coEnums)
            config.set_key_value(key, def->create_default_option());
    config.set_deserialize_strict({
        { "sparse_infill_density", "10%" },
        { "sparse_infill_pattern", "crosshatch" },
        { "ensure_vertical_shell_thickness", "enabled" },
        { "detect_floating_vertical_shell", "1" },
        { "layer_height", "0.16" },
        { "enable_support", "0" },
    });

    Model        model;
    ModelObject *object = model.add_object();
    object->add_volume(make_cone(15., 30.));
    object->add_instance();
    object->translate(100., 100., 0.); // centre of the default 200 x 200 bed
    object->ensure_on_bed();
    Print print;
    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();

    print.set_status_silent();
    print.process();
    // Not Test::gcode(): it exports to a bare relative name, whose empty parent directory export_gcode() fails to
    // create, and passes no result, which export_gcode() dereferences.
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    GCodeProcessorResult result;
    print.export_gcode(path.string(), &result, nullptr);
    std::ifstream file(path.string());
    const std::string gcode((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();
    boost::filesystem::remove(path);

    const FloatingShellMoves moves = count_floating_shell_moves(gcode);

    REQUIRE(moves.total > 0);
    CHECK(moves.slowed > 0);
}
