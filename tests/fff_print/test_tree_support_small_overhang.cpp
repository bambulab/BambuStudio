#include <catch2/catch.hpp>

#include <functional>

#include "libslic3r/libslic3r.h"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

constexpr double LAYER_HEIGHT = 0.2;
constexpr double BASE_SIZE    = 20.;
constexpr double BASE_HEIGHT  = 10.;

void add_box(ModelObject &object, const Vec3d &size, const Vec3d &origin)
{
    TriangleMesh box(make_cube(size.x(), size.y(), size.z()));
    box.translate(origin.cast<float>());
    object.add_volume(std::move(box));
}

// Slices a cube carrying an overhang and returns the overhang area (mm^2, summed over layers) that
// the tree support detection kept.
double kept_overhang_area(const std::function<void(ModelObject &)> &add_overhang, bool remove_small, int threshold_angle)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"enable_support", 1},
        {"support_type", "tree(auto)"},
        {"support_style", "tree_hybrid"},
        {"support_threshold_angle", threshold_angle},
        {"support_remove_small_overhang", remove_small},
        {"support_critical_regions_only", 0},
        {"max_bridge_length", 0},
        {"line_width", 0.42},
        {"layer_height", LAYER_HEIGHT},
        {"initial_layer_print_height", LAYER_HEIGHT},
    });

    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "overhang.stl";
    add_box(*object, {BASE_SIZE, BASE_SIZE, BASE_HEIGHT}, Vec3d::Zero());
    add_overhang(*object);
    object->add_instance();
    object->ensure_on_bed();

    Print print;
    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.set_status_silent();
    print.process();

    double kept = 0.;
    for (const Layer *layer : print.objects().front()->layers())
        // Not Layer::loverhangs: the auto-lift step reuses that one after supports are done.
        for (const auto &overhang_with_type : layer->loverhangs_with_type)
            kept += overhang_with_type.first.area() * SCALING_FACTOR * SCALING_FACTOR;
    return kept;
}

// A flat ledge along one whole side: its overhang exists on a single layer.
double kept_ledge_area(double depth, bool remove_small = true)
{
    return kept_overhang_area(
        [depth](ModelObject &object) { add_box(object, {BASE_SIZE + depth, BASE_SIZE, 3.}, {0., 0., BASE_HEIGHT}); }, remove_small, 30);
}

// A 2.5 mm wide nub growing out of one side by a fixed step per layer, then continuing straight up.
double kept_nub_area(int layers, double step, bool remove_small = true)
{
    return kept_overhang_area(
        [layers, step](ModelObject &object) {
            const double top = BASE_HEIGHT + 3.;
            add_box(object, {BASE_SIZE, BASE_SIZE, top - BASE_HEIGHT}, {0., 0., BASE_HEIGHT});
            for (int i = 0; i < layers; ++i) {
                const double z = BASE_HEIGHT + i * LAYER_HEIGHT;
                add_box(object, {1. + (i + 1) * step, 2.5, top - z}, {BASE_SIZE - 1., 8., z});
            }
        },
        remove_small, 45);
}

} // namespace

TEST_CASE("Tree support small overhang removal: flat ledges", "[TreeSupportSmallOverhang]")
{
    SECTION("a shallow ledge is ignored") { CHECK(kept_ledge_area(1.0) == 0.); }
    SECTION("a 2 mm ledge is supported") { CHECK(kept_ledge_area(2.0) > 0.); }
    SECTION("a deep ledge is supported") { CHECK(kept_ledge_area(2.8) > 0.); }
    SECTION("nothing is ignored with the filter off") { CHECK(kept_ledge_area(1.0, false) > 0.); }
}

TEST_CASE("Tree support small overhang removal: compact nubs", "[TreeSupportSmallOverhang]")
{
    // All of these end up 2.4 mm long, so only how far each layer reaches past the one below differs.
    SECTION("a nub growing in short steps is ignored") { CHECK(kept_nub_area(4, 0.6) == 0.); }
    SECTION("a taller nub growing in shorter steps is ignored") { CHECK(kept_nub_area(8, 0.3) == 0.); }
    SECTION("a nub growing in long steps is supported") { CHECK(kept_nub_area(2, 1.2) > 0.); }
    SECTION("a nub growing in one step is supported") { CHECK(kept_nub_area(1, 2.4) > 0.); }
    SECTION("nothing is ignored with the filter off") { CHECK(kept_nub_area(4, 0.6, false) > 0.); }
}
