#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "slic3r/GUI/PartPlate.hpp"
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


TEST_CASE("Clipboard undo preserves independent physical slots and mixed references through redo", "[object_clipboard][undo]")
{
    PresetBundle live;
    set_original_palette(live); // A, mix
    PresetBundle staged(live);
    staged.insert_project_filament_slots(1, 1); // A, B, mix
    staged.project_config.option<ConfigOptionStrings>("filament_colour")->values[1] = "#BBBBBB";
    ClipboardPaletteChange paste(live, staged);
    DynamicPrintConfig cache;
    Model model;
    paste.apply(live, cache, true);

    // The sidebar appends via set_num_filaments and moves new physical slots ahead of the mixed tail.
    live.set_num_filaments(4, "#CCCCCC");
    live.move_appended_filament_slots(2, 3); // A, B, C, mix
    live.project_config.option<ConfigOptionStrings>("filament_mixed_components")->values[3] = "2,3";
    live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values = {1, 2, 3, 4, 5, 6, 7, 8};
    const std::vector<double> purge = {0, 12, 13, 14, 21, 0, 23, 24, 31, 32, 0, 34, 41, 42, 43, 0};
    live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values = purge;
    auto& process = live.prints.get_edited_preset().config;
    process.set_key_value("support_filament", new ConfigOptionInt(3));
    process.set_key_value("wall_filament", new ConfigOptionInt(2));
    model.plates_custom_gcodes[0].gcodes = {{1., CustomGCode::ToolChange, 2, {}, {}},
                                           {2., CustomGCode::ToolChange, 3, {}, {}},
                                           {3., CustomGCode::ToolChange, 4, {}, {}}};
    const auto ids = live.filament_slot_ids();
    const auto events = model.plates_custom_gcodes;

    paste.replay(live, cache, model.plates_custom_gcodes, false);
    CHECK(live.filament_slot_ids() == std::vector<size_t>{ids[0], ids[2], ids[3]});
    CHECK(live.project_config.option<ConfigOptionStrings>("filament_colour")->values ==
          std::vector<std::string>{"#111111", "#CCCCCC", "#222222"});
    CHECK(live.project_config.opt_string("filament_mixed_components", 2u) == "0,2");
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values == std::vector<double>{1, 2, 5, 6, 7, 8});
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values ==
          std::vector<double>{0, 13, 14, 31, 0, 34, 41, 43, 0});
    REQUIRE(model.plates_custom_gcodes[0].gcodes.size() == 2);
    CHECK(model.plates_custom_gcodes[0].gcodes[0].extruder == 2);
    CHECK(model.plates_custom_gcodes[0].gcodes[1].extruder == 3);
    CHECK(process.opt_int("support_filament") == 2);
    CHECK(cache.opt_int("support_filament") == 2);
    CHECK(process.opt_int("wall_filament") == 0);

    paste.replay(live, cache, model.plates_custom_gcodes, true);
    CHECK(live.filament_slot_ids() == ids);
    CHECK(live.project_config.opt_string("filament_mixed_components", 3u) == "2,3");
    CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values == purge);
    CHECK(model.plates_custom_gcodes == events);
    CHECK(process.opt_int("support_filament") == 3);
    CHECK(process.opt_int("wall_filament") == 2);
}

TEST_CASE("Clipboard history preserves independent deletion and equal-count replacement", "[object_clipboard][undo]")
{
    PresetBundle live;
    live.filament_presets = {live.filaments.default_preset().name};
    live.set_num_filaments(2, "#AAAAAA");
    PresetBundle staged(live);
    staged.insert_project_filament_slots(2, 1);
    ClipboardPaletteChange paste(live, staged);
    DynamicPrintConfig cache;
    Model model;
    paste.apply(live, cache, true);
    const auto pasted = live.filament_slot_ids();

    SECTION("A deleted original slot stays deleted across undo and redo") {
        live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values = {1, 2, 3, 4, 5, 6};
        live.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values = {0, 1, 2};
        live.update_num_filaments(0);
        paste.replay(live, cache, model.plates_custom_gcodes, false);
        CHECK(live.filament_slot_ids() == std::vector<size_t>{pasted[1]});
        CHECK(live.project_config.option<ConfigOptionFloats>("flush_volumes_vector")->values == std::vector<double>{3, 4});
        CHECK(live.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values == std::vector<int>{1});
        paste.replay(live, cache, model.plates_custom_gcodes, true);
        CHECK(live.filament_slot_ids() == std::vector<size_t>{pasted[1], pasted[2]});
    }
    SECTION("A deleted pasted slot replaced by an identical-looking slot stays deleted") {
        live.update_num_filaments(2);
        live.set_num_filaments(3);
        const auto replacement = live.filament_slot_ids();
        REQUIRE(replacement != pasted);
        model.plates_custom_gcodes[0].gcodes = {{1., CustomGCode::ToolChange, 3, {}, {}}};
        const auto events = model.plates_custom_gcodes;
        paste.replay(live, cache, model.plates_custom_gcodes, false);
        CHECK(live.filament_slot_ids() == replacement);
        CHECK(model.plates_custom_gcodes == events);
        paste.replay(live, cache, model.plates_custom_gcodes, true);
        CHECK(live.filament_slot_ids() == replacement);
        CHECK(model.plates_custom_gcodes == events);
    }
    SECTION("Redo keeps an independent addition made while the paste was undone") {
        paste.replay(live, cache, model.plates_custom_gcodes, false);
        live.set_num_filaments(3, "#CCCCCC");
        const auto independent = live.filament_slot_ids().back();
        model.plates_custom_gcodes[0].gcodes = {{2., CustomGCode::ToolChange, 3, {}, {}}};
        paste.replay(live, cache, model.plates_custom_gcodes, true);
        CHECK(live.filament_slot_ids() == std::vector<size_t>{pasted[0], pasted[1], pasted[2], independent});
        CHECK(live.project_config.opt_string("filament_colour", 3u) == "#CCCCCC");
        CHECK(model.plates_custom_gcodes[0].gcodes[0].extruder == 4);
    }
}

TEST_CASE("Clipboard snapshot rebinds restored object, volume and layer assignments to surviving slots", "[object_clipboard][undo]")
{
    Model model;
    auto* object = model.add_object();
    auto* volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->config.set_key_value("extruder", new ConfigOptionInt(3));
    volume->config.set_key_value("extruder", new ConfigOptionInt(2));
    object->layer_config_ranges[{1., 2.}].set_key_value("wall_filament", new ConfigOptionInt(1));
    const auto map = ClipboardPaletteChange::mapping({101, 102, 103}, {103, 104, 101});
    REQUIRE(map == std::vector<int>{3, 0, 1});
    GUI::StudioObjectClipboard::remap_snapshot_filaments(model, map, map, 3);
    CHECK(object->config.opt_int("extruder") == 1);
    CHECK_FALSE(volume->config.has("extruder"));
    CHECK(object->layer_config_ranges.begin()->second.opt_int("wall_filament") == 3);
}

TEST_CASE("Branching after undoing the only palette paste still rebinds older snapshots", "[object_clipboard][undo]")
{
    PresetBundle live;
    live.filament_presets = {live.filaments.default_preset().name};
    live.set_num_filaments(2);
    const auto archived = live.filament_slot_ids();
    PresetBundle staged(live);
    staged.insert_project_filament_slots(2, 1);

    GUI::ClipboardPaletteHistory history;
    CHECK(history.snapshot_mappings(archived, {archived.back()}).slots.empty());
    auto& paste = history.changes.try_emplace(5, live, staged).first->second;
    DynamicPrintConfig cache;
    Model model;
    paste.apply(live, cache, true);
    live.update_num_filaments(0);
    paste.replay(live, cache, model.plates_custom_gcodes, false);
    REQUIRE(live.filament_slot_ids() == std::vector<size_t>{archived.back()});
    history.discard_after(4);
    REQUIRE(history.changes.empty());

    const auto maps = history.snapshot_mappings(archived, live.filament_slot_ids());
    REQUIRE(maps.slots == std::vector<int>{0, 1});
    REQUIRE(maps.assignments == maps.slots);
    auto* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(2));
    GUI::StudioObjectClipboard::remap_snapshot_filaments(model, maps.slots, maps.assignments, 1);
    CHECK(object->config.opt_int("extruder") == 1);
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    plate.set_filament_nozzle_maps({0, 1});
    plate.remap_filament_slots(maps.slots, live.project_config, 1);
    CHECK(plate.get_filament_nozzle_maps() == std::vector<int>{1});
}

TEST_CASE("AMS Direct Override preserves surviving slot identities through clipboard undo", "[object_clipboard][undo][ams]")
{
    PresetBundle live;
    set_original_palette(live);
    live.insert_project_filament_slots(1, 1); // A, B, mix
    const auto archived = live.filament_slot_ids();
    PresetBundle staged(live);
    staged.insert_project_filament_slots(2, 1); // A, B, pasted, mix
    GUI::ClipboardPaletteHistory history;
    auto& paste = history.changes.try_emplace(5, live, staged).first->second;
    DynamicPrintConfig cache;
    Model model;
    auto* object = model.add_object();
    auto* volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->config.set_key_value("extruder", new ConfigOptionInt(2));
    volume->mmu_segmentation_facets.set_triangle_from_string(0, "8"); // Filament 2.
    paste.apply(live, cache, true);
    const auto pasted = live.filament_slot_ids();

    for (int i = 0; i < 3; ++i) {
        auto& tray = live.filament_ams_list[i];
        tray.set_key_value("ams_id", new ConfigOptionStrings{"0"});
        tray.set_key_value("slot_id", new ConfigOptionStrings{std::to_string(i)});
        tray.set_key_value("tray_name", new ConfigOptionStrings{"A" + std::to_string(i + 1)});
        tray.set_key_value("filament_id", new ConfigOptionStrings{"PLA"});
        tray.set_key_value("filament_type", new ConfigOptionStrings{"PLA"});
        tray.set_key_value("filament_colour", new ConfigOptionStrings{"#ABCDEF"});
        tray.set_key_value("filament_multi_colour", new ConfigOptionStrings{"#ABCDEF"});
        tray.set_key_value("filament_colour_type", new ConfigOptionStrings{"1"});
        tray.set_key_value("filament_changed", new ConfigOptionBool(false));
    }
    const auto direct_override = [&] {
        std::vector<std::pair<DynamicPrintConfig*, std::string>> unknowns;
        std::map<int, AMSMapInfo> trays;
        MergeFilamentInfo merges;
        return live.sync_ams_list(unknowns, false, trays, false, merges, false);
    };
    REQUIRE(direct_override() == 4);
    REQUIRE(live.filament_slot_ids() == pasted);
    paste.replay(live, cache, model.plates_custom_gcodes, false);
    REQUIRE(live.filament_slot_ids() == archived);
    auto maps = history.snapshot_mappings(archived, live.filament_slot_ids());
    GUI::StudioObjectClipboard::remap_snapshot_filaments(model, maps.slots, maps.assignments, archived.size());
    CHECK(object->config.extruder() == 2);
    CHECK(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType::Extruder2));
    CHECK(live.project_config.opt_string("filament_colour", 1u) == "#ABCDEF");

    paste.replay(live, cache, model.plates_custom_gcodes, true);
    REQUIRE(live.filament_slot_ids() == pasted);
    const auto last_tray = live.filament_ams_list.at(2);
    live.filament_ams_list.erase(2);
    REQUIRE(direct_override() == 3);
    CHECK(live.filament_slot_ids() == archived);
    live.filament_ams_list.emplace(2, last_tray);
    REQUIRE(direct_override() == 4);
    const auto regrown = live.filament_slot_ids();
    CHECK(regrown[2] != pasted[2]);
    CHECK(ClipboardPaletteChange::mapping(archived, regrown) == std::vector<int>{1, 2, 4});
    paste.replay(live, cache, model.plates_custom_gcodes, false);
    CHECK(live.filament_slot_ids() == regrown);
}

TEST_CASE("Clipboard undo follows filament merge chains for assignments and paint alone", "[object_clipboard][undo]")
{
    PresetBundle live;
    live.filament_presets = {live.filaments.default_preset().name};
    live.set_num_filaments(4);
    const auto archived = live.filament_slot_ids();
    PresetBundle staged(live);
    staged.insert_project_filament_slots(4, 1);
    GUI::ClipboardPaletteHistory history;
    auto& paste = history.changes.try_emplace(5, live, staged).first->second;
    DynamicPrintConfig cache;
    Model model;
    paste.apply(live, cache, true);
    // Merge B into C to its right, then C into A to its left. Delete D without a replacement.
    live.update_num_filaments(1);
    history.record_merge(archived[1], archived[2]);
    CHECK(history.snapshot_mappings(archived, live.filament_slot_ids()).assignments == std::vector<int>{1, 2, 2, 3});
    live.update_num_filaments(1);
    history.record_merge(archived[2], archived[0]);
    live.update_num_filaments(1);
    paste.replay(live, cache, model.plates_custom_gcodes, false);
    REQUIRE(live.filament_slot_ids() == std::vector<size_t>{archived[0]});
    const auto maps = history.snapshot_mappings(archived, live.filament_slot_ids());
    CHECK(maps.slots == std::vector<int>{1, 0, 0, 0});
    CHECK(maps.assignments == std::vector<int>{1, 1, 1, 0});

    auto* object = model.add_object();
    auto* volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->config.set_key_value("extruder", new ConfigOptionInt(3));
    object->config.set_key_value("wall_filament", new ConfigOptionInt(3));
    volume->config.set_key_value("extruder", new ConfigOptionInt(4));
    volume->config.set_key_value("support_filament", new ConfigOptionInt(2));
    auto &range = object->layer_config_ranges[{1., 2.}];
    range.set_key_value("extruder", new ConfigOptionInt(2));
    range.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
    auto &deleted_range = object->layer_config_ranges[{3., 4.}];
    deleted_range.set_key_value("extruder", new ConfigOptionInt(4));
    volume->mmu_segmentation_facets.set_triangle_from_string(0, "8");
    GUI::StudioObjectClipboard::remap_snapshot_filaments(model, maps.slots, maps.assignments, 1);
    CHECK(object->config.extruder() == 1);
    CHECK_FALSE(object->config.has("wall_filament"));
    CHECK_FALSE(volume->config.has("extruder"));
    CHECK_FALSE(volume->config.has("support_filament"));
    CHECK(range.extruder() == 1);
    CHECK_FALSE(range.has("sparse_infill_filament"));
    CHECK(deleted_range.extruder() == 0);
    CHECK(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType::Extruder1));
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    plate.set_filament_nozzle_maps({1, 0, 0, 0});
    plate.set_filament_volume_maps({1, 0, 0, 0});
    plate.remap_filament_slots(maps.slots, live.project_config, 1);
    CHECK(plate.get_filament_nozzle_maps() == std::vector<int>{1});
    CHECK(plate.get_filament_volume_maps() == std::vector<int>{1});

    paste.replay(live, cache, model.plates_custom_gcodes, true);
    live.update_num_filaments(0); // Deleting the final merge target clears its historical references.
    CHECK(history.snapshot_mappings(archived, live.filament_slot_ids()).assignments == std::vector<int>{0, 0, 0, 0});
}

TEST_CASE("Merging the first slot right preserves implicit slot one through clipboard undo", "[object_clipboard][undo]")
{
    PresetBundle live;
    live.filament_presets = {live.filaments.default_preset().name};
    live.set_num_filaments(3);
    const auto archived = live.filament_slot_ids();
    PresetBundle staged(live);
    staged.insert_project_filament_slots(3, 1);
    GUI::ClipboardPaletteHistory history;
    auto& paste = history.changes.try_emplace(5, live, staged).first->second;
    DynamicPrintConfig cache;
    Model model;
    paste.apply(live, cache, true);
    live.update_num_filaments(0);
    history.record_merge(archived[0], archived[2]);
    paste.replay(live, cache, model.plates_custom_gcodes, false);
    const auto maps = history.snapshot_mappings(archived, live.filament_slot_ids());
    REQUIRE(maps.slots == std::vector<int>{0, 1, 2});
    REQUIRE(maps.assignments == std::vector<int>{2, 1, 2});

    auto* object = model.add_object();
    object->config.set_key_value("wall_filament", new ConfigOptionInt(1));
    object->config.set_key_value("support_interface_filament", new ConfigOptionInt(3));
    auto* volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    volume->config.set_key_value("extruder", new ConfigOptionInt(1));
    GUI::StudioObjectClipboard::remap_snapshot_filaments(model, maps.slots, maps.assignments, 2);
    CHECK_FALSE(object->config.has("extruder"));
    CHECK_FALSE(object->config.has("wall_filament"));
    CHECK(object->config.opt_int("support_interface_filament") == 2);
    CHECK(volume->config.extruder() == 2);
}

TEST_CASE("Inserting physical filaments ahead of a mix keeps its process roles and plate settings", "[object_clipboard][undo]")
{
    PresetBundle live;
    set_original_palette(live); // A, mix
    const auto old_ids = live.filament_slot_ids();
    auto& process = live.prints.get_edited_preset().config;
    DynamicPrintConfig cache;
    const std::vector<std::string> roles = {"wall_filament", "solid_infill_filament", "sparse_infill_filament",
                                            "support_filament", "support_interface_filament"};
    for (const auto& key : roles) {
        process.set_key_value(key, new ConfigOptionInt(2));
        cache.set_key_value(key, new ConfigOptionInt(2));
    }
    cache.set_key_value("solid_infill_filament", new ConfigOptionInt(1));
    cache.set_key_value("support_interface_filament", new ConfigOptionInt(0));

    Model model;
    GUI::PartPlate custom(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    GUI::PartPlate inherited(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    custom.set_filament_maps({1, 2});
    custom.set_filament_nozzle_maps({0, 1});
    custom.set_filament_volume_maps({0, 1});
    custom.set_first_layer_print_sequence({2, 1});
    inherited.set_filament_maps({});
    inherited.set_filament_nozzle_maps({});

    live.set_num_filaments(4);
    live.move_appended_filament_slots(1, 2); // A, B, C, mix
    live.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values = {0, 2, 3, 0};
    const auto map = ClipboardPaletteChange::mapping(old_ids, live.filament_slot_ids());
    REQUIRE(map == std::vector<int>{1, 4});
    CHECK(GUI::remap_project_filament_assignments(live, cache, {&custom, &inherited}, map));
    for (const auto& key : roles)
        CHECK(process.opt_int(key) == 4);
    CHECK(cache.opt_int("wall_filament") == 4);
    CHECK(cache.opt_int("sparse_infill_filament") == 4);
    CHECK(cache.opt_int("support_filament") == 4);
    CHECK(cache.opt_int("solid_infill_filament") == 1);
    CHECK(cache.opt_int("support_interface_filament") == 0);
    CHECK(custom.get_filament_maps() == std::vector<int>{1, 1, 1, 2});
    CHECK(custom.get_filament_nozzle_maps() == std::vector<int>{0, 2, 3, 1});
    CHECK(custom.get_filament_volume_maps() == std::vector<int>{0, 0, 0, 1});
    CHECK(custom.get_first_layer_print_sequence() == std::vector<int>{4, 1, 2, 3});
    CHECK(inherited.get_filament_maps().empty());
    CHECK(inherited.get_filament_nozzle_maps().empty());
    CHECK_FALSE(inherited.config()->has("filament_volume_map"));
    CHECK_FALSE(GUI::remap_project_filament_assignments(live, cache, {}, {1, 2, 3, 4}));
}
