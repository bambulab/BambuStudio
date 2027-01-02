/**
 * \file filament_prices_tests.cpp
 * \brief The user's own default price per filament, applied over the system profiles' prices
 *
 * Loads the real BBL system profiles from resources/profiles, adds user presets the way Studio
 * loads them, and stores the prices through a real AppConfig file in a temporary data folder.
 */

#include <catch_main.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>

#include <fstream>

using namespace Slic3r;

namespace {

// The real BBL system profiles shipped with the app.
const std::string profiles_dir = std::string(TEST_DATA_DIR) + "/../../resources/profiles";

double cost_of(const PresetBundle &bundle, const std::string &name)
{
    const Preset *preset = bundle.filaments.find_preset(name, false);
    REQUIRE(preset != nullptr);
    return preset->config.option<ConfigOptionFloats>("filament_cost")->values.front();
}

void load_bbl(PresetBundle &bundle)
{
    bundle.load_vendor_configs_from_json(profiles_dir, PresetBundle::BBL_BUNDLE, PresetBundle::LoadSystem,
                                         ForwardCompatibilitySubstitutionRule::EnableSilent);
}

// A user preset as Studio loads one: its parent's settings with its own changes on top.
Preset &add_user_preset(PresetBundle &bundle, const std::string &name, const std::string &parent, std::optional<double> own_price)
{
    DynamicPrintConfig config = bundle.filaments.find_preset(parent, false)->config;
    config.opt_string("inherits", true) = parent;
    if (own_price)
        config.option<ConfigOptionFloats>("filament_cost")->values = {*own_price};
    return bundle.filaments.load_preset(name + ".json", name, std::move(config), false);
}

} // namespace

TEST_CASE("A filament default price replaces the stock price of every variant", "[filament_prices]")
{
    PresetBundle bundle;
    load_bbl(bundle);
    REQUIRE(cost_of(bundle, "Bambu PLA Basic @BBL H2D") == Approx(15.99));
    add_user_preset(bundle, "Refill inherits", "Bambu PLA Basic @BBL H2D", std::nullopt);
    add_user_preset(bundle, "Refill own price", "Bambu PLA Basic @BBL H2D", 12.5);

    REQUIRE(bundle.set_filament_default_price("Bambu PLA Basic", 10.39));

    for (const char *name : {"Bambu PLA Basic @BBL H2D", "Bambu PLA Basic @BBL H2D 0.2 nozzle", "Bambu PLA Basic @BBL X1C",
                             "Bambu PLA Basic @BBL A1"})
        CHECK(cost_of(bundle, name) == Approx(10.39));
    CHECK(cost_of(bundle, "Bambu PLA Matte @BBL H2D") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill inherits") == Approx(10.39));
    CHECK(cost_of(bundle, "Refill own price") == Approx(12.5));
    CHECK(bundle.stock_filament_price("Bambu PLA Basic @BBL H2D") == Approx(15.99));
    CHECK_FALSE(bundle.stock_filament_price("Bambu PLA Matte @BBL H2D"));

    // A second default still remembers the profile's own price, not the first default.
    REQUIRE(bundle.set_filament_default_price("Bambu PLA Basic", 9.5));
    CHECK(cost_of(bundle, "Refill inherits") == Approx(9.5));
    CHECK(bundle.stock_filament_price("Bambu PLA Basic @BBL H2D") == Approx(15.99));

    REQUIRE(bundle.set_filament_default_price("Bambu PLA Basic", std::nullopt));
    CHECK(cost_of(bundle, "Bambu PLA Basic @BBL H2D") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill inherits") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill own price") == Approx(12.5));
    CHECK_FALSE(bundle.stock_filament_price("Bambu PLA Basic @BBL H2D"));
    CHECK_FALSE(bundle.set_filament_default_price("Bambu PLA Basic", std::nullopt));
}

TEST_CASE("Restoring brings back each variant's own stock price", "[filament_prices]")
{
    PresetBundle bundle;
    load_bbl(bundle);
    // This variant prices PLA Lite differently from the product's base profile.
    const double h2d = cost_of(bundle, "Bambu PLA Lite @BBL H2D");
    const double x1c = cost_of(bundle, "Bambu PLA Lite @BBL X1C");
    REQUIRE(h2d != Approx(x1c));

    bundle.set_filament_default_price("Bambu PLA Lite", 11.0);
    CHECK(cost_of(bundle, "Bambu PLA Lite @BBL H2D") == Approx(11.0));
    CHECK(cost_of(bundle, "Bambu PLA Lite @BBL X1C") == Approx(11.0));

    bundle.set_filament_default_price("Bambu PLA Lite", std::nullopt);
    CHECK(cost_of(bundle, "Bambu PLA Lite @BBL H2D") == Approx(h2d));
    CHECK(cost_of(bundle, "Bambu PLA Lite @BBL X1C") == Approx(x1c));
}

TEST_CASE("The selected preset's edited copy follows unless it holds its own price", "[filament_prices]")
{
    PresetBundle bundle;
    load_bbl(bundle);
    REQUIRE(bundle.filaments.select_preset_by_name("Bambu PLA Basic @BBL H2D", true, true));

    bundle.set_filament_default_price("Bambu PLA Basic", 10.39);
    CHECK(bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_cost")->values.front() == Approx(10.39));
    CHECK_FALSE(bundle.filaments.current_is_dirty());

    // Typed into the Price field, then made the default: nothing is left to save.
    bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_cost")->values = {8.0};
    REQUIRE(bundle.filaments.current_is_dirty());
    bundle.set_filament_default_price("Bambu PLA Basic", 8.0);
    CHECK_FALSE(bundle.filaments.current_is_dirty());

    // An edit that differs from the new default stays an edit.
    bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_cost")->values = {7.0};
    bundle.set_filament_default_price("Bambu PLA Basic", 6.0);
    CHECK(bundle.filaments.get_edited_preset().config.option<ConfigOptionFloats>("filament_cost")->values.front() == Approx(7.0));
    CHECK(bundle.filaments.current_is_dirty());
}

TEST_CASE("Stored prices are parsed and written strictly", "[filament_prices]")
{
    CHECK(PresetBundle::parse_filament_price("10.39") == Approx(10.39));
    CHECK(PresetBundle::parse_filament_price("0") == Approx(0.));
    for (const char *bad : {"", "abc", "-1", "10,39", "10.39 kg", "inf", "nan"})
        CHECK_FALSE(PresetBundle::parse_filament_price(bad));
    CHECK(PresetBundle::format_filament_price(10.39) == "10.39");
    CHECK(PresetBundle::format_filament_price(20.) == "20");
    CHECK(PresetBundle::format_filament_price(1234.567) == "1234.567");
}

namespace {

// A data folder as Studio has it: the shipped BBL profiles as the system ones, and user presets saved as their
// differences from their parent.
struct DataDir
{
    boost::filesystem::path dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("filament-prices-%%%%%%%%");
    std::string             previous = data_dir();
    std::string             previous_resources = resources_dir();

    DataDir()
    {
        // Loading reads the app's resources too, e.g. info/multi_nozzle_rules.json.
        set_resources_dir(boost::filesystem::canonical(profiles_dir + "/..").string());
        const boost::filesystem::path system = dir / PRESET_SYSTEM_DIR;
        boost::filesystem::create_directories(system);
        boost::filesystem::create_directories(dir / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_FILAMENT_NAME);
        boost::filesystem::create_symlink(boost::filesystem::canonical(profiles_dir + "/BBL.json"), system / "BBL.json");
        boost::filesystem::create_directory_symlink(boost::filesystem::canonical(profiles_dir + "/BBL"), system / "BBL");
        set_data_dir(dir.string());
    }
    ~DataDir()
    {
        set_data_dir(previous);
        set_resources_dir(previous_resources);
        boost::filesystem::remove_all(dir);
    }
    void add_user_filament(const std::string &name, const std::string &parent, const char *own_price)
    {
        std::ofstream out((dir / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME / PRESET_FILAMENT_NAME / (name + ".json")).string());
        out << "{\n  \"name\": \"" << name << "\",\n  \"inherits\": \"" << parent << "\",\n  \"from\": \"User\",\n"
            << "  \"version\": \"01.00.00.00\"";
        if (own_price)
            out << ",\n  \"filament_cost\": [\"" << own_price << "\"]";
        out << "\n}\n";
    }
};

} // namespace

TEST_CASE("Defaults stored in the app settings apply at startup and survive a save and reload", "[filament_prices]")
{
    // AppConfig::save() only runs on the thread the app marks as its main one at startup.
    save_main_thread_id();
    DataDir data;
    data.add_user_filament("Refill inherits", "Bambu PLA Basic @BBL H2D", nullptr);
    data.add_user_filament("Refill own price", "Bambu PLA Basic @BBL H2D", "12.5");
    // Its own price happens to equal the default: it is still its own, and restoring the stock price keeps it.
    data.add_user_filament("Refill own price equal", "Bambu PLA Basic @BBL H2D", "10.39");
    {
        AppConfig saved;
        saved.set_section(AppConfig::SECTION_FILAMENT_PRICES, {{"Bambu PLA Basic", "10.39"}, {"Bambu PLA Matte", "oops"}});
        saved.save();
    }
    AppConfig config;
    REQUIRE(config.load().empty());

    PresetBundle bundle;
    bundle.load_presets(config, ForwardCompatibilitySubstitutionRule::EnableSilent);

    CHECK(cost_of(bundle, "Bambu PLA Basic @BBL H2D") == Approx(10.39));
    CHECK(cost_of(bundle, "Bambu PLA Basic @BBL X1C") == Approx(10.39));
    CHECK(cost_of(bundle, "Bambu PLA Matte @BBL H2D") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill inherits") == Approx(10.39));
    CHECK(cost_of(bundle, "Refill own price") == Approx(12.5));
    CHECK(cost_of(bundle, "Refill own price equal") == Approx(10.39));

    REQUIRE(bundle.set_filament_default_price("Bambu PLA Basic", std::nullopt));
    CHECK(cost_of(bundle, "Bambu PLA Basic @BBL H2D") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill inherits") == Approx(15.99));
    CHECK(cost_of(bundle, "Refill own price") == Approx(12.5));
    CHECK(cost_of(bundle, "Refill own price equal") == Approx(10.39));
}
