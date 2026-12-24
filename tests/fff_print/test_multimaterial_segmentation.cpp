#include <catch2/catch.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"

using namespace Slic3r;

namespace {

// Builds a closed box [0, sx] x [0, sy] x [0, sz] whose side faces are split horizontally at z_split
// so the lower and upper halves can be painted independently.
TriangleMesh make_z_split_box(float sx, float sy, float sz, float z_split)
{
    indexed_triangle_set its;
    const float zs[3] = {0.f, z_split, sz};
    for (int k = 0; k < 3; ++k) {
        its.vertices.emplace_back(0.f, 0.f, zs[k]);
        its.vertices.emplace_back(sx,  0.f, zs[k]);
        its.vertices.emplace_back(sx,  sy,  zs[k]);
        its.vertices.emplace_back(0.f, sy,  zs[k]);
    }
    // Bottom face (z = 0, normal -Z)
    its.indices.emplace_back(0, 2, 1);
    its.indices.emplace_back(0, 3, 2);
    // Top face (z = sz, normal +Z)
    its.indices.emplace_back(8, 9, 10);
    its.indices.emplace_back(8, 10, 11);
    // Side walls for lower band (k = 0) and upper band (k = 1)
    for (int band = 0; band < 2; ++band) {
        const int b = band * 4;
        const int t = (band + 1) * 4;
        for (int e = 0; e < 4; ++e) {
            const int en = (e + 1) % 4;
            its.indices.emplace_back(b + e, b + en, t + en);
            its.indices.emplace_back(b + e, t + en, t + e);
        }
    }
    return TriangleMesh(std::move(its));
}

DynamicPrintConfig make_multifilament_config(unsigned num_filaments,
                                             std::initializer_list<ConfigBase::SetDeserializeItem> items)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(num_filaments);

    std::vector<std::string> colours = {"#D8DDE6", "#38A3A5", "#D9534F", "#B5651D"};
    colours.resize(num_filaments, "#808080");
    config.set_key_value("filament_colour", new ConfigOptionStrings(colours));
    config.set_key_value("filament_type", new ConfigOptionStrings(std::vector<std::string>(num_filaments, "PLA")));
    config.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(num_filaments, 1.75)));
    config.set_key_value("filament_map", new ConfigOptionInts(std::vector<int>(num_filaments, 1)));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    config.set_deserialize_strict(items);
    return config;
}

void paint_max_x_side(ModelVolume &volume, EnforcerBlockerType state = EnforcerBlockerType::Extruder2)
{
    const TriangleMesh &mesh  = volume.mesh();
    const double        max_x = mesh.bounding_box().max.x();
    TriangleSelector    selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        bool on_max_x = true;
        for (int j = 0; j < 3; ++j)
            on_max_x = on_max_x && std::abs(double(mesh.its.vertices[mesh.its.indices[i][j]].x()) - max_x) < EPSILON;
        if (on_max_x)
            selector.set_facet(i, state);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
}

double layer_filament_area_mm2(const PrintObject &object, size_t layer_idx, int filament_id)
{
    double area = 0.;
    for (const LayerRegion *region : object.get_layer(int(layer_idx))->regions())
        if (region->region().config().wall_filament.value == filament_id)
            for (const Surface &s : region->slices.surfaces)
                area += s.area();
    return area * SCALING_FACTOR * SCALING_FACTOR;
}

double layer_filament_x_span_mm(const PrintObject &object, size_t layer_idx, int filament_id)
{
    BoundingBox bb;
    for (const LayerRegion *region : object.get_layer(int(layer_idx))->regions())
        if (region->region().config().wall_filament.value == filament_id && !region->slices.empty())
            bb.merge(get_extents(region->slices.surfaces));
    return bb.defined ? unscale<double>(bb.size().x()) : 0.;
}

} // namespace

TEST_CASE("Paint depth percentage limits side paint penetration with a minimum wall line floor", "[MultiMaterialSegmentation]")
{
    {
        const PrintConfigDef &def = print_config_def;
        const ConfigOptionDef *depth_def  = def.get("mmu_segmented_region_depth_percent");
        const ConfigOptionDef *walls_def  = def.get("mmu_segmented_region_min_walls");
        const ConfigOptionDef *smooth_def = def.get("mmu_segmented_region_smooth_transition");
        REQUIRE(depth_def != nullptr);
        REQUIRE(walls_def != nullptr);
        REQUIRE(smooth_def != nullptr);
        CHECK(depth_def->mode == comSimple);
        CHECK(walls_def->mode == comSimple);
        CHECK(smooth_def->mode == comSimple);
        CHECK(depth_def->get_default_value<ConfigOptionPercent>()->value == 100.);
        CHECK(walls_def->get_default_value<ConfigOptionInt>()->value == 2);
        CHECK(smooth_def->get_default_value<ConfigOptionBool>()->value == true);
    }

    // A 20x20x4 mm cube has an inscribed half-width of 10 mm and 20 layers at 0.2 mm layer height.
    // With 0.4 mm nozzle (outer wall 0.42 mm, inner wall 0.45 mm), 2 wall lines ≈ 0.82 mm and 6 wall lines ≈ 2.45 mm.
    struct Case {
        int    depth_percent;
        int    min_walls;
        double expected_min_mm;
        double expected_max_mm;
    };
    const std::vector<Case> cases = {
        {100, 6, 9.85, 10.15}, // Default 100% reaches center
        {50,  6, 4.85,  5.15}, // 50% of 10 mm = 5 mm
        {0,   6, 2.25,  2.65}, // 0% floors at 6 wall lines (3 closed loops)
        {0,   2, 0.70,  0.98}, // 0% floors at 2 wall lines (1 closed loop)
        {0,   5, 2.25,  2.65}, // Odd value normalizes upward to even 6
    };

    for (const Case &c : cases) {
        INFO("depth_percent=" << c.depth_percent << " min_walls=" << c.min_walls);
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"mmu_segmented_region_depth_percent", std::to_string(c.depth_percent)},
            {"mmu_segmented_region_min_walls", std::to_string(c.min_walls)},
            {"mmu_segmented_region_smooth_transition", "0"},
        });

        Print        print;
        Model        model;
        ModelObject *mo = model.add_object();
        ModelVolume *mv = mo->add_volume(make_cube(20., 20., 4.));
        paint_max_x_side(*mv);
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);

        const double span_mm = layer_filament_x_span_mm(object, 10, 2);
        CHECK(span_mm >= c.expected_min_mm);
        CHECK(span_mm <= c.expected_max_mm);
        if (c.depth_percent < 100)
            CHECK(layer_filament_area_mm2(object, 10, 1) > 250.0);
    }
}

TEST_CASE("Legacy mmu_segmented_region_max_width remains active at 100% depth and yields to percentage depth below 100%", "[MultiMaterialSegmentation]")
{
    struct Case {
        int    depth_percent;
        double max_width_mm;
        double expected_mm;
    };
    const std::vector<Case> cases = {
        {100, 2.0, 2.0}, // Legacy behavior preserved at 100% default
        {50,  2.0, 5.0}, // Percentage depth takes precedence below 100%
    };

    for (const Case &c : cases) {
        INFO("depth_percent=" << c.depth_percent << " max_width_mm=" << c.max_width_mm);
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"mmu_segmented_region_max_width", std::to_string(c.max_width_mm)},
            {"mmu_segmented_region_depth_percent", std::to_string(c.depth_percent)},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "0"},
        });

        Print        print;
        Model        model;
        ModelObject *mo = model.add_object();
        ModelVolume *mv = mo->add_volume(make_cube(20., 20., 4.));
        paint_max_x_side(*mv);
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);
        CHECK(layer_filament_x_span_mm(object, 10, 2) == Approx(c.expected_mm).margin(0.15));
    }
}

TEST_CASE("Fully painted layers omit hidden base core without smoothing and taper smoothly to zero with dome smoothing", "[MultiMaterialSegmentation]")
{
    // 20x20x16 mm box split at z = 8 mm (80 layers at 0.2 mm):
    // lower half (z in [0, 8]): all 4 side walls painted with filament 2 (fully painted outer contour)
    // upper half (z in [8, 16]): only +X side wall painted with filament 2 (exposes base filament 1)
    for (const bool smooth : {false, true}) {
        INFO("smooth=" << smooth);
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", smooth ? "1" : "0"},
        });

        Print        print;
        Model        model;
        ModelObject *mo     = model.add_object();
        ModelVolume *volume = mo->add_volume(make_z_split_box(20.f, 20.f, 16.f, 8.f));
        const TriangleMesh &mesh  = volume->mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        const double        max_x = bbox.max.x();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            bool   on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z    = std::min(min_z, double(v.z()));
                max_z    = std::max(max_z, double(v.z()));
                on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
            }
            if (max_z - min_z < EPSILON)
                continue; // Skip horizontal top/bottom caps.
            if (max_z <= z_mid + EPSILON)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
            else if (on_max_x)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 80);

        CHECK(layer_filament_area_mm2(object, 60, 1) > 300.0);
        CHECK(layer_filament_x_span_mm(object, 60, 2) == Approx(2.0).margin(0.2));

        if (!smooth) {
            CHECK(layer_filament_area_mm2(object, 38, 1) == 0.0);
            CHECK(layer_filament_area_mm2(object, 20, 1) == 0.0);
            CHECK(layer_filament_area_mm2(object, 5,  1) == 0.0);
        } else {
            const double area_near = layer_filament_area_mm2(object, 38, 1);
            const double area_mid  = layer_filament_area_mm2(object, 30, 1);
            const double area_deep = layer_filament_area_mm2(object, 5,  1);
            CHECK(area_near > 100.0);
            CHECK(area_mid > 0.0);
            CHECK(area_mid < area_near);
            CHECK(area_deep == 0.0);
        }
    }
}

TEST_CASE("Smooth paint depth transition ramps side paint depth gradually at a painted band edge", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = make_multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "60"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
    });

    Print        print;
    Model        model;
    ModelObject *mo     = model.add_object();
    ModelVolume *volume = mo->add_volume(make_z_split_box(20.f, 20.f, 12.f, 6.f));
    const TriangleMesh &mesh  = volume->mesh();
    const BoundingBoxf3 bbox  = mesh.bounding_box();
    const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
    const double        max_x = bbox.max.x();
    TriangleSelector    selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        bool   on_max_x = true;
        for (int j = 0; j < 3; ++j) {
            const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
            min_z    = std::min(min_z, double(v.z()));
            max_z    = std::max(max_z, double(v.z()));
            on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
        }
        if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON && on_max_x)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 60);

    const double span_edge = layer_filament_x_span_mm(object, 31, 2);
    const double span_mid  = layer_filament_x_span_mm(object, 37, 2);
    const double span_far  = layer_filament_x_span_mm(object, 50, 2);
    CHECK(span_edge >= 0.7);
    CHECK(span_edge < 2.0);
    CHECK(span_mid > span_edge);
    CHECK(span_mid < span_far);
    CHECK(span_far == Approx(6.0).margin(0.2));
}

TEST_CASE("Paint depth percentage respects negative volume cutouts", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = make_multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"mmu_segmented_region_depth_percent", "20"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "0"},
    });

    Print        print;
    Model        model;
    ModelObject *mo     = model.add_object();
    ModelVolume *volume = mo->add_volume(make_cube(20., 20., 4.));
    paint_max_x_side(*volume);

    // Punch a 6x6 mm vertical hole through the center (leaving 7 mm thick walls, inscribed radius ~3.5 mm).
    // add_volume() centers each volume's geometry around origin and shifts its offset to its bbox center (10, 10, 2).
    ModelVolume *neg = mo->add_volume(make_cube(6., 6., 6.), ModelVolumeType::NEGATIVE_VOLUME);
    neg->set_offset(Vec3d(10., 10., 2.));

    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    // Verify the 6x6 mm negative volume actually carved a hole at layer 10 (400 - 36 = 364 mm^2).
    const double total_area_mm2 = layer_filament_area_mm2(object, 10, 1) + layer_filament_area_mm2(object, 10, 2);
    REQUIRE(total_area_mm2 == Approx(364.0).margin(2.0));

    // Paint depth 20% of the 20x20 outer body (R_max = 10 mm) gives a clean 2.0 mm band on the painted +X side,
    // with no phantom painted ring left around the unpainted interior negative-volume cavity.
    const double span_mm = layer_filament_x_span_mm(object, 10, 2);
    CHECK(span_mm == Approx(2.0).margin(0.2));
    CHECK(layer_filament_area_mm2(object, 10, 1) > 320.0);
}

TEST_CASE("Vertically adjacent painted colors smooth independently to d_min at their seam while preserving zero-base fully painted stacks", "[MultiMaterialSegmentation]")
{
    // Part A: 20x20x16 mm box split at z = 8 mm (80 layers at 0.2 mm).
    // +X side: lower half (z <= 8) painted Extruder3, upper half (z >= 8) painted Extruder2; other sides unpainted base (Extruder1).
    {
        DynamicPrintConfig config = make_multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "60"},
            {"mmu_segmented_region_min_walls", "6"},
            {"mmu_segmented_region_smooth_transition", "1"},
        });

        Print        print;
        Model        model;
        ModelObject *mo     = model.add_object();
        ModelVolume *volume = mo->add_volume(make_z_split_box(20.f, 20.f, 16.f, 8.f));
        const TriangleMesh &mesh  = volume->mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        const double        max_x = bbox.max.x();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            bool   on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z    = std::min(min_z, double(v.z()));
                max_z    = std::max(max_z, double(v.z()));
                on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
            }
            if (max_z - min_z < EPSILON || !on_max_x)
                continue;
            selector.set_facet(i, (max_z <= z_mid + EPSILON) ? EnforcerBlockerType::Extruder3 : EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 80);

        const double g_far  = layer_filament_x_span_mm(object, 15, 3);
        const double g_mid  = layer_filament_x_span_mm(object, 35, 3);
        const double g_seam = layer_filament_x_span_mm(object, 39, 3);
        CHECK(g_far == Approx(6.0).margin(0.25));
        CHECK(g_seam >= 2.25);
        CHECK(g_seam <= 2.85);
        CHECK(g_mid > g_seam);
        CHECK(g_mid < g_far);

        const double y_seam = layer_filament_x_span_mm(object, 40, 2);
        const double y_mid  = layer_filament_x_span_mm(object, 44, 2);
        const double y_far  = layer_filament_x_span_mm(object, 65, 2);
        CHECK(y_seam >= 2.25);
        CHECK(y_seam <= 2.85);
        CHECK(y_mid > y_seam);
        CHECK(y_mid < y_far);
        CHECK(y_far == Approx(6.0).margin(0.25));

        CHECK(layer_filament_area_mm2(object, 39, 1) > layer_filament_area_mm2(object, 15, 1) + 25.0);
        CHECK(layer_filament_area_mm2(object, 40, 1) > layer_filament_area_mm2(object, 65, 1) + 25.0);
    }

    // Part B: Purely 2-color fully painted stack (no base filament anywhere) must not inject phantom base filament.
    {
        DynamicPrintConfig config = make_multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "40"},
            {"mmu_segmented_region_min_walls", "6"},
            {"mmu_segmented_region_smooth_transition", "1"},
        });

        Print        print;
        Model        model;
        ModelObject *mo     = model.add_object();
        ModelVolume *volume = mo->add_volume(make_z_split_box(20.f, 20.f, 16.f, 8.f));
        const TriangleMesh &mesh  = volume->mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z = std::min(min_z, double(v.z()));
                max_z = std::max(max_z, double(v.z()));
            }
            if (max_z - min_z < EPSILON)
                continue;
            selector.set_facet(i, (max_z <= z_mid + EPSILON) ? EnforcerBlockerType::Extruder3 : EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 80);

        CHECK(layer_filament_area_mm2(object, 15, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 39, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 40, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 65, 1) == 0.0);
    }
}

TEST_CASE("Smooth paint depth transition clips wider source core to contracted neighbor at geometry steps", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = make_multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "25"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
    });

    TriangleMesh lower = make_cube(40., 40., 8.);
    lower.translate(-20.f, -20.f, 0.f);
    TriangleMesh upper = make_cube(24., 24., 8.);
    upper.translate(-12.f, -12.f, 8.f);

    Print        print;
    Model        model;
    ModelObject *mo    = model.add_object();
    ModelVolume *v_low = mo->add_volume(lower);
    ModelVolume *v_up  = mo->add_volume(upper);

    auto paint_pos_x = [](ModelVolume &vol, double target_x) {
        const TriangleMesh &mesh = vol.mesh();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            bool on_face = true;
            for (int j = 0; j < 3; ++j)
                on_face = on_face && std::abs(double(mesh.its.vertices[mesh.its.indices[i][j]].x()) - target_x) < EPSILON;
            if (on_face)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(vol.mmu_segmentation_facets.set(selector));
    };
    paint_pos_x(*v_low, 20.0);
    paint_pos_x(*v_up, 12.0);

    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 80);

    const double span_step = layer_filament_x_span_mm(object, 40, 2);
    const double span_mid  = layer_filament_x_span_mm(object, 42, 2);
    const double span_up   = layer_filament_x_span_mm(object, 48, 2);
    CHECK(span_step >= 0.70);
    CHECK(span_step <= 1.35);
    CHECK(span_mid > span_step + 0.10);
    CHECK(span_mid < span_up);
    CHECK(span_up == Approx(3.0).margin(0.25));
}

TEST_CASE("Paint base filament overrides interior base color for painted models and dedicated filler slots", "[MultiMaterialSegmentation]")
{
    {
        const ConfigOptionDef *def = print_config_def.get("mmu_segmented_region_base_filament");
        REQUIRE(def != nullptr);
        CHECK(def->mode == comSimple);
        CHECK(def->default_value->getInt() == 0);
    }

    // Part A: Object default filament is Extruder 1, upper half +X painted Extruder 2, lower half unpainted Extruder 1.
    // Setting mmu_segmented_region_base_filament = 2 turns Extruder 2 into the interior base on the upper half
    // while dome-tapering cleanly into the unpainted Extruder 1 lower half.
    {
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"mmu_segmented_region_base_filament", "2"},
        });

        Print        print;
        Model        model;
        ModelObject *mo     = model.add_object();
        ModelVolume *volume = mo->add_volume(make_z_split_box(20.f, 20.f, 12.f, 6.f));
        const TriangleMesh &mesh  = volume->mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        const double        max_x = bbox.max.x();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            bool   on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z    = std::min(min_z, double(v.z()));
                max_z    = std::max(max_z, double(v.z()));
                on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
            }
            if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON && on_max_x)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        const double upper_ext2 = layer_filament_area_mm2(object, 45, 2);
        const double upper_ext1 = layer_filament_area_mm2(object, 45, 1);
        const double seam_ext2  = layer_filament_area_mm2(object, 28, 2);
        const double deep_ext2  = layer_filament_area_mm2(object, 5, 2);

        CHECK(upper_ext2 > 260.0);
        CHECK(upper_ext1 > 60.0);
        CHECK(upper_ext1 < 140.0);
        CHECK(seam_ext2 > 50.0);
        CHECK(seam_ext2 < upper_ext2);
        CHECK(deep_ext2 == 0.0);
    }

    // Part B: Dedicated internal filler slot (Extruder 3 not painted on any facet) fills interior core safely.
    {
        DynamicPrintConfig config = make_multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "0"},
            {"mmu_segmented_region_base_filament", "3"},
        });

        Print        print;
        Model        model;
        ModelObject *mo     = model.add_object();
        ModelVolume *volume = mo->add_volume(make_cube(20., 20., 4.));
        paint_max_x_side(*volume);
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);

        const double core_ext3 = layer_filament_area_mm2(object, 10, 3);
        const double rim_ext1  = layer_filament_area_mm2(object, 10, 1);
        const double rim_ext2  = layer_filament_area_mm2(object, 10, 2);
        CHECK(core_ext3 > 220.0);
        CHECK(rim_ext1 > 50.0);
        CHECK(rim_ext2 > 25.0);
        CHECK(rim_ext2 < 60.0);
    }
}

TEST_CASE("Smooth paint depth transition bevels below top penetration layers at a step without adding swaps under unpainted top caps", "[MultiMaterialSegmentation]")
{
    auto slice_step = [](bool smooth) {
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", smooth ? "1" : "0"},
        });

        TriangleMesh lower = make_cube(20., 20., 8.);
        TriangleMesh upper = make_cube(10., 20., 4.);
        const auto   lbb   = lower.bounding_box();
        const auto   ubb   = upper.bounding_box();
        upper.translate(float(lbb.min.x() - ubb.min.x()), float(lbb.min.y() - ubb.min.y()), float(lbb.max.z() - ubb.min.z()));

        Print        print;
        Model        model;
        ModelObject *mo    = model.add_object();
        ModelVolume *v_low = mo->add_volume(lower);
        mo->add_volume(upper);

        const TriangleMesh &m   = v_low->mesh();
        const auto          mbb = m.bounding_box();
        TriangleSelector selector(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_max_x     = true;
            bool on_top_ledge = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_max_x     = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                on_top_ledge = on_top_ledge && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
            }
            if (on_max_x || on_top_ledge)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_low->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);
        return std::array<double, 4>{
            layer_filament_x_span_mm(object, 37, 2),
            layer_filament_x_span_mm(object, 36, 2),
            layer_filament_x_span_mm(object, 26, 2),
            layer_filament_x_span_mm(object, 5, 2)
        };
    };

    const auto off = slice_step(false);
    const auto on  = slice_step(true);
    CHECK(off[0] >= 9.5);
    CHECK(on[0]  >= 9.5);
    CHECK(off[1] < 1.2);
    CHECK(on[1]  > 8.0);
    CHECK(on[2]  < on[1]);
    CHECK(on[2]  > 2.5);
    CHECK(on[3]  < 1.2);

    // Part B: Flat top-painted cube with NO side paint below must NOT inject Extruder 2 below top penetration layers.
    {
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
        });
        Print        print;
        Model        model;
        ModelObject *mo  = model.add_object();
        ModelVolume *vol = mo->add_volume(make_cube(20., 20., 4.));
        const TriangleMesh &m = vol->mesh();
        const double max_z = m.bounding_box().max.z();
        TriangleSelector selector(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_top = true;
            for (int j = 0; j < 3; ++j)
                on_top = on_top && std::abs(double(m.its.vertices[m.its.indices[i][j]].z()) - max_z) < EPSILON;
            if (on_top)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(vol->mmu_segmentation_facets.set(selector));
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);
        CHECK(layer_filament_area_mm2(object, 17, 2) > 250.0);
        CHECK(layer_filament_area_mm2(object, 15, 2) == 0.0);
    }

    // Part C: Continuous same-color step (upper max_x wall + horizontal step ledge + lower max_x wall all painted Extruder 2):
    {
        DynamicPrintConfig config = make_multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "30"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
        });

        TriangleMesh lower = make_cube(20., 20., 8.);
        TriangleMesh upper = make_cube(10., 20., 4.);
        const auto   lbb   = lower.bounding_box();
        const auto   ubb   = upper.bounding_box();
        upper.translate(float(lbb.min.x() - ubb.min.x()), float(lbb.min.y() - ubb.min.y()), float(lbb.max.z() - ubb.min.z()));

        Print        print;
        Model        model;
        ModelObject *mo    = model.add_object();
        ModelVolume *v_low = mo->add_volume(lower);
        ModelVolume *v_up  = mo->add_volume(upper);

        {
            const TriangleMesh &m = v_low->mesh();
            const auto mbb = m.bounding_box();
            TriangleSelector sel(m);
            for (int i = 0; i < int(m.its.indices.size()); ++i) {
                bool on_max_x = true, on_top = true;
                for (int j = 0; j < 3; ++j) {
                    const auto &v = m.its.vertices[m.its.indices[i][j]];
                    on_max_x = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                    on_top   = on_top   && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
                }
                if (on_max_x || on_top)
                    sel.set_facet(i, EnforcerBlockerType::Extruder2);
            }
            REQUIRE(v_low->mmu_segmentation_facets.set(sel));
        }
        paint_max_x_side(*v_up);
        mo->add_instance();
        mo->ensure_on_bed();
        print.apply(model, config);

        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        const double up_mid   = layer_filament_x_span_mm(object, 50, 2);
        const double up_step  = layer_filament_x_span_mm(object, 40, 2);
        const double step_top = layer_filament_x_span_mm(object, 39, 2);
        const double low_mid  = layer_filament_x_span_mm(object, 5, 2);
        CHECK(up_mid   > 1.35);
        CHECK(up_step  >= up_mid - 0.10);
        CHECK(step_top > 11.2);
        CHECK(low_mid  < 3.5);
    }
}

TEST_CASE("Local MAT paint depth preserves base core across thin necks of wide dumbbells", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = make_multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "30"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "0"},
    });

    TriangleMesh left_lobe  = make_cube(20., 20., 4.);
    left_lobe.translate(-25.f, -10.f, 0.f);
    TriangleMesh neck       = make_cube(14., 4., 4.);
    neck.translate(-7.f, -2.f, 0.f);
    TriangleMesh right_lobe = make_cube(20., 20., 4.);
    right_lobe.translate(5.f, -10.f, 0.f);

    Print        print;
    Model        model;
    ModelObject *mo      = model.add_object();
    mo->add_volume(left_lobe);
    ModelVolume *v_neck  = mo->add_volume(neck);
    ModelVolume *v_right = mo->add_volume(right_lobe);

    {
        const TriangleMesh &m   = v_neck->mesh();
        const auto          mbb = m.bounding_box();
        TriangleSelector    sel(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_min_y = true, on_max_y = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_min_y = on_min_y && std::abs(double(v.y()) - mbb.min.y()) < EPSILON;
                on_max_y = on_max_y && std::abs(double(v.y()) - mbb.max.y()) < EPSILON;
            }
            if (on_min_y || on_max_y)
                sel.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_neck->mmu_segmentation_facets.set(sel));
    }
    paint_max_x_side(*v_right);
    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    const Layer *layer = object.get_layer(10);
    REQUIRE(layer != nullptr);
    const ExPolygon neck_probe(Polygon({
        Point(scale_(-4.0), scale_(-2.5)),
        Point(scale_( 4.0), scale_(-2.5)),
        Point(scale_( 4.0), scale_( 2.5)),
        Point(scale_(-4.0), scale_( 2.5)),
    }));
    double neck_base_area_mm2 = 0.0;
    double right_paint_min_x  = 1e9;
    double right_paint_max_x  = -1e9;
    for (const LayerRegion *lr : layer->regions()) {
        const int fid = lr->region().config().wall_filament.value;
        for (const Surface &s : lr->slices.surfaces) {
            if (fid == 1) {
                for (const ExPolygon &ex : intersection_ex(s.expolygon, neck_probe))
                    neck_base_area_mm2 += ex.area() * SCALING_FACTOR * SCALING_FACTOR;
            } else if (fid == 2) {
                const BoundingBox bb = get_extents(s.expolygon);
                if (unscale<double>(bb.max.x()) > 15.0) {
                    right_paint_min_x = std::min(right_paint_min_x, unscale<double>(bb.min.x()));
                    right_paint_max_x = std::max(right_paint_max_x, unscale<double>(bb.max.x()));
                }
            }
        }
    }
    CHECK(neck_base_area_mm2 > 12.0);
    const double right_lobe_paint_depth = right_paint_max_x - right_paint_min_x;
    CHECK(right_lobe_paint_depth > 2.5);
    CHECK(right_lobe_paint_depth < 3.6);
}

TEST_CASE("Pure layer-count smoothing cap limits full-paint dome height to 32 layers", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = make_multifilament_config(2, {
        {"layer_height", "0.08"},
        {"initial_layer_print_height", "0.08"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "15"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
    });

    Print        print;
    Model        model;
    ModelObject *mo  = model.add_object();
    ModelVolume *vol = mo->add_volume(make_z_split_box(40.f, 40.f, 12.f, 6.f));
    const TriangleMesh &m = vol->mesh();
    const auto mbb = m.bounding_box();
    const double z_mid = 0.5 * (mbb.min.z() + mbb.max.z());
    TriangleSelector sel(m);
    for (int i = 0; i < int(m.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        for (int j = 0; j < 3; ++j) {
            const double vz = double(m.its.vertices[m.its.indices[i][j]].z());
            min_z = std::min(min_z, vz);
            max_z = std::max(max_z, vz);
        }
        if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON)
            sel.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(vol->mmu_segmentation_facets.set(sel));
    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 150);

    CHECK(layer_filament_area_mm2(object, 80, 1) > 400.0);
    CHECK(layer_filament_area_mm2(object, 110, 1) == 0.0);
}
