#ifndef slic3r_MultiMaterialSegmentation_hpp_
#define slic3r_MultiMaterialSegmentation_hpp_

#include <utility>
#include <vector>

namespace Slic3r {

class PrintObject;
class ExPolygon;
using ExPolygons = std::vector<ExPolygon>;

struct ColoredLine
{
    Line line;
    int  color;
    int  poly_idx       = -1;
    int  local_line_idx = -1;
};

using ColoredLines = std::vector<ColoredLine>;

struct SegmentationDepthParams {
    // Legacy absolute max width in mm (0 disables). Used only when depth_percent >= 100.
    float max_width          = 0.f;
    // Alternating-layer interlocking depth in mm (0 disables). Used only when depth_percent >= 100 and beam interlocking is disabled.
    float interlocking_depth = 0.f;
    // Percentage of each island's maximum inscribed radius (0..100). 100 reaches the center.
    float depth_percent      = 100.f;
    // Minimum number of wall lines across a painted side strip (normalized to an even integer in [2, 100]).
    int   min_walls          = 2;
    // Enable variable-slope dome Z-axis smoothing between adjacent layers (capped at 32 layers).
    bool  smooth_transition  = true;
    // Explicit base filament override (0 = follow object's own filament; 1..N = 1-based filament slot).
    int   base_filament      = 0;
};

// Returns MMU segmentation based on painting in MMU segmentation gizmo
std::vector<std::vector<ExPolygons>> multi_material_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

// Returns fuzzy skin segmentation based on painting in fuzzy skin segmentation gizmo
std::vector<std::vector<ExPolygons>> fuzzy_skin_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

} // namespace Slic3r

namespace boost::polygon {
template<> struct geometry_concept<Slic3r::ColoredLine>
{
    typedef segment_concept type;
};

template<> struct segment_traits<Slic3r::ColoredLine>
{
    typedef coord_t       coordinate_type;
    typedef Slic3r::Point point_type;

    static inline point_type get(const Slic3r::ColoredLine &line, const direction_1d &dir)
    {
        return dir.to_int() ? line.line.b : line.line.a;
    }
};
} // namespace boost::polygon

#endif // slic3r_MultiMaterialSegmentation_hpp_
