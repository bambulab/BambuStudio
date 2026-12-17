#include <catch2/catch.hpp>

#include "libslic3r/PrintConfig.hpp"

#include <string>

using namespace Slic3r;

// G-code export writes every option of the print config into the file (GCode::append_full_config).
// The static defaults' enum lists used to lack their names, so serializing one dereferenced null.
TEST_CASE("Every option of the default print config serializes", "[Config]")
{
    const DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    for (const std::string &key : config.keys()) {
        INFO("Option: " << key);
        if (!config.option(key)->is_nil())
            CHECK_NOTHROW(config.opt_serialize(key));
    }

    CHECK(config.opt_serialize("cooling_slowdown_logic") == "uniform_cooling");
    CHECK(config.opt_serialize("z_hop_types") == "Spiral Lift");
    CHECK(FullPrintConfig::defaults().cooling_slowdown_logic.serialize() == "uniform_cooling");
}
