#include <catch2/catch.hpp>

#include <array>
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
constexpr double depth        = 1.5;
constexpr double part_height  = 4.;

// A box with side walls divided into equally high parts, so that each part can be painted on its own.
TriangleMesh make_painted_box(size_t num_parts)
{
    const float          s = float(body_size);
    indexed_triangle_set its;
    for (size_t i = 0; i <= num_parts; ++i) {
        const float z = float(i * part_height);
        its.vertices.insert(its.vertices.end(), {Vec3f(0, 0, z), Vec3f(s, 0, z), Vec3f(s, s, z), Vec3f(0, s, z)});
    }
    its.indices.insert(its.indices.end(), {Vec3i32(0, 2, 1), Vec3i32(0, 3, 2)});
    for (int base = 0; base < int(4 * num_parts); base += 4)
        for (int a = 0; a < 4; ++a) {
            const int b = (a + 1) % 4;
            its.indices.insert(its.indices.end(), {Vec3i32(base + a, base + b, base + 4 + b), Vec3i32(base + a, base + 4 + b, base + 4 + a)});
        }
    const int top = int(4 * num_parts);
    its.indices.insert(its.indices.end(), {Vec3i32(top, top + 1, top + 2), Vec3i32(top, top + 2, top + 3)});
    return TriangleMesh(std::move(its));
}

using Sides = std::array<int, 4>; // Filaments painted on the -X, +X, -Y and +Y sides, 0 is unpainted.

// Slices a box printed with filament 1, painted with one set of sides for each equally high part, from the bottom up.
// Returns the area of each filament on the middle layer of each part, in mm2.
std::vector<std::array<double, 3>> filament_areas(const std::vector<Sides> &parts, double depth)
{
    Print print;
    const size_t       num_filaments = 3;
    DynamicPrintConfig config        = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(num_filaments);
    config.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(num_filaments, 1.75)));
    config.set_key_value("filament_map", new ConfigOptionInts(std::vector<int>(num_filaments, 1)));
    config.set_key_value("flush_volumes_matrix", new ConfigOptionFloats({0., 140., 140., 140., 0., 140., 140., 140., 0.}));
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
        {"mmu_segmented_region_max_width", depth},
    });

    Model        model;
    ModelObject *object = model.add_object();
    object->name        = "body.stl";
    ModelVolume *volume = object->add_volume(make_painted_box(parts.size()));
    volume->config.set("extruder", 1);
    const indexed_triangle_set &its   = volume->mesh().its;
    const float                 z_min = float(volume->mesh().bounding_box().min.z());
    for (int i = 0; i < int(its.indices.size()); ++i) {
        const Vec3f normal = its_face_normal(its, i);
        const int   side   = normal.x() < -0.9f ? 0 : normal.x() > 0.9f ? 1 : normal.y() < -0.9f ? 2 : normal.y() > 0.9f ? 3 : -1;
        if (side < 0)
            continue;
        const float z     = (its.vertices[its.indices[i][0]].z() + its.vertices[its.indices[i][1]].z() + its.vertices[its.indices[i][2]].z()) / 3.f;
        const auto &sides = parts[size_t((z - z_min) / part_height)];
        if (sides[side] > 0)
            volume->mmu_segmentation_facets.set_triangle_from_string(i, std::array<const char *, 3>{"4", "8", "0C"}[sides[side] - 1]);
    }
    object->add_instance()->set_offset(Vec3d(50., 50., 0.));
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.set_plate_origin(Vec3d::Zero()); // the app always sets it, and it has no initial value
    print.set_status_silent();
    print.process();
    REQUIRE(print.objects().size() == 1);

    std::vector<std::array<double, 3>> out(parts.size());
    const auto                         layers = print.objects().front()->layers();
    for (size_t i = 0; i < parts.size(); ++i)
        for (const LayerRegion *region : layers[layers.size() * (2 * i + 1) / (2 * parts.size())]->regions())
            out[i][region->region().config().wall_filament.value - 1] += area(to_expolygons(region->slices.surfaces)) * SCALING_FACTOR * SCALING_FACTOR;
    return out;
}

constexpr double body_area  = body_size * body_size;
constexpr double wedge_area = body_area / 4.;                 // from one side to the middle
constexpr double strip_area = (body_size - depth) * depth;    // one side, down to the depth limit

} // namespace

TEST_CASE("A small painted area leaves the inside to the filament of the object", "[PaintedDepth]")
{
    const auto areas = filament_areas({Sides{2, 0, 0, 0}}, depth).front();
    CHECK(areas[1] == Approx(strip_area).epsilon(0.02));
    CHECK(areas[0] == Approx(body_area - strip_area).epsilon(0.02));
}

TEST_CASE("A layer painted all around is filled with its main color", "[PaintedDepth]")
{
    const auto areas = filament_areas({Sides{2, 2, 2, 3}}, depth).front();
    CHECK(areas[0] < 0.5); // the filament of the object isn't needed
    CHECK(areas[2] == Approx(strip_area).epsilon(0.02));
    CHECK(areas[1] == Approx(body_area - strip_area).epsilon(0.02));
}

TEST_CASE("The main color doesn't spread under an unpainted side", "[PaintedDepth]")
{
    const auto areas = filament_areas({Sides{2, 2, 3, 0}}, depth).front();
    CHECK(areas[0] == Approx(wedge_area).epsilon(0.02));
    CHECK(areas[2] == Approx(strip_area).epsilon(0.02));
}

TEST_CASE("Without a limit each color reaches the middle", "[PaintedDepth]")
{
    const auto areas = filament_areas({Sides{2, 2, 2, 3}}, 0.).front();
    CHECK(areas[0] < 0.5);
    CHECK(areas[2] == Approx(wedge_area).epsilon(0.02));
}

TEST_CASE("The inside keeps its color while that color is on the outline", "[PaintedDepth]")
{
    // Filament 2 covers most of the first part, filament 3 most of the second. Filament 2 isn't on the third at all.
    const auto areas = filament_areas({Sides{2, 2, 2, 3}, Sides{3, 3, 3, 2}, Sides{3, 3, 3, 3}}, depth);
    CHECK(areas[0][1] == Approx(body_area - strip_area).epsilon(0.02));
    CHECK(areas[1][2] == Approx(3. * strip_area).epsilon(0.03));
    CHECK(areas[1][1] == Approx(body_area - 3. * strip_area).epsilon(0.02));
    CHECK(areas[2][2] == Approx(body_area).epsilon(0.02));
}
