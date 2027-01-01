#include <catch2/catch.hpp>

#include <map>
#include <sstream>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

// Avoid crossing walls keeps the plate's boundary while it prints the objects of one layer, because rebuilding
// it for each object is slow on a full plate (bambulab/BambuStudio#8572). It must not outlive the layer.
TEST_CASE("Avoid crossing walls routes around the objects of the current layer only", "[AvoidCrossingWalls]")
{
    // Three boxes in a row. The middle one is the shortest, so travels between the outer two pass over it.
    const double short_height = 2., tall_height = 4.;
    struct Box { double x, height; };
    Model model;
    for (const Box &box : {Box{50., tall_height}, Box{80., short_height}, Box{110., tall_height}}) {
        ModelObject *object = model.add_object();
        object->name = "box.stl";
        object->add_volume(make_cube(20., 20., box.height));
        object->add_instance()->set_offset(Vec3d(box.x, 80., 0.));
        object->ensure_on_bed();
    }

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"reduce_crossing_wall", "1"}, {"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"},
                                   {"skirt_loops", "0"}, {"brim_type", "no_brim"}, {"enable_prime_tower", "0"}});
    // Enum lists in full_print_config() come without their value names, which exporting needs.
    for (const std::string &key : config.keys())
        if (auto *option = dynamic_cast<ConfigOptionEnumsGenericNullable *>(config.option(key)); option)
            option->keys_map = config.def()->get(key)->enum_keys_map;
        else if (auto *option = dynamic_cast<ConfigOptionEnumsGeneric *>(config.option(key)); option)
            option->keys_map = config.def()->get(key)->enum_keys_map;

    Print print;
    for (ModelObject *object : model.objects) print.auto_assign_extruders(object);
    print.apply(model, config);
    print.set_status_silent();
    print.process();

    const BoundingBoxf3 middle = model.objects[1]->instance_bounding_box(0);
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    GCodeProcessorResult result;
    print.export_gcode(path.string(), &result, nullptr);

    // Travel moves that end over the middle box, by print height.
    std::map<double, int> stops_over_middle;
    {
        boost::nowide::ifstream file(path.string());
        double print_z = 0.;
        for (std::string line; std::getline(file, line);) {
            if (line.rfind("; Z_HEIGHT: ", 0) == 0 || line.rfind(";Z:", 0) == 0) {
                print_z = std::stod(line.substr(line.find(':') + 1));
                stops_over_middle[print_z];
            } else if (line.rfind("G1 ", 0) == 0 && line.find(" E") == std::string::npos) {
                std::istringstream words(line);
                double x = NAN, y = NAN;
                for (std::string word; words >> word;) {
                    if (word[0] == 'X') x = std::stod(word.substr(1));
                    if (word[0] == 'Y') y = std::stod(word.substr(1));
                }
                if (x > middle.min.x() && x < middle.max.x() && y > middle.min.y() && y < middle.max.y()) ++stops_over_middle[print_z];
            }
        }
    }
    boost::filesystem::remove(path);

    int layers_below = 0, layers_above = 0;
    for (const auto &[print_z, stops] : stops_over_middle) {
        INFO("print height " << print_z);
        if (print_z > short_height + EPSILON) {
            ++layers_above;
            CHECK(stops == 0);
        } else if (print_z > EPSILON) {
            ++layers_below;
            CHECK(stops > 0);
        }
    }
    CHECK(layers_below == 10);
    CHECK(layers_above == 10);
}
