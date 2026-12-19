#include <catch2/catch.hpp>
#include "libslic3r/Support/SharpTail.hpp"
#include <cmath>

using Slic3r::sharp_tail_has_stable_contact;

TEST_CASE("Tree support: sharp-tail contact is independent of bed rotation", "[SharpTail]")
{
    // Consecutive slices of a flared wedge, 0.2 mm apart with 0.1 mm lateral
    // shift. Each slice is 2.7 mm deep and grows by 1.3 mm per mm of Z.
    const double min_area = 6.0 * 6.0;
    const double min_thickness = 2.5 * 0.42;
    for (int degrees : {0, 15, 30, 45, 60, 90, 135}) {
        CAPTURE(degrees);
        const double angle = degrees * std::acos(-1.0) / 180.0;
        const double c = std::cos(angle), s = std::sin(angle);
        for (double z : {1.0, 4.0, 7.0, 8.0, 12.0}) {
            CAPTURE(z);
            const double width = 4.0 + 1.3 * z;
            // Edge vectors of the rotated overlap rectangle.
            const double ux = width * c, uy = width * s;
            const double vx = -2.6 * s, vy = 2.6 * c;
            const double area = std::abs(ux * vy - uy * vx);
            const double perimeter = 2 * (std::hypot(ux, uy) + std::hypot(vx, vy));
            CHECK(sharp_tail_has_stable_contact(area, perimeter, min_area, min_thickness) == (z >= 8.0));
        }
    }
}

TEST_CASE("Tree support: small and very narrow contacts still need support", "[SharpTail]")
{
    CHECK_FALSE(sharp_tail_has_stable_contact(0, 0, 36, 1.05));
    CHECK_FALSE(sharp_tail_has_stable_contact(36, 24, 36, 1.05));
    CHECK_FALSE(sharp_tail_has_stable_contact(50, 201, 36, 1.05)); // 100 x 0.5 mm
    CHECK(sharp_tail_has_stable_contact(49, 28, 36, 1.05));
}
