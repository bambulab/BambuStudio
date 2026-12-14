#include <catch2/catch.hpp>

#include <libslic3r/Arrange.hpp>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/ClipperUtils.hpp>

using namespace Slic3r;

static arrangement::ArrangePolygon square(double side_mm)
{
    arrangement::ArrangePolygon ap;
    const coord_t s = scaled(side_mm);
    ap.poly.contour = Polygon{{0, 0}, {s, 0}, {s, s}, {0, s}};
    ap.bed_idx      = 0; // as ArrangeJob does: UNARRANGED items are skipped as unfit
    return ap;
}

TEST_CASE("Arrange skips a degenerate outline without shifting the others' results", "[Arrange]")
{
    // An object seen edge-on from above, such as a flat part standing upright, has an outline
    // of two points. Arrange cannot place it, but the objects after it must still get their
    // own placements.
    arrangement::ArrangePolygon edge_on;
    edge_on.poly.contour = Polygon{{0, 0}, {scaled(10.), 0}};
    edge_on.bed_idx      = 0;
    edge_on.translation  = {scaled(5.), scaled(7.)};

    // The last square starts off the bed, so it only lands inside if arrange's result reaches it.
    arrangement::ArrangePolygon off_bed = square(30.);
    off_bed.translation                 = {scaled(1000.), 0};

    arrangement::ArrangePolygons items{edge_on, square(20.), off_bed};
    const BoundingBox            bed{{0, 0}, {scaled(250.), scaled(250.)}};
    arrangement::arrange(items, {}, bed);

    // Arrange leaves what it cannot place as it was.
    CHECK(items[0].bed_idx == 0);
    CHECK(items[0].translation == Vec2crd(scaled(5.), scaled(7.)));
    REQUIRE(items[1].bed_idx == 0);
    REQUIRE(items[2].bed_idx == 0);

    // Each square went where arrange put it: inside the bed, and not on top of the other.
    ExPolygon a = items[1].transformed_poly();
    ExPolygon b = items[2].transformed_poly();
    CHECK(bed.contains(get_extents(a)));
    CHECK(bed.contains(get_extents(b)));
    CHECK(intersection_ex(a, b).empty());
}

