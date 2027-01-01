#include <catch2/catch.hpp>

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Slicing.hpp"

using namespace Slic3r;

TEST_CASE("A filament-only height range follows changes to the layer height", "[LayerHeightRanges]")
{
    SlicingParameters params;
    params.object_print_z_max = 10.;
    params.first_object_layer_height = params.first_print_layer_height = 0.20;
    params.min_layer_height = 0.08;
    params.max_layer_height = 0.28;
    params.layer_height = 0.20;

    t_layer_config_ranges ranges;
    ModelConfig &bottom = ranges[{0., 2.}];
    bottom.set("extruder", 2);

    SECTION("Changing the project height leaves the first layer and filament alone")
    {
        REQUIRE(layer_height_profile_from_ranges(params, ranges) == layer_height_profile_from_ranges(params, {}));
        params.layer_height = 0.12;
        const auto profile = layer_height_profile_from_ranges(params, ranges);
        REQUIRE(profile == layer_height_profile_from_ranges(params, {}));
        const auto layers = generate_object_layers(params, profile, false);
        REQUIRE(layers.size() >= 4);
        CHECK(layers[1] == Approx(0.20));
        CHECK(layers[3] == Approx(0.32));
        CHECK(bottom.opt_int("extruder") == 2);
        CHECK_FALSE(bottom.has("layer_height"));
    }

    SECTION("An explicit height equal to the old project height survives until reset")
    {
        bottom.set("layer_height", params.layer_height);
        params.layer_height = 0.12;
        const auto layers = generate_object_layers(params, layer_height_profile_from_ranges(params, ranges), false);
        REQUIRE(layers.size() >= 22);
        CHECK(layers[3] == Approx(0.40));
        CHECK(layers[21] == Approx(2.12));

        bottom.erase("layer_height");
        CHECK(layer_height_profile_from_ranges(params, ranges) == layer_height_profile_from_ranges(params, {}));
        CHECK(bottom.opt_int("extruder") == 2);
    }

    SECTION("Only explicit heights need scaling and validation")
    {
        params.layer_grid_subdivision = 2;
        params.layer_height = 0.10;
        CHECK(layer_height_profile_from_ranges(params, ranges) == layer_height_profile_from_ranges(params, {}));
        auto &next = ranges[{2., 4.}];
        next.set("layer_height", 0.24);
        CHECK(custom_layer_heights_within_limits(params, {}, ranges));
        next.set("layer_height", 0.12);
        CHECK_FALSE(custom_layer_heights_within_limits(params, {}, ranges));
    }
}
