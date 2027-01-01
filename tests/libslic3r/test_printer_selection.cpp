#include <catch2/catch.hpp>
#include "libslic3r/PresetBundle.hpp"

using namespace Slic3r;

TEST_CASE("Project printers do not change the installed printer selection", "[PresetBundle]")
{
    AppConfig config;
    VendorProfile vendor;
    vendor.id = "BBL";
    PresetBundle bundle;
    bundle.filament_presets = {"PLA"};
    auto &printers = bundle.printers;
    auto machine = printers.default_preset().config;
    machine.opt_string("printer_model") = "H2C";
    machine.opt_string("printer_variant") = "0.4";
    printers.load_preset("", "Factory", machine, false);
    printers.load_preset("", "Custom A", machine, false).is_visible = true;
    printers.load_preset("", "Custom B", machine, true).is_visible = true;
    auto &factory = *printers.find_preset("Factory", false);
    factory.is_system = true;
    factory.vendor = &vendor;
    factory.is_visible = false;
    bundle.export_selections(config);
    REQUIRE(config.get("presets", PRESET_PRINTER_NAME) == "Custom B");

    SECTION("A hidden factory preset is available only for the open project")
    {
        printers.load_external_preset("example.3mf", "example.3mf", "Factory", machine, {});
        REQUIRE(printers.get_selected_preset_name() == "Factory");
        bundle.export_selections(config);
        CHECK_FALSE(config.get_variant("BBL", "H2C", "0.4"));
        CHECK(config.get("presets", PRESET_PRINTER_NAME) == "Custom B");
        REQUIRE(bundle.reset_project_embedded_presets(config));
        CHECK(printers.get_selected_preset_name() == "Custom B");
        CHECK_FALSE(printers.find_preset("Factory", false)->is_visible);
    }

    SECTION("Switching back to a saved preset still clears the temporary entry")
    {
        printers.select_preset_by_name("Factory", true, true);
        printers.select_preset_by_name("Custom A", true);
        bundle.export_selections(config);
        REQUIRE(bundle.reset_project_embedded_presets(config));
        CHECK(printers.get_selected_preset_name() == "Custom A");
        CHECK_FALSE(printers.find_preset("Factory", false)->is_visible);
    }

    SECTION("An embedded printer cannot replace the last saved printer")
    {
        printers.load_preset("example.3mf", "Embedded", machine, true).is_project_embedded = true;
        bundle.export_selections(config);
        REQUIRE(bundle.reset_project_embedded_presets(config));
        CHECK(printers.find_preset("Embedded", false) == nullptr);
        CHECK(printers.get_selected_preset_name() == "Custom B");
    }

    SECTION("An explicitly installed factory preset remains available")
    {
        config.set_variant("BBL", "H2C", "0.4", true);
        printers.select_preset_by_name("Factory", true, true);
        bundle.export_selections(config);
        bundle.reset_project_embedded_presets(config);
        CHECK(config.get("presets", PRESET_PRINTER_NAME) == "Factory");
        CHECK(printers.get_selected_preset_name() == "Factory");
        CHECK(printers.find_preset("Factory", false)->is_visible);
    }
}
