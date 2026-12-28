// Filaments purged into the chute instead of being primed on the prime tower.
#include <catch2/catch.hpp>

#include <map>
#include <set>
#include <sstream>
#include <boost/filesystem/string_file.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_data.hpp"

using namespace Slic3r;

namespace {

struct SliceResult
{
    std::string                    gcode;
    std::map<int, double>          tower_e;       // filament -> length extruded on the prime tower
    std::map<double, double>       layer_tower_e; // print z -> length extruded on the prime tower
    std::map<int, int>             changes;       // filament -> number of changes to it
    std::vector<std::pair<int, double>> chute;    // filament, purged length
    std::map<int, int>             wipes;         // filament -> number of nozzle wipes between the purge and leaving the wiper
    std::map<size_t, double>       flushed;       // filament -> volume reported as flushed
};

// A plate on a stem. Filament 1 prints the object and the supports, filament 2 the support interface.
SliceResult slice_plate(bool chute, const std::string &printer_model, double volume = 60., bool skip = false)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(2);
    config.set_deserialize_strict({
        { "printer_model", printer_model }, { "handle_hotend_as_extruder", 1 }, { "extruder_max_nozzle_count", "9" },
        { "extruder_nozzle_stats", "Standard#9" }, { "filament_map", "1,1" }, { "filament_nozzle_map", "0,1" }, { "filament_volume_map", "0,0" },
        { "single_extruder_multi_material", 1 }, { "enable_prime_tower", 1 }, { "use_relative_e_distances", 1 },
        { "filament_type", "PLA;PETG" }, { "filament_adhesiveness_category", "100,300" }, { "filament_diameter", "1.75,1.75" },
        { "filament_colour", "#FFFFFF;#FF0000" }, { "flush_volumes_matrix", "0,200,200,0" },
        { "filament_change_length_nc", "0,0" }, { "filament_idle_travel_cooling_enabled", "0,0" },
        { "enable_support", 1 }, { "support_type", "normal(auto)" }, { "support_interface_filament", 2 },
        { "support_filament", 1 }, { "support_interface_top_layers", 3 }, { "skirt_loops", 0 }, { "brim_type", "no_brim" },
        { "wipe_tower_x", "100" }, { "wipe_tower_y", "100" },
        { "printable_area", "0x0,300x0,300x300,0x300" },
        { "filament_prime_in_chute", chute ? "0,1" : "0,0" }, { "filament_skip_prime", skip ? "0,1" : "0,0" },
    });
    config.set_key_value("filament_chute_prime_volume", new ConfigOptionFloats({ 60., volume }));
    config.set_key_value("change_filament_gcode", new ConfigOptionString(
        "T[next_filament_id]\n"
        "{if is_prime_tower_interface && filament_tower_interface_purge_volume !=0}\n"
        "M620.13 W0 L{filament_tower_interface_purge_volume} T{filament_tower_interface_print_temp} R0.0\n"
        "{endif}\n"
        "M983.3\n"
        "G387 Y295 J1 F60000\n"
        "G387 Y265 J1 F18000\n"));
    // Defaults of vectors of enums miss the names needed to export the config into G-code.
    for (const std::string &key : config.keys()) {
        const t_config_enum_values *names = print_config_def.get(key)->enum_keys_map;
        if (auto *enums = dynamic_cast<ConfigOptionEnumsGeneric *>(config.option(key)))
            enums->keys_map = names;
        else if (auto *enums = dynamic_cast<ConfigOptionEnumsGenericNullable *>(config.option(key)))
            enums->keys_map = names;
    }

    TriangleMesh mesh = make_cube(12., 12., 4.);
    mesh.translate(9.f, 9.f, 0.f);
    TriangleMesh plate = make_cube(30., 30., 2.);
    plate.translate(0.f, 0.f, 4.f);
    mesh.merge(plate);

    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "object.stl";
    object->add_volume(std::move(mesh));
    object->add_instance()->set_offset(Vec3d(30., 30., 0.));
    object->ensure_on_bed();

    Print print;
    print.set_status_silent();
    print.set_plate_origin(Vec3d::Zero());
    print.auto_assign_extruders(object);
    print.apply(model, config);

    SliceResult result;
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    print.process();
    GCodeProcessorResult processed;
    print.export_gcode(path.string(), &processed, nullptr);
    result.flushed = processed.print_statistics.flush_per_filament;
    boost::filesystem::load_string_file(path, result.gcode);
    boost::filesystem::remove(path);

    std::istringstream lines(result.gcode);
    std::string        line, feature;
    int                filament = 0;
    double             z        = 0.;
    std::string        previous[3];
    while (std::getline(lines, line)) {
        if (line.rfind("G387 Y295", 0) == 0 && previous[0] == "M400" && previous[1].rfind("G150.1", 0) == 0 && previous[2] == "M983.3")
            ++result.wipes[filament];
        previous[2] = previous[1];
        previous[1] = previous[0];
        previous[0] = line;
        if (line.rfind("; FEATURE: ", 0) == 0)
            feature = line.substr(11);
        else if (line.rfind("; Z_HEIGHT: ", 0) == 0)
            z = std::atof(line.c_str() + 12);
        else if (line.size() > 1 && line[0] == 'T' && std::isdigit(line[1])) {
            filament = std::atoi(line.c_str() + 1);
            ++result.changes[filament];
        } else if (line.rfind("M620.13 ", 0) == 0)
            result.chute.emplace_back(filament, std::atof(line.c_str() + line.find('L') + 1));
        else if (line.rfind("G1 ", 0) == 0 && feature == "Prime tower" && line.find(" E") != std::string::npos &&
                 (line.find('X') != std::string::npos || line.find('Y') != std::string::npos)) {
            const double e = std::atof(line.c_str() + line.find(" E") + 2);
            if (e > 0.) {
                result.tower_e[filament] += e;
                result.layer_tower_e[z] += e;
            }
        }
    }
    return result;
}

} // namespace

TEST_CASE("A filament purged into the chute stays off the prime tower", "[ChutePrime]")
{
    const std::string printer_model = GENERATE("Bambu Lab H3C", "Bambu Lab P3C");
    const SliceResult off = slice_plate(false, printer_model);
    const SliceResult on  = slice_plate(true, printer_model, 72.);

    // Without the option both filaments are primed on the tower.
    CHECK(off.chute.empty());
    CHECK(off.wipes.empty());
    CHECK(off.tower_e.at(0) > 0.);
    CHECK(off.tower_e.at(1) > 0.);

    // With it every change to the second filament purges into the chute, and only the first one prints the tower.
    CHECK(on.changes == off.changes);
    REQUIRE(on.changes.at(1) > 0);
    CHECK(int(on.chute.size()) == on.changes.at(1));
    CHECK(on.wipes == std::map<int, int>{{1, on.changes.at(1)}});
    for (const auto &[filament, length] : on.chute) {
        CHECK(filament == 1);
        CHECK(length == Approx(72. / (0.25 * M_PI * 1.75 * 1.75)).epsilon(0.001));
    }
    CHECK(on.tower_e.at(0) > 0.);
    CHECK(on.tower_e.count(1) == 0);
    // The purge is reported for the filament that was purged.
    CHECK(on.flushed.count(0) == off.flushed.count(0));
    REQUIRE(on.flushed.count(1) == 1);
    CHECK(on.flushed.at(1) == Approx(72. * on.changes.at(1)).epsilon(0.001));

    // The first filament fills the place of the second one: no layer of the tower is missing.
    CHECK(on.layer_tower_e.size() == off.layer_tower_e.size());
}

TEST_CASE("A filament that is not purged stays off the prime tower", "[ChutePrime]")
{
    const SliceResult off = slice_plate(false, "Bambu Lab H3C");
    // Skipping the purge wins over purging into the chute.
    for (bool chute : {false, true}) {
        const SliceResult skip = slice_plate(chute, "Bambu Lab H3C", 72., true);
        CHECK(skip.changes == off.changes);
        CHECK(skip.chute.empty());
        CHECK(skip.wipes == std::map<int, int>{{1, skip.changes.at(1)}});
        CHECK(skip.flushed.count(1) == 0);
        CHECK(skip.tower_e.at(0) > 0.);
        CHECK(skip.tower_e.count(1) == 0);
        CHECK(skip.layer_tower_e.size() == off.layer_tower_e.size());
    }
}

TEST_CASE("Purging into the chute is only used by the H3C and P3C", "[ChutePrime]")
{
    const SliceResult on = slice_plate(true, "Bambu Lab H2C");
    CHECK(on.chute.empty());
    CHECK(on.tower_e.at(1) > 0.);
}
