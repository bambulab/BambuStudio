#include <catch2/catch.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

constexpr double box_size = 10.;

struct LayerTrace
{
    std::vector<int>      visits;             // boxes in the order they are printed, consecutive repeats removed
    std::map<int, double> length;             // extruded length per box
};

// What the outer two boxes are printed with. The middle box always uses filament 1.
enum class OuterBoxes {
    Filament2,
    Filament2WithModifier, // a modifier splits each box into two touching regions of the same filament
    MixedFilament,         // filament 3 mixed from 1 and 2, each printing a part of the layer height
};

// One object of three touching boxes in a row, so the outer two are separate patches of a single island.
// The result is keyed by the print height in microns and the filament.
using Trace = std::map<std::pair<int, int>, LayerTrace>;

Trace slice_three_boxes(std::initializer_list<ConfigBase::SetDeserializeItem> items, OuterBoxes outer = OuterBoxes::Filament2)
{
    const size_t       num_filaments = outer == OuterBoxes::MixedFilament ? 3 : 2;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(num_filaments);
    config.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(num_filaments, 1.75)));
    config.set_key_value("filament_colour", new ConfigOptionStrings(std::vector<std::string>(num_filaments, "#FF6A13")));
    config.set_key_value("filament_type", new ConfigOptionStrings(std::vector<std::string>(num_filaments, "PLA")));
    config.set_key_value("filament_map", new ConfigOptionInts(std::vector<int>(num_filaments, 1)));
    std::vector<double> flush(num_filaments * num_filaments, 140.);
    for (size_t i = 0; i < num_filaments; ++i)
        flush[i * (num_filaments + 1)] = 0.;
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats(flush));
    // Loaded presets have one value per filament in every filament_* option; set_num_filaments() resizes only a few.
    for (const std::string &key : config.keys())
        if (boost::starts_with(key, "filament_"))
            if (auto *opt = dynamic_cast<ConfigOptionVectorBase *>(config.optptr(key)); opt && opt->size() == 1)
                opt->resize(num_filaments, nullptr);
    if (outer == OuterBoxes::MixedFilament) {
        config.option<ConfigOptionBools>("filament_is_mixed")->values.back()                = true;
        config.option<ConfigOptionStrings>("filament_mixed_components")->values.back()      = "1,2";
        config.option<ConfigOptionStrings>("filament_mixed_sublayer_ratios")->values.back() = "0.5,0.5";
        config.set_key_value("enable_mixed_color_sublayer", new ConfigOptionBool(true));
    }
    // The default values of enum lists don't carry their names, which writing the config into the G-code needs.
    for (const std::string &key : config.keys())
        if (auto *enums = dynamic_cast<ConfigOptionEnumsGeneric *>(config.optptr(key)))
            enums->keys_map = config.def()->get(key)->enum_keys_map;
        else if (auto *nullable_enums = dynamic_cast<ConfigOptionEnumsGenericNullable *>(config.optptr(key)))
            nullable_enums->keys_map = config.def()->get(key)->enum_keys_map;
    config.set_deserialize_strict({
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"layer_height", 0.2},
        {"initial_layer_print_height", 0.2},
        {"wall_loops", 2},
        {"sparse_infill_density", "20%"},
        {"use_relative_e_distances", 1},
    });
    config.set_deserialize_strict(items);

    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "boxes.stl";
    for (int i = 0; i < 3; ++i) {
        TriangleMesh box = make_cube(box_size, box_size, 2.);
        box.translate(float(i * box_size), 0.f, 0.f);
        object->add_volume(std::move(box))->config.set("extruder", i == 1 ? 1 : int(num_filaments));
        if (i != 1 && outer == OuterBoxes::Filament2WithModifier) {
            TriangleMesh half = make_cube(box_size, box_size / 2., 2.);
            half.translate(float(i * box_size), 0.f, 0.f);
            object->add_volume(std::move(half), ModelVolumeType::PARAMETER_MODIFIER)->config.set("wall_loops", 3);
        }
    }
    object->add_instance()->set_offset(Vec3d(50., 50., 0.));
    object->ensure_on_bed();

    Print print;
    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.set_plate_origin(Vec3d::Zero()); // the app always sets it, and it has no initial value
    print.set_status_silent();
    print.process();
    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("%%%%-%%%%.gcode");
    GCodeProcessorResult          result;
    print.export_gcode(path.string(), &result, nullptr);

    const PrintObject &print_object = *print.objects().front();
    BoundingBox        bbox         = get_extents(print_object.layers().front()->lslices);
    const Point        shift        = print_object.instances().front().shift;
    bbox.translate(shift.x(), shift.y());
    const Vec2d min = unscaled<double>(bbox.min), max = unscaled<double>(bbox.max);
    REQUIRE(std::abs(max.x() - min.x() - 3. * box_size) < 0.1);

    Trace       layers;
    int         filament = 0;
    GCodeReader reader;
    reader.apply_config(print.config());
    reader.parse_file(path.string(), [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string cmd(line.cmd());
        if (cmd == "T0" || cmd == "T1")
            filament = cmd[1] - '0';
        if (!line.extruding(self) || line.dist_XY(self) <= 0.f)
            return;
        const double x = 0.5 * (self.x() + line.new_X(self)), y = 0.5 * (self.y() + line.new_Y(self));
        if (x < min.x() || x > max.x() || y < min.y() || y > max.y())
            return; // start G-code or prime tower
        const int   box   = std::min(2, int((x - min.x()) / box_size));
        LayerTrace &layer = layers[{int(std::lround(self.z() * 1000.)), filament}];
        if (layer.visits.empty() || layer.visits.back() != box)
            layer.visits.emplace_back(box);
        layer.length[box] += line.dist_XY(self);
    });
    boost::filesystem::remove(path);
    REQUIRE(layers.size() >= 10);
    return layers;
}

// Each box is printed in one go: no box is left and returned to with the same filament.
void check_no_returns(const Trace &layers)
{
    bool both_patches = false;
    for (const auto &[key, layer] : layers) {
        const auto [z, filament] = key;
        CAPTURE(z, filament, layer.visits);
        for (int box = 0; box < 3; ++box)
            CHECK(std::count(layer.visits.begin(), layer.visits.end(), box) <= 1);
        both_patches |= layer.length.count(0) > 0 && layer.length.count(2) > 0;
    }
    CHECK(both_patches);
}

} // namespace

TEST_CASE("Separate patches of one island are finished one by one", "[IslandPatchOrder]")
{
    const std::string wall_generator = GENERATE("classic", "arachne");
    const int         infill_first   = GENERATE(0, 1);
    CAPTURE(wall_generator, infill_first);
    check_no_returns(slice_three_boxes({{"enable_prime_tower", 0}, {"wall_generator", wall_generator}, {"is_infill_first", infill_first}}));
}

TEST_CASE("Touching regions of one filament stay in one patch", "[IslandPatchOrder]")
{
    check_no_returns(slice_three_boxes({{"enable_prime_tower", 0}}, OuterBoxes::Filament2WithModifier));
}

TEST_CASE("Separate patches of a mixed filament are finished one by one", "[IslandPatchOrder]")
{
    Trace layers = slice_three_boxes({{"enable_prime_tower", 0}}, OuterBoxes::MixedFilament);
    // The first layer is not divided between the components: filament 1 prints all three boxes, which touch and so are one patch.
    REQUIRE(layers.count({200, 1}) == 0);
    layers.erase({200, 0});
    // Above it, each component prints at its own height.
    REQUIRE(layers.count({300, 0}) == 1);
    check_no_returns(layers);
}

TEST_CASE("Purging into infill prints every extrusion of a split island once", "[IslandPatchOrder]")
{
    const Trace expected  = slice_three_boxes({{"enable_prime_tower", 1}, {"flush_into_infill", 0}});
    const Trace purged    = slice_three_boxes({{"enable_prime_tower", 1}, {"flush_into_infill", 1}});
    auto        per_layer = [](const Trace &trace) {
        std::map<std::pair<int, int>, double> length; // by height and box: purging changes the filament
        for (const auto &[key, layer] : trace)
            for (const auto &[box, l] : layer.length)
                length[{key.first, box}] += l;
        return length;
    };
    const auto expected_length = per_layer(expected), purged_length = per_layer(purged);
    REQUIRE(expected_length.size() == purged_length.size());
    for (const auto &[key, length] : expected_length) {
        CAPTURE(key.first, key.second);
        CHECK(purged_length.at(key) == Approx(length).epsilon(0.01));
    }
    // Otherwise nothing was purged into the infill and the comparison above proves nothing.
    CHECK(std::any_of(purged.begin(), purged.end(), [&](const auto &kvp) {
        auto it = expected.find(kvp.first);
        return it == expected.end() || it->second.visits != kvp.second.visits;
    }));
}
