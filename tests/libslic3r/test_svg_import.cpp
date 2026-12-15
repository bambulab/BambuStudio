#include <catch2/catch.hpp>

#include "libslic3r/NSVGUtils.hpp"
#include "libslic3r/BoundingBox.hpp"

using namespace Slic3r;

static ExPolygonsWithIds import_shapes(const std::string &svg)
{
    NSVGimage_ptr image = nsvgParse(svg, "mm", 96.0f);
    REQUIRE(image != nullptr);
    // The gizmo's chord error, 0.1 mm, in scaled units.
    const NSVGLineParams params{(0.1 * 0.1) / (SCALING_FACTOR * SCALING_FACTOR)};
    return create_shape_with_ids(*image, params);
}

TEST_CASE("SVG miter joins stop at the stroke's miter limit", "[svg]")
{
    // A 2 mm stroke that turns back on itself at x = 100 mm, about 1.1 degrees. Unlimited, the
    // miter tip would reach about 100 mm past the corner. miterlimit 4 caps it at 4 half widths.
    const ExPolygonsWithIds shapes = import_shapes(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="200mm" height="10mm" viewBox="0 0 200 10">
             <path d="M0 4 L100 5 L0 6" fill="none" stroke="black" stroke-width="2"
                   stroke-linejoin="miter" stroke-miterlimit="4"/>
           </svg>)");
    REQUIRE(shapes.size() == 1);
    const BoundingBox bb = get_extents(shapes.front().expoly);
    CHECK(unscaled(bb.max.x()) <= 100. + 4. + 0.1);
    CHECK(unscaled(bb.max.x()) > 100.);
}

TEST_CASE("SVG shapes too large to represent are left out", "[svg]")
{
    // The first path's coordinates are kilometers once scaled, past what coord_t and Clipper's
    // arithmetic hold. It is dropped; the ordinary square next to it is kept.
    const ExPolygonsWithIds shapes = import_shapes(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="10mm" height="10mm" viewBox="0 0 10 10">
             <path d="M0 0 L1e9 0 L1e9 1e9 Z" fill="black"/>
             <path d="M0 0 L10 0 L10 10 L0 10 Z" fill="black"/>
           </svg>)");
    REQUIRE(shapes.size() == 1);
    const BoundingBox bb = get_extents(shapes.front().expoly);
    CHECK(unscaled(bb.size().x()) == Approx(10.).margin(0.01));
}
