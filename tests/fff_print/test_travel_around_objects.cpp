#include <catch2/catch.hpp>

#include "libslic3r/GCode/AvoidCrossingPerimeters.hpp"

using namespace Slic3r;

// The travel after a filament change goes from the purge chute at the back of the bed to the prime tower.
// With the tower in front of the parts, a straight line crosses them right after the flush and drags
// whatever hangs off the nozzle across them (bambulab/BambuStudio#13624).

static Polygon rect(double x0, double y0, double x1, double y1)
{
    return Polygon({Point::new_scale(x0, y0), Point::new_scale(x1, y0), Point::new_scale(x1, y1), Point::new_scale(x0, y1)});
}

static TravelObstacles::Obstacle obstacle(double x0, double y0, double x1, double y1, double clearance)
{
    return {rect(x0 - clearance, y0 - clearance, x1 + clearance, y1 + clearance), rect(x0, y0, x1, y1)};
}

// Does any part of the polyline pass over the inside of `r`?
static std::string describe(const Polyline &path)
{
    std::string out;
    for (const Point &p : path.points) out += "(" + std::to_string(unscale<double>(p.x())) + ", " + std::to_string(unscale<double>(p.y())) + ") ";
    return out;
}

static bool passes_over(const Polyline &path, const Polygon &r)
{
    const BoundingBox box = get_extents(r);
    for (size_t i = 0; i + 1 < path.points.size(); ++i) {
        const Point &a = path.points[i], &b = path.points[i + 1];
        for (int k = 1; k < 200; ++k) {
            const Point p = a + ((b - a).cast<double>() * (k / 200.)).cast<coord_t>();
            if (p.x() > box.min.x() && p.x() < box.max.x() && p.y() > box.min.y() && p.y() < box.max.y()) return true;
        }
    }
    return false;
}

TEST_CASE("Travel after a filament change goes around the parts", "[TravelAroundObjects]")
{
    const BoundingBox bed(Point::new_scale(0, 0), Point::new_scale(350, 320));

    // 16 x 4 parts, 13 x 29 mm each with 2 mm gaps, like a full plate of small figurines.
    std::vector<TravelObstacles::Obstacle> obstacles;
    std::vector<Polygon>                   parts;
    for (int col = 0; col < 16; ++col)
        for (int row = 0; row < 4; ++row) {
            const double x = 58 + col * 15, y = 98 + row * 31;
            obstacles.push_back(obstacle(x, y, x + 13, y + 29, 3.));
            parts.push_back(obstacles.back().outline);
        }
    // Prime tower in front of the first columns, 0.6 mm from them.
    const Polygon tower = rect(53, 42.5, 118, 97.4);
    obstacles.push_back({rect(51, 40.5, 120, 99.4), tower});
    const TravelObstacles travel(obstacles, bed);

    SECTION("from the chute exit behind the parts to the tower's start point in front of them") {
        const Point chute_exit = Point::new_scale(117, 265);
        // On the tower's right edge, inside the tower's own clearance, as the H2D's tool changes start.
        const Point tower_start = Point::new_scale(118, 54);
        const Polyline path = travel.route(chute_exit, tower_start);
        INFO("path: " << describe(path));

        REQUIRE(path.points.size() > 2);
        CHECK(path.points.front() == chute_exit);
        CHECK(path.points.back() == tower_start);
        for (const Polygon &part : parts)
            CHECK_FALSE(passes_over(path, part));
        CHECK_FALSE(passes_over(path, tower));
        for (const Point &p : path.points)
            CHECK(bed.contains(p));
    }

    SECTION("a start point that can only be reached over a part has no route") {
        // On the tower's back edge, in the 0.6 mm gap facing the parts: every way in passes over one.
        const Point chute_exit  = Point::new_scale(117, 265);
        const Point tower_start = Point::new_scale(110, 97.4);
        CHECK(travel.route(chute_exit, tower_start).empty());
    }

    SECTION("a travel that crosses nothing stays a straight line") {
        const Point a = Point::new_scale(20, 280), b = Point::new_scale(330, 280);
        const Polyline path = travel.route(a, b);
        REQUIRE(path.points.size() == 2);
    }

    SECTION("a travel that starts over a part leaves it and goes around the others") {
        // Over the part in the first column, front row: no route can avoid that one.
        const Point inside = Point::new_scale(64, 110);
        const Point far    = Point::new_scale(330, 300);
        const Polyline path = travel.route(inside, far);
        INFO("path: " << describe(path));
        CHECK(path.points.front() == inside);
        CHECK(path.points.back() == far);
        for (size_t i = 1; i < parts.size(); ++i)
            CHECK_FALSE(passes_over(path, parts[i]));
    }

    SECTION("with no room to go around, there is no route") {
        // A wall across the whole bed.
        const TravelObstacles walled({obstacle(-10, 150, 360, 160, 3.)}, bed);
        const Point a = Point::new_scale(100, 280), b = Point::new_scale(100, 20);
        CHECK(walled.route(a, b).empty());
    }

    SECTION("to the point the tower is entered from, the route goes around the tower too") {
        // On the tower's keep-out edge, level with its start point, as generate_path_to_wipe_tower() picks it.
        const Point chute_exit = Point::new_scale(117, 265);
        const Point approach   = Point::new_scale(120, 54);
        const Polyline path = travel.route(chute_exit, approach);
        INFO("path: " << describe(path));
        REQUIRE(path.points.size() > 2);
        CHECK(path.points.back() == approach);
        for (const Polygon &part : parts)
            CHECK_FALSE(passes_over(path, part));
        CHECK_FALSE(passes_over(path, tower));
    }
}
