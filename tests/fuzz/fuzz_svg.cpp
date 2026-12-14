// SVG import as the GUI does it: prepare_svg() folds <style> rules and clip paths in, nanosvg
// parses, then the clip regions, the shapes the SVG gizmo emboss builds, and the color regions
// the object list's "import as colored parts" builds.
#include <libslic3r/NSVGUtils.hpp>
#include <libslic3r/libslic3r.h>

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    using namespace Slic3r;
    try {
        const std::string document = prepare_svg(std::string(reinterpret_cast<const char *>(data), size));
        NSVGimage_ptr     image    = nsvgParse(document, "mm", 96.0f);
        if (image == nullptr)
            return 0;
        // ObjectList::load_svg_color_regions: 0.1 mm chord error, in scaled units.
        const double         tolerance_mm = 0.1;
        const NSVGLineParams params{(tolerance_mm * tolerance_mm) / (SCALING_FACTOR * SCALING_FACTOR)};
        const std::vector<ExPolygons> clips = collect_clip_regions(*image, params);
        create_shape_with_ids(*image, params, &clips);
        create_color_regions(*image, params, &clips);
    } catch (...) {}
    return 0;
}
