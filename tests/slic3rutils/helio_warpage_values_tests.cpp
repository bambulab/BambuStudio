#include <catch2/catch.hpp>

#include "slic3r/GUI/GCodeRenderer/BaseRenderer.hpp"

#include <cmath>

using namespace Slic3r;
using namespace Slic3r::GUI::gcode;

TEST_CASE("residual stress and hull shrinkage use a fixed 0 to 1 scale", "[Helio][warpage]")
{
    Ranges ranges;
    ranges.reset();

    REQUIRE(ranges.warpage.min == 0.0f);
    REQUIRE(ranges.warpage.max == 1.0f);
    REQUIRE(ranges.warpage.get_color_at(0.2110f) != ColorRGBA::GRAY());
    for (float invalid_value : { INFINITY, -INFINITY, NAN })
        REQUIRE(ranges.warpage.get_color_at(invalid_value) == ColorRGBA::GRAY());
}

TEST_CASE("residual stress and hull shrinkage use distinct fields", "[Helio][warpage]")
{
    GCodeProcessorResult::MoveVertex move;
    move.warpage_risk           = 0.422f;
    move.warpage_hull_shrinkage = 0.0311f;

    const auto values = move.warpage_values();
    REQUIRE(values[warpage_index(EViewType::WarpageRisk)] == 0.422f);
    REQUIRE(values[warpage_index(EViewType::WarpageHullShrinkage)] == 0.0311f);
}
