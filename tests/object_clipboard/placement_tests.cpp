#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"

#include <algorithm>

using namespace Slic3r;

TEST_CASE("Appending a clipboard object observes sequential print height limits", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"print_sequence", "by object"},
        {"extruder_clearance_height_to_lid", 80},
        {"printable_height", 250}
    });
    Model model;
    auto* tall = model.add_object("Tall", "", TriangleMesh(its_make_cube(10, 10, 100)));
    tall->add_instance()->set_offset(Vec3d(20, 20, 0));
    tall->ensure_on_bed();

    Print print;
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());

    auto* short_object = model.add_object("Short", "", TriangleMesh(its_make_cube(10, 10, 5)));
    short_object->add_instance()->set_offset(Vec3d(160, 160, 0));
    short_object->ensure_on_bed();
    print.apply(model, config);
    CHECK(Print::sequential_print_clearance_valid(print).object != nullptr);
    CHECK_FALSE(print.validate().string.empty());
}

TEST_CASE("Spiral vase paste validation detects multiple regions with the same filament", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("spiral_mode", new ConfigOptionBool(true));
    Model model;
    auto* object = model.add_object("Modified vase", "", TriangleMesh(its_make_cube(20, 20, 10)));
    object->add_instance();
    auto* modifier = object->add_volume(TriangleMesh(its_make_cube(10, 10, 10)), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set_key_value("outer_wall_speed", new ConfigOptionFloats({20}));
    object->ensure_on_bed();

    Print print;
    print.apply(model, config);
    REQUIRE(print.objects().size() == 1);
    CHECK(print.objects().front()->all_regions().size() > 1);
    const auto error = print.validate_spiral_vase_mode();
    CHECK_FALSE(error.string.empty());
    CHECK(error.opt_key == "spiral_mode");
}

TEST_CASE("Sliced clipboard nozzle footprints follow the configured filament regions", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(2);
    config.set_key_value("filament_colour", new ConfigOptionStrings({"#E8DBB7", "#FF0000"}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PLA", "PLA"}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75}));
    config.set_key_value("filament_map", new ConfigOptionInts({1, 1}));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
    Model model;
    auto* object = model.add_object("Two filament regions", "", TriangleMesh(its_make_cube(20, 10, 2)));
    object->add_instance()->set_offset(Vec3d(40, 20, 0));
    auto* modifier = object->add_volume(TriangleMesh(its_make_cube(12, 12, 4)), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->set_offset(Vec3d(15, 5, 1));
    for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament"})
        modifier->config.set_key_value(key, new ConfigOptionInt(2));
    object->ensure_on_bed();

    Print print;
    print.set_status_silent();
    print.apply(model, config);
    REQUIRE(print.config().filament_diameter.size() == 2);
    REQUIRE(print.objects().size() == 1);
    REQUIRE(print.objects().front()->all_regions().size() > 1);
    auto footprints = print.filament_footprints();
    const auto first = std::find_if(footprints.begin(), footprints.end(), [](const auto& footprint) { return footprint.filament == 1; });
    const auto second = std::find_if(footprints.begin(), footprints.end(), [](const auto& footprint) { return footprint.filament == 2; });
    REQUIRE(first != footprints.end());
    REQUIRE(second != footprints.end());
    CHECK(first->hull.bounding_box().min.x() < second->hull.bounding_box().min.x());
    CHECK(first->hull.bounding_box().max.x() < second->hull.bounding_box().max.x());
}
