#include <catch2/catch.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

constexpr double layer_height = 0.2;
constexpr double body_size    = 40.;
constexpr double patch_z      = 6.; // the second region starts here, well clear of the bottom and top shells

// Side lengths of the second region, one per layer from patch_z up; the last one is kept for 2 mm.
void add_patch(ModelObject &object, const std::vector<double> &sides, ModelVolumeType type, const std::string &key, int value)
{
    for (size_t i = 0; i < sides.size(); ++i) {
        const double side = sides[i];
        TriangleMesh slab = make_cube(side, side, i + 1 == sides.size() ? 2. : layer_height);
        slab.translate(float((body_size - side) / 2.), float((body_size - side) / 2.), float(patch_z + i * layer_height));
        object.add_volume(std::move(slab), type)->config.set(key, value);
    }
}

// A body with sparse infill, printed with filament 1, with a second region starting inside of it.
void slice_body_with_patch(Print &print, const std::vector<double> &sides, ModelVolumeType type, const std::string &key, int value)
{
    const size_t       num_filaments = 2;
    DynamicPrintConfig config        = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(num_filaments);
    config.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(num_filaments, 1.75)));
    config.set_key_value("filament_map", new ConfigOptionInts(std::vector<int>(num_filaments, 1)));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0., 140., 140., 0.}));
    // Loaded presets have one value per filament in every filament_* option; set_num_filaments() resizes only a few.
    for (const std::string &opt_key : config.keys())
        if (boost::starts_with(opt_key, "filament_"))
            if (auto *opt = dynamic_cast<ConfigOptionVectorBase *>(config.optptr(opt_key)); opt && opt->size() == 1)
                opt->resize(num_filaments, nullptr);
    config.set_deserialize_strict({
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"layer_height", layer_height},
        {"initial_layer_print_height", layer_height},
        {"wall_loops", 2},
        {"top_shell_layers", 4},
        {"top_shell_thickness", 0},
        {"sparse_infill_density", "10%"},
        {"ensure_vertical_shell_thickness", "enabled"},
        {"interface_shells", 0},
    });

    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "body.stl";
    object->add_volume(make_cube(body_size, body_size, 12.))->config.set("extruder", 1);
    add_patch(*object, sides, type, key, value);
    object->add_instance()->set_offset(Vec3d(50., 50., 0.));
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.set_plate_origin(Vec3d::Zero()); // the app always sets it, and it has no initial value
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 1);
    REQUIRE(print.objects().front()->num_printing_regions() == 2);
}

const Layer &layer_with_top_at(const Print &print, double z)
{
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - z) < 0.01)
            return *layer;
    throw std::runtime_error("no layer at this height");
}

Polygons centered_square(const Print &print, double side)
{
    const Point center = get_extents(print.objects().front()->layers().front()->lslices).center();
    const coord_t half = scaled<coord_t>(side / 2.);
    return {Polygon({center + Point(-half, -half), center + Point(half, -half), center + Point(half, half), center + Point(-half, half)})};
}

// Sparse infill of all regions of a layer inside of an area, in mm2.
double sparse_area(const Layer &layer, const Polygons &where)
{
    double out = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const Surface &surface : region->fill_surfaces.surfaces)
            if (surface.surface_type == stInternal)
                out += area(intersection(to_polygons(surface.expolygon), where));
    return out * SCALING_FACTOR * SCALING_FACTOR;
}

} // namespace

TEST_CASE("A color that starts over sparse infill gets solid layers under it", "[SolidUnderPaintedRegions]")
{
    Print print;
    slice_body_with_patch(print, {12.}, ModelVolumeType::MODEL_PART, "extruder", 2);

    // top_shell_layers = 4 counts the covered layer, so 3 solid layers.
    for (int below = 0; below < 3; ++below) {
        CAPTURE(below);
        CHECK(sparse_area(layer_with_top_at(print, patch_z - below * layer_height), centered_square(print, 12.)) < 0.5);
    }
    // Deeper down, and next to the color, the infill stays sparse.
    CHECK(sparse_area(layer_with_top_at(print, patch_z - 6 * layer_height), centered_square(print, 12.)) > 140.);
    const Polygons beside = diff(centered_square(print, 34.), centered_square(print, 16.));
    CHECK(sparse_area(layer_with_top_at(print, patch_z), beside) > 0.95 * (34. * 34. - 16. * 16.));
}

TEST_CASE("A color that grows from layer to layer gets solid layers under the new area", "[SolidUnderPaintedRegions]")
{
    const std::vector<double> sides{8., 12., 16., 20.};
    Print                     print;
    slice_body_with_patch(print, sides, ModelVolumeType::MODEL_PART, "extruder", 2);

    // The ring added by each layer lies on what the layer below printed with the first filament.
    for (size_t i = 1; i < sides.size(); ++i) {
        CAPTURE(i);
        // Leave out the edge that the second filament's own walls on the layer below take.
        const Polygons ring = diff(centered_square(print, sides[i]), centered_square(print, sides[i - 1]));
        CHECK(sparse_area(layer_with_top_at(print, patch_z + i * layer_height), ring) < 0.5);
    }
}

TEST_CASE("A modifier printed with the same filament doesn't add solid layers", "[SolidUnderPaintedRegions]")
{
    Print print;
    slice_body_with_patch(print, {12.}, ModelVolumeType::PARAMETER_MODIFIER, "wall_loops", 3);

    CHECK(sparse_area(layer_with_top_at(print, patch_z), centered_square(print, 12.)) > 140.);
}
