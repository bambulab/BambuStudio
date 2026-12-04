#include <catch2/catch.hpp>

#include <libslic3r/Arachne/BeadingStrategy/BeadingStrategyFactory.hpp>

using namespace Slic3r;
using namespace Slic3r::Arachne;

// Precise outer wall shrinks the outline by (w - s) per side instead of (w - s) / 2 and passes -(w - s) / 2 as the outer wall offset.
TEST_CASE("Precise wall offset keeps a lone bead at the model width", "[OuterWallInsetBeading]")
{
    const double  h       = 0.2;
    const coord_t spacing = scaled<coord_t>(0.42 - h * (1. - 0.25 * PI));
    const coord_t inner   = scaled<coord_t>(0.45 - h * (1. - 0.25 * PI));
    const coord_t half    = scaled<coord_t>(h * (1. - 0.25 * PI)) / 2;
    auto make = [&](coord_t offset) {
        return BeadingStrategyFactory::makeStrategy(spacing, inner, scaled<coord_t>(0.4), float(PI / 18.), true, scaled<coord_t>(0.34),
                                                    scaled<coord_t>(0.1), 0.5, 0.5, 4, offset);
    };
    const BeadingStrategyPtr plain   = make(0);
    const BeadingStrategyPtr precise = make(-half);

    SECTION("one bead prints as wide as without precise wall") {
        for (double model_width : {0.30, 0.40, 0.45, 0.50, 0.60}) {
            const coord_t thickness = scaled<coord_t>(model_width) - 2 * half;
            const BeadingStrategy::Beading a = plain->compute(thickness, 1);
            const BeadingStrategy::Beading b = precise->compute(thickness - 2 * half, 1);
            REQUIRE(a.bead_widths.size() == 1);
            REQUIRE(b.bead_widths.size() == 1);
            CHECK(b.bead_widths[0] == a.bead_widths[0]);
            CHECK(b.toolpath_locations[0] == (thickness - 2 * half) / 2);
        }
    }

    SECTION("two beads keep their widths and only the outer one moves out") {
        const coord_t thickness = scaled<coord_t>(0.8) - 4 * half;
        const BeadingStrategy::Beading a = plain->compute(thickness, 2);
        const BeadingStrategy::Beading b = precise->compute(thickness, 2);
        REQUIRE(b.bead_widths.size() == 2);
        CHECK(b.bead_widths == a.bead_widths);
        CHECK(b.toolpath_locations[0] == a.toolpath_locations[0] - half);
        CHECK(b.toolpath_locations[1] == a.toolpath_locations[1]);
    }
}
