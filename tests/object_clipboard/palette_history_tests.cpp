#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioClipboardPalette.hpp"

using namespace Slic3r;
using GUI::ClipboardPaletteChange;

namespace {
void set_original_palette(PresetBundle& bundle)
{
    bundle.filament_presets = {bundle.filaments.default_preset().name};
    bundle.insert_project_filament_slots(1, 1);
    bundle.project_config.option<ConfigOptionBools>("filament_is_mixed")->values = {false, true};
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#111111", "#222222"};
}

std::vector<std::string> saved_project_filaments(PresetBundle& bundle)
{
    std::vector<std::string> names;
    for (Preset* preset : bundle.filaments.get_project_embedded_presets()) {
        names.push_back(preset->name);
        delete preset;
    }
    return names;
}
}

TEST_CASE("Clipboard history remaps layer tool changes across plates and preserves other slider edits", "[object_clipboard][undo]")
{
    PresetBundle live;
    set_original_palette(live);
    PresetBundle staged(live);
    staged.insert_project_filament_slots(1, 1);
    ClipboardPaletteChange paste(live, staged);
    DynamicPrintConfig cache;
    Model model;
    auto& plates = model.plates_custom_gcodes;
    plates[0].gcodes = {{1., CustomGCode::ToolChange, 2, {}, {}}};
    plates[2].gcodes = {{2., CustomGCode::ToolChange, 2, {}, {}}};
    paste.apply(live, cache, true);
    GUI::StudioObjectClipboard::shift_existing_mixed_filament_ids(model, 1, 2, 1);
    REQUIRE(plates[0].gcodes.front().extruder == 3);
    plates[2].gcodes.push_back({3., CustomGCode::ToolChange, 2, {}, {}});
    plates[2].gcodes.push_back({4., CustomGCode::Custom, 3, {}, "M117 test"});
    const auto before_undo = plates;
    paste.replay(live, cache, plates, false);
    CHECK(plates[0].gcodes.front().extruder == 2);
    REQUIRE(plates[2].gcodes.size() == 2);
    CHECK(plates[2].gcodes.front().extruder == 2);
    CHECK(plates[2].gcodes.back() == before_undo.at(2).gcodes.back());
    paste.replay(live, cache, plates, true);
    CHECK(plates == before_undo);
}

TEST_CASE("Clipboard redo preserves edited slots and remaps every live extruder purge plane", "[object_clipboard][undo]")
{
    PresetBundle live;
    set_original_palette(live);
    PresetBundle staged(live);
    staged.insert_project_filament_slots(1, 1);
    ClipboardPaletteChange paste(live, staged);
    DynamicPrintConfig cache;
    std::map<int, CustomGCode::Info> plates;
    paste.apply(live, cache, true);
    live.printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("nozzle_diameter")->values = {0.4, 0.4};
    const std::vector<double> edited_matrix = {0, 11, 12, 13, 0, 15, 16, 17, 0, 0, 21, 22, 23, 0, 25, 26, 27, 0};
    live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = edited_matrix;
    live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values = {1, 2, 3, 4, 5, 6};
    live.project_config.option<ConfigOptionStrings>("filament_colour")->values[1] = "#ABCDEF";
    live.ams_multi_color_filment[1] = {"#ABCDEF", "#FEDCBA"};
    paste.replay(live, cache, plates, false);
    auto* matrix = live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix");
    REQUIRE(matrix->values == std::vector<double>{0, 12, 16, 0, 0, 22, 26, 0});
    matrix->values[5] = 222;
    paste.replay(live, cache, plates, true);
    auto expected = edited_matrix;
    expected[11] = 222;
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values == expected);
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values == std::vector<double>{1, 2, 3, 4, 5, 6});
    CHECK(live.project_config.opt_string("filament_colour", 1u) == "#ABCDEF");
    CHECK(live.ams_multi_color_filment[1] == std::vector<std::string>{"#ABCDEF", "#FEDCBA"});
    live.printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("nozzle_diameter")->values = {0.4};
    paste.replay(live, cache, plates, false);
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values == std::vector<double>{0, 12, 16, 0});
}

TEST_CASE("Clipboard history owns its newly embedded filament while the paste uses it", "[object_clipboard][undo]")
{
    PresetBundle live;
    set_original_palette(live);
    PresetBundle staged(live);
    staged.insert_project_filament_slots(1, 1);
    const std::string name = "Custom material (Clipboard)";
    auto config = staged.filaments.default_preset().config;
    config.opt_string("inherits", true) = staged.filaments.default_preset().name;
    auto& preset = staged.filaments.load_preset({}, name, std::move(config), false);
    preset.is_project_embedded = true;
    preset.name_from_3mf = name;
    staged.filament_presets[1] = name;
    DynamicPrintConfig cache;
    std::map<int, CustomGCode::Info> plates;
    ClipboardPaletteChange paste(live, staged);
    paste.apply(live, cache, true);
    REQUIRE(saved_project_filaments(live) == std::vector<std::string>{name});
    SECTION("Rollback and abandoned redo leave the saved project clean") {
        paste.apply(live, cache, false);
        CHECK(saved_project_filaments(live).empty());
        CHECK(live.filaments.find_preset(name) == nullptr);
    }
    SECTION("Redo restores the material definition after undo") {
        live.filaments.select_preset_by_name(name, true);
        paste.replay(live, cache, plates, false);
        CHECK(live.filaments.get_selected_preset_name() == live.filament_presets.front());
        REQUIRE(saved_project_filaments(live).empty());
        paste.replay(live, cache, plates, true);
        CHECK(live.filament_presets[1] == name);
        CHECK(saved_project_filaments(live) == std::vector<std::string>{name});
    }
    SECTION("An existing slot using the material keeps it in the project") {
        live.filament_presets[0] = name;
        paste.replay(live, cache, plates, false);
        CHECK(live.filament_presets.front() == name);
        CHECK(saved_project_filaments(live) == std::vector<std::string>{name});
    }
}
