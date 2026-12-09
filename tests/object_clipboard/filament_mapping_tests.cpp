#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioObjectClipboard.hpp"

using namespace Slic3r;
namespace Clipboard = Slic3r::GUI::StudioObjectClipboard;

TEST_CASE("Clipboard filament assignments follow colors when slots are reordered", "[object_clipboard]")
{
    PresetBundle bundle;
    const Preset& preset = bundle.filaments.default_preset();
    bundle.filament_presets = {preset.name, preset.name};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000", "#0000FF"});

    Model model;
    ModelObject* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    ModelVolume* volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    volume->config.set_key_value("extruder", new ConfigOptionInt(2));
    volume->mmu_segmentation_facets.set_triangle_from_string(0, "8"); // Filament 2.
    auto& range = object->layer_config_ranges[{0., 1.}];
    range.set_key_value("wall_filament", new ConfigOptionInt(1));
    object->add_instance();

    const auto palette = Clipboard::describe_used_filaments(model, bundle);
    REQUIRE(palette.size() == 2);
    REQUIRE_FALSE(palette[0].material.empty());
    REQUIRE_FALSE(palette[1].material.empty());
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#0000FF", "#FF0000"});
    REQUIRE_NOTHROW(Clipboard::remap_filaments(model, palette, bundle));
    CHECK(object->config.extruder() == 2);
    CHECK(volume->config.extruder() == 1);
    CHECK(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType::Extruder1));
    CHECK_FALSE(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType::Extruder2));
    CHECK(range.opt_int("wall_filament") == 2);
    CHECK(bundle.project_config.opt_string("filament_colour", 0u) == "#0000FF");
}

TEST_CASE("Clipboard maps a gradient only to the same ordered color ramp", "[object_clipboard]")
{
    PresetBundle bundle;
    const std::string preset_name = bundle.filaments.default_preset().name;
    bundle.filament_presets = {preset_name};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000"});
    bundle.project_config.set_key_value("filament_multi_colour", new ConfigOptionStrings{"#FF0000 #00FF00 #0000FF"});
    bundle.project_config.set_key_value("filament_colour_type", new ConfigOptionStrings{"0"});

    Model source;
    auto* object = source.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();

    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(source, Clipboard::describe_used_filaments(source, bundle), bytes, error));
    Model decoded;
    std::vector<Clipboard::Filament> palette;
    REQUIRE(Clipboard::decode(bytes, decoded, palette, error));
    REQUIRE(palette.size() == 1);
    REQUIRE(palette.front().color_details);
    CHECK(palette.front().color_details->is_gradient);
    CHECK(palette.front().color_details->colors == std::vector<std::string>{"#FF0000", "#00FF00", "#0000FF"});

    bundle.filament_presets.assign(4, preset_name);
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000", "#FF0000", "#FF0000", "#FF0000"});
    bundle.project_config.set_key_value("filament_multi_colour", new ConfigOptionStrings{
        "#FF0000", "#FF0000 #00FF00 #0000FF", "#FF0000 #0000FF #00FF00", "#ff0000 #00ff00 #0000ff"});
    bundle.project_config.set_key_value("filament_colour_type", new ConfigOptionStrings{"2", "1", "0", "0"});
    REQUIRE_NOTHROW(Clipboard::remap_filaments(decoded, palette, bundle));
    CHECK(decoded.objects.front()->config.extruder() == 4);
}

TEST_CASE("Clipboard appends and reuses an exact custom material without a printer connection", "[object_clipboard]")
{
    PresetBundle bundle;
    const std::string original_preset = bundle.filaments.default_preset().name;
    bundle.filament_presets = {original_preset};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000"});
    bundle.project_config.set_key_value("filament_diameter_map", new ConfigOptionStrings{"0.6"});

    const auto make_object = [](Model &model) {
        auto *object = model.add_object();
        object->config.set_key_value("extruder", new ConfigOptionInt(1));
        object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
        object->add_instance();
        return object;
    };
    Model imported;
    ModelObject *object = make_object(imported);
    Clipboard::Filament petg{1, "PETG", "#FF0000"};
    petg.preset_name = "Custom PETG";
    petg.preset_parameters = {{"nozzle_temperature", 245}, {"hot_plate_temp", 75}, {"filament_flow_ratio", 0.96}};

    REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, {petg}, bundle));
    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(bundle.filament_presets.front() == original_preset);
    CHECK(bundle.project_config.opt_string("filament_diameter_map", 0u) == "0.6");
    CHECK(object->config.extruder() == 2);
    const Preset *added = bundle.filaments.find_preset(bundle.filament_presets.back(), false);
    REQUIRE(added != nullptr);
    CHECK(added->is_project_embedded);
    CHECK(added->config.opt_string("filament_type", 0u) == "PETG");
    CHECK(added->config.option<ConfigOptionIntsNullable>("nozzle_temperature")->values.front() == 245);

    Model second_paste;
    ModelObject *second = make_object(second_paste);
    REQUIRE_NOTHROW(Clipboard::remap_filaments(second_paste, {petg}, bundle));
    CHECK(second->config.extruder() == 2);
    CHECK(bundle.filament_presets.size() == 2);
}

TEST_CASE("Clipboard inserts physical slots ahead of existing mixes and remaps mix dependencies", "[object_clipboard]")
{
    PresetBundle source_bundle;
    const auto default_name = source_bundle.filaments.default_preset().name;
    source_bundle.filament_presets = {default_name};
    source_bundle.insert_project_filament_slots(1, 2);
    source_bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000", "#0000FF", "#800080"});
    source_bundle.project_config.set_key_value("filament_multi_colour", new ConfigOptionStrings{"#FF0000", "#0000FF", "#800080"});
    source_bundle.project_config.set_key_value("filament_is_mixed", new ConfigOptionBools{false, false, true});
    source_bundle.project_config.set_key_value("filament_mixed_components", new ConfigOptionStrings{"", "", "1,2"});
    source_bundle.project_config.set_key_value("filament_mixed_sublayer_ratios", new ConfigOptionStrings{"", "", "0.6,0.4"});

    PresetBundle destination(source_bundle);
    destination.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000", "#00FF00", "#808000"});
    destination.project_config.set_key_value("filament_multi_colour", new ConfigOptionStrings{"#FF0000", "#00FF00", "#808000"});
    destination.project_config.set_key_value("filament_map", new ConfigOptionInts{1, 1, 2});
    auto *flush_matrix = destination.project_config.option<ConfigOptionFloats>("flush_volumes_matrix");
    REQUIRE(flush_matrix->values.size() >= 9);
    flush_matrix->values[2] = 123.;

    Model imported;
    auto *object = imported.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(3));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();
    const auto palette = Clipboard::describe_used_filaments(imported, source_bundle);
    REQUIRE(palette.size() == 3);
    REQUIRE(palette.back().mixed);

    REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, palette, destination));
    CHECK(destination.physical_filament_count() == 3);
    REQUIRE(destination.filament_presets.size() == 5);
    CHECK(destination.project_config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{1, 1, 1, 2, 1});
    CHECK(flush_matrix->values[3] == 123.);
    CHECK(destination.project_config.opt_string("filament_mixed_components", 3u) == "1,2");
    CHECK(destination.project_config.opt_string("filament_mixed_components", 4u) == "1,3");
    CHECK(destination.project_config.opt_string("filament_mixed_sublayer_ratios", 4u) == "0.6,0.4");
    CHECK(object->config.extruder() == 5);
}

TEST_CASE("Clipboard rejects capacity overflow before changing assignments", "[object_clipboard]")
{
    PresetBundle bundle;
    bundle.filament_presets.assign(MAX_PHYSICAL_FILAMENT_COUNT, bundle.filaments.default_preset().name);
    const std::string material = bundle.filaments.default_preset().config.opt_string("filament_type", 0u);
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values.assign(MAX_PHYSICAL_FILAMENT_COUNT, "#00FF00");
    Model imported;
    auto *object = imported.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();

    CHECK_THROWS(Clipboard::remap_filaments(imported, {Clipboard::Filament{1, material, "#FF0000"}}, bundle));
    CHECK(bundle.filament_presets.size() == MAX_PHYSICAL_FILAMENT_COUNT);
    CHECK(object->config.extruder() == 1);
}
