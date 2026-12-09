#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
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

TEST_CASE("Clipboard preserves distinct portable settings on same-color filaments", "[object_clipboard]")
{
    PresetBundle bundle;
    const std::string existing_name = "Custom PLA";
    DynamicPrintConfig existing = bundle.filaments.default_preset().config;
    existing.option<ConfigOptionIntsNullable>("nozzle_temperature")->values = {205};
    const std::string material = existing.opt_string("filament_type", 0u);
    bundle.filaments.load_preset({}, existing_name, existing, false);
    bundle.filament_presets = {existing_name};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000"});

    Clipboard::Filament hot{1, material, "#FF0000"}, hotter{2, material, "#FF0000"};
    hot.preset_name = existing_name;
    hotter.preset_name = "Custom PLA hotter";
    hot.preset_parameters = {{"nozzle_temperature", 220}};
    hotter.preset_parameters = {{"nozzle_temperature", 235}};

    for (int paste = 0; paste < 2; ++paste) {
        Model imported;
        auto *object = imported.add_object();
        object->config.set_key_value("extruder", new ConfigOptionInt(1));
        auto *volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
        volume->config.set_key_value("extruder", new ConfigOptionInt(2));
        object->add_instance();

        REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, {hot, hotter}, bundle));
        REQUIRE(bundle.filament_presets.size() == 3);
        CHECK(object->config.extruder() == 2);
        CHECK(volume->config.extruder() == 3);
    }
    CHECK(bundle.filament_presets.front() == existing_name);
    const std::vector<int> temperatures{205, 220, 235};
    for (size_t index = 0; index < temperatures.size(); ++index) {
        const Preset *preset = bundle.filaments.find_preset(bundle.filament_presets[index], false);
        REQUIRE(preset != nullptr);
        CHECK(preset->config.option<ConfigOptionIntsNullable>("nozzle_temperature")->values.front() == temperatures[index]);
    }
}

TEST_CASE("Clipboard initializes a new filament from the mounted nozzle rack", "[object_clipboard]")
{
    set_resources_dir(CLIPBOARD_TEST_RESOURCES_DIR);
    PresetBundle bundle;
    DynamicPrintConfig printer = bundle.printers.default_preset().config;
    printer.opt_string("printer_model", true) = "Clipboard Rack";
    printer.opt_string("printer_variant", true) = "0.4";
    printer.option<ConfigOptionFloatsNullable>("nozzle_diameter", true)->values = {0.4};
    printer.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {3};
    bundle.printers.load_preset({}, "Clipboard Rack 0.4", std::move(printer), true);
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.sync_machine("Clipboard Rack", {{NozzleSlot{},
        {"0.4", nvtHighFlow, NozzleSlotStatus::Normal}, NozzleSlot{}}});
    REQUIRE(bundle.nozzle_inventory.count(0, nvtStandard) == 0);
    REQUIRE(bundle.nozzle_inventory.count(0, nvtHighFlow) == 1);

    const Preset &preset = bundle.filaments.default_preset();
    bundle.filament_presets = {preset.name};
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000"};
    bundle.project_config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtHighFlow};
    bundle.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values = {1};

    Clipboard::Filament copied{1, preset.config.opt_string("filament_type", 0u), "#0000FF"};
    Model imported;
    auto *object = imported.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();

    REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, {copied}, bundle));
    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(object->config.extruder() == 2);
    CHECK(bundle.project_config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{1, 1});
    CHECK(bundle.project_config.option<ConfigOptionInts>("filament_volume_map")->values == std::vector<int>{nvtHighFlow, nvtHighFlow});
    CHECK(bundle.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values == std::vector<int>{1, 1});
}

TEST_CASE("Clipboard keeps same-color profiles with different nozzle-variant values separate", "[object_clipboard]")
{
    const std::string standard = get_extruder_variant_string(etDirectDrive, nvtStandard);
    const std::string high_flow = get_extruder_variant_string(etDirectDrive, nvtHighFlow);
    const auto add_preset = [](PresetBundle &bundle, const std::string &name, const std::vector<std::string> &variants,
                               const std::vector<int> &temperatures, const std::vector<double> &flow_ratios) {
        DynamicPrintConfig config = bundle.filaments.default_preset().config;
        config.option<ConfigOptionStrings>("filament_extruder_variant")->values = variants;
        config.option<ConfigOptionIntsNullable>("nozzle_temperature")->values = temperatures;
        config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->values = flow_ratios;
        bundle.filaments.load_preset({}, name, std::move(config), false);
    };

    PresetBundle source;
    add_preset(source, "Source first", {standard, high_flow}, {220, 235}, {1., .96});
    add_preset(source, "Source second", {high_flow, standard}, {245, 220}, {1.03, 1.});
    source.filament_presets = {"Source first", "Source second"};
    source.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#FF0000"};

    Model original;
    auto *object = original.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    auto *volume = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    volume->config.set_key_value("extruder", new ConfigOptionInt(2));
    object->add_instance();

    const auto copied = Clipboard::describe_used_filaments(original, source);
    REQUIRE(copied.size() == 2);
    CHECK(copied[0].variant_parameters.at(standard).at("nozzle_temperature") == 220);
    CHECK(copied[1].variant_parameters.at(standard).at("nozzle_temperature") == 220);
    CHECK(copied[0].variant_parameters.at(high_flow).at("filament_flow_ratio") == .96);
    CHECK(copied[1].variant_parameters.at(high_flow).at("filament_flow_ratio") == 1.03);

    PresetBundle destination;
    add_preset(destination, "Local first", {high_flow, standard}, {225, 220}, {1., 1.});
    destination.filament_presets = {"Local first"};
    destination.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000"};
    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(original, copied, bytes, error));
    for (int paste = 0; paste < 2; ++paste) {
        Model imported;
        std::vector<Clipboard::Filament> decoded;
        REQUIRE(Clipboard::decode(bytes, imported, decoded, error));
        REQUIRE(decoded.size() == 2);
        CHECK(decoded[0].variant_parameters == copied[0].variant_parameters);
        CHECK(decoded[1].variant_parameters == copied[1].variant_parameters);
        REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, decoded, destination));
        REQUIRE(destination.filament_presets.size() == 3);
        CHECK(imported.objects.front()->config.extruder() == 2);
        CHECK(imported.objects.front()->volumes.front()->config.extruder() == 3);
    }
    const Preset *added = destination.filaments.find_preset(destination.filament_presets.back(), false);
    REQUIRE(added != nullptr);
    CHECK(added->is_project_embedded);
    CHECK(added->config.option<ConfigOptionStrings>("filament_extruder_variant")->values ==
          std::vector<std::string>{high_flow, standard});
    CHECK(added->config.option<ConfigOptionIntsNullable>("nozzle_temperature")->values == std::vector<int>{245, 220});
    CHECK(added->config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->values == std::vector<double>{1.03, 1.});
    CHECK(added->config.option<ConfigOptionFloats>("filament_density")->values == std::vector<double>{0.});
}

TEST_CASE("Clipboard accepts legacy scalar preset settings", "[object_clipboard]")
{
    Model original;
    auto *object = original.add_object();
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();
    Clipboard::Filament legacy{1, "PLA", "#FF0000"};
    legacy.preset_parameters = {{"nozzle_temperature", 230}};

    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(original, {legacy}, bytes, error));
    Model imported;
    std::vector<Clipboard::Filament> decoded;
    REQUIRE(Clipboard::decode(bytes, imported, decoded, error));
    REQUIRE(decoded.size() == 1);
    CHECK(decoded.front().preset_parameters == legacy.preset_parameters);
    CHECK(decoded.front().variant_parameters.empty());
}

TEST_CASE("Clipboard only reuses destination-compatible filament slots and presets", "[object_clipboard]")
{
    PresetBundle bundle;
    const std::string printer_name = "Destination printer";
    const DynamicPrintConfig printer = bundle.printers.default_preset().config;
    bundle.printers.load_preset({}, printer_name, printer, true);

    DynamicPrintConfig filament = bundle.filaments.default_preset().config;
    const std::string material = filament.opt_string("filament_type", 0u);
    const std::string incompatible_name = "Generic " + material + " for another printer";
    filament.option<ConfigOptionStrings>("compatible_printers", true)->values = {"Source printer"};
    filament.option<ConfigOptionIntsNullable>("nozzle_temperature")->values = {245};
    bundle.filaments.load_preset({}, incompatible_name, filament, false);
    bundle.filament_presets = {incompatible_name};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings{"#FF0000"});

    const std::string compatible_name = "Local " + material;
    filament.option<ConfigOptionStrings>("compatible_printers")->values = {printer_name};
    filament.option<ConfigOptionIntsNullable>("nozzle_temperature")->values = {215};
    bundle.filaments.load_preset({}, compatible_name, filament, false);

    Clipboard::Filament copied{1, material, "#FF0000"};
    copied.preset_name = incompatible_name;
    copied.preset_parameters = {{"nozzle_temperature", 245}};

    Model imported;
    auto *object = imported.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();

    REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, {copied}, bundle));
    REQUIRE(bundle.filament_presets.size() == 2);
    CHECK(bundle.filament_presets.front() == incompatible_name);
    CHECK(object->config.extruder() == 2);
    const Preset *added = bundle.filaments.find_preset(bundle.filament_presets.back(), false);
    REQUIRE(added != nullptr);
    CHECK(added->is_project_embedded);
    CHECK(added->inherits() == compatible_name);
    CHECK(added->config.option<ConfigOptionIntsNullable>("nozzle_temperature")->values.front() == 245);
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

TEST_CASE("Clipboard maps mixed components to a common installed nozzle diameter", "[object_clipboard]")
{
    set_resources_dir(CLIPBOARD_TEST_RESOURCES_DIR);
    PresetBundle bundle;
    const std::string printer_model = "Bambu Lab H2D";
    DynamicPrintConfig printer = bundle.printers.default_preset().config;
    printer.opt_string("printer_model", true) = printer_model;
    printer.opt_string("printer_variant", true) = "0.4";
    printer.option<ConfigOptionFloatsNullable>("nozzle_diameter", true)->values = {0.4, 0.6};
    printer.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {1, 1};
    bundle.printers.load_preset({}, printer_model, std::move(printer), true);
    bundle.project_config.option<ConfigOptionBool>("multi_nozzle_diameter_mode", true)->value = true;
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.sync_machine(printer_model, {{{"0.4", nvtStandard, NozzleSlotStatus::Normal}},
                                                        {{"0.6", nvtHighFlow, NozzleSlotStatus::Normal}}});
    REQUIRE(supports_multi_nozzle_diameter_mode(bundle.printers.get_edited_preset().config));

    const Preset &preset = bundle.filaments.default_preset();
    const std::string material = preset.config.opt_string("filament_type", 0u);
    const bool compatible_blue_slot = GENERATE(false, true);
    const size_t original_count = compatible_blue_slot ? 3 : 2;
    bundle.filament_presets.assign(original_count, preset.name);
    auto &colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values;
    auto &diameters = bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map")->values;
    auto &flows = bundle.project_config.option<ConfigOptionInts>("filament_volume_map")->values;
    colors = {"#FF0000", "#0000FF"};
    diameters = {"0.4", "0.6"};
    flows = {nvtStandard, nvtHighFlow};
    if (compatible_blue_slot) {
        colors.push_back("#0000FF");
        diameters.push_back("0.4");
        flows.push_back(nvtStandard);
    }
    bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values = {1., 1.};
    bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values.resize(original_count * original_count * 2);

    Clipboard::Filament red{1, material, "#FF0000"}, blue{2, material, "#0000FF"}, mixed{3, material, "#800080", true};
    red.preset_name = blue.preset_name = preset.name;
    mixed.mixed = Clipboard::MixedFilament{{1, 2}, "0.5,0.5"};
    Model imported;
    auto *object = imported.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(3));
    object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    object->add_instance();

    REQUIRE_NOTHROW(Clipboard::remap_filaments(imported, {red, blue, mixed}, bundle));
    REQUIRE(bundle.filament_presets.size() == 4);
    CHECK(object->config.extruder() == 4);
    CHECK(diameters == std::vector<std::string>{"0.4", "0.6", "0.4", "0.4"});
    CHECK(flows == std::vector<int>{nvtStandard, nvtHighFlow, nvtStandard, nvtStandard});
    CHECK(bundle.project_config.opt_string("filament_mixed_components", 3u) == "1,3");
    CHECK(colors[2] == "#0000FF");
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
