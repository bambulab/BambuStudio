#include <catch2/catch.hpp>

#include <cmath>
#include <cstdint>
#include <random>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"

using namespace Slic3r;

// ExPolygon::overlaps() clips both expolygons with the bounding box of the other before calling ClipperLib, so that testing
// many small islands against one large expolygon (for example the whole layer below) does not process all of it every time.
// These tests check that the answers are those of the plain intersection the function used before.

static bool overlaps_reference(const ExPolygon &self, const ExPolygon &other)
{
    if (self.empty() || other.empty())
        return false;
    return ! intersection_pl(to_polylines(other), self).empty() || other.contains(self.contour.points.front());
}

static Polygon circle(double cx, double cy, double r, size_t num_points)
{
    Polygon out;
    out.points.reserve(num_points);
    for (size_t i = 0; i < num_points; ++ i) {
        const double a = 2. * M_PI * double(i) / double(num_points);
        out.points.emplace_back(scaled(cx + r * std::cos(a)), scaled(cy + r * std::sin(a)));
    }
    return out;
}

static ExPolygon square(double cx, double cy, double half)
{
    return ExPolygon(Polygon({ { scaled(cx - half), scaled(cy - half) }, { scaled(cx + half), scaled(cy - half) },
                               { scaled(cx + half), scaled(cy + half) }, { scaled(cx - half), scaled(cy + half) } }));
}

// Check both argument orders against the reference and return the answer.
static bool check_overlaps(const ExPolygon &a, const ExPolygon &b)
{
    const bool ab = a.overlaps(b);
    CHECK(ab == overlaps_reference(a, b));
    CHECK(b.overlaps(a) == overlaps_reference(b, a));
    return ab;
}

TEST_CASE("ExPolygon::overlaps of small islands against a large ring", "[ExPolygon][overlaps]")
{
    // A ring with many points: outer radius 100 mm, hole radius 30 mm.
    Polygon outer = circle(0., 0., 100., 4000);
    Polygon hole  = circle(0., 0., 30., 2000);
    hole.make_clockwise();
    const ExPolygon ring(std::move(outer), std::move(hole));

    SECTION("far away") { CHECK(! check_overlaps(square(250., 250., 2.), ring)); }
    SECTION("inside the ring") { CHECK(check_overlaps(square(65., 0., 2.), ring)); }
    SECTION("inside the hole") { CHECK(! check_overlaps(square(0., 0., 2.), ring)); }
    SECTION("across the outer boundary") { CHECK(check_overlaps(square(100., 0., 2.), ring)); }
    SECTION("across the hole boundary") { CHECK(check_overlaps(square(0., 30., 2.), ring)); }
    SECTION("inside the bounding box, outside the ring") { CHECK(! check_overlaps(square(95., 95., 2.), ring)); }
    SECTION("covering the whole ring") { CHECK(check_overlaps(square(0., 0., 150.), ring)); }
}

TEST_CASE("ExPolygon::overlaps with a long edge crossing a small island", "[ExPolygon][overlaps]")
{
    // The edge from (-100, -50) to (100, 50) passes through the islands below, while its end points are far outside their
    // bounding boxes. The triangle lies above the edge.
    const ExPolygon triangle(Polygon({ { scaled(-100.), scaled(-50.) }, { scaled(100.), scaled(50.) }, { scaled(-100.), scaled(50.) } }));

    SECTION("island across the edge") { CHECK(check_overlaps(square(10., 5., 1.), triangle)); }
    SECTION("island below the edge") { CHECK(! check_overlaps(square(10., 0., 1.), triangle)); }
    SECTION("island above the edge") { CHECK(check_overlaps(square(-10., 10., 1.), triangle)); }
}

TEST_CASE("ExPolygon::overlaps matches the plain intersection on random islands", "[ExPolygon][overlaps]")
{
    // A star with a hole stands for a large, detailed layer.
    const size_t num_spikes = 1000;
    Polygon      star;
    for (size_t i = 0; i < 2 * num_spikes; ++ i) {
        const double a = M_PI * double(i) / double(num_spikes);
        const double r = (i % 2) ? 60. : 90.;
        star.points.emplace_back(scaled(r * std::cos(a)), scaled(r * std::sin(a)));
    }
    Polygon hole = circle(0., 0., 20., 500);
    hole.make_clockwise();
    const ExPolygon layer(std::move(star), std::move(hole));

    // std::mt19937 gives the same sequence on all platforms, the standard distributions do not: use its output directly.
    std::mt19937 rng(12345);
    auto uniform = [&rng](double lo, double hi) { return lo + (hi - lo) * double(rng()) / double(std::mt19937::max()); };

    size_t num_overlapping = 0;
    for (size_t i = 0; i < 2000; ++ i) {
        const ExPolygon island = square(uniform(-110., 110.), uniform(-110., 110.), uniform(0.2, 5.));
        if (check_overlaps(island, layer))
            ++ num_overlapping;
    }
    // Make sure both answers were exercised.
    CHECK(num_overlapping > 100);
    CHECK(num_overlapping < 1900);
}
