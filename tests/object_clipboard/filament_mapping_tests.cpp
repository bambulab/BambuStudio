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
    REQUIRE(Clipboard::remap_filaments(model, palette, bundle, nullptr));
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
    REQUIRE(Clipboard::remap_filaments(decoded, palette, bundle, nullptr));
    CHECK(decoded.objects.front()->config.extruder() == 4);
}
