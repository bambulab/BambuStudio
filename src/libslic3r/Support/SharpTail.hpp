#pragma once

namespace Slic3r {

// Evaluate one connected patch of contact with the preceding sharp tail.
// 2A/P approaches the width of a long strip and is half the side of a square.
// Require both enough material and enough thickness: a long sliver should
// not end sharp-tail propagation just because its area is large.
inline bool sharp_tail_has_stable_contact(double area, double perimeter, double min_area, double min_thickness)
{
    return area > min_area && perimeter > 0 && 2.0 * area > min_thickness * perimeter;
}

} // namespace Slic3r
