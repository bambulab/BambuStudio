// Z contouring: top surfaces and walls below a slope follow the surface of the model.
#include <catch2/catch.hpp>

#include <cmath>
#include <fstream>
#include <functional>
#include <sstream>

#include <boost/filesystem.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

using ConfigItems = std::initializer_list<ConfigBase::SetDeserializeItem>;

constexpr double LAYER_HEIGHT = 0.2, MIN_Z = 0.05;
constexpr double WEDGE_X = 40., WEDGE_Y = 20., WEDGE_Z = 2.;
const double     WEDGE_SLOPE = std::tan(Geometry::deg2rad(8.));

double wedge_z(double x) { return WEDGE_Z + x * WEDGE_SLOPE; }

// A block with a sloped top.
TriangleMesh make_wedge()
{
    TriangleMesh mesh = make_cube(WEDGE_X, WEDGE_Y, 1.);
    indexed_triangle_set its = mesh.its;
    for (stl_vertex &v : its.vertices)
        if (v.z() > 0.5f)
            v.z() = float(wedge_z(v.x()));
    return TriangleMesh(std::move(its));
}

struct Move
{
    std::string role;
    Vec3d       from, to;
    double      e          = 0.;
    double      print_z    = 0.;
    double      layer_bottom = 0.;
    bool        contoured  = false;
    bool        travel     = false;
    double      length() const { return (to - from).head<2>().norm(); }
};

struct ContourSlicing
{
    Model                model;
    DynamicPrintConfig   config = DynamicPrintConfig::full_print_config();
    Print                print;
    GCodeProcessorResult result;
    std::string          gcode;
    std::vector<Move>    moves;

    ContourSlicing(ConfigItems items, const std::function<void(ModelObject &)> &setup)
    {
        config.set_deserialize_strict({
            { "layer_height", LAYER_HEIGHT }, { "initial_layer_print_height", LAYER_HEIGHT },
            { "zaa_enabled", 1 }, { "zaa_min_z", MIN_Z },
            { "skirt_loops", 0 }, { "brim_type", "no_brim" }, { "enable_prime_tower", 0 },
            { "sparse_infill_density", "15%" }, { "use_relative_e_distances", 1 }, { "slow_down_for_layer_cooling", "0" },
        });
        config.set_deserialize_strict(items);
        // Defaults of vectors of enums miss the names needed to export the config into G-code.
        for (const std::string &key : config.keys()) {
            const t_config_enum_values *names = print_config_def.get(key)->enum_keys_map;
            if (auto *enums = dynamic_cast<ConfigOptionEnumsGeneric *>(config.option(key)))
                enums->keys_map = names;
            else if (auto *enums = dynamic_cast<ConfigOptionEnumsGenericNullable *>(config.option(key)))
                enums->keys_map = names;
        }
        ModelObject *object = model.add_object();
        object->name        = "object.stl";
        setup(*object);
        if (object->instances.empty())
            object->add_instance();
        object->ensure_on_bed();
        print.set_status_silent();
        print.set_plate_origin(Vec3d::Zero());
        this->process();
    }

    void process()
    {
        print.auto_assign_extruders(model.objects.front());
        print.apply(model, config);
        print.process();
        this->read_gcode();
    }

    void read_gcode()
    {
        const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("%%%%%%%%.gcode");
        print.export_gcode(path.string(), &result, nullptr);
        std::ifstream     in(path.string());
        std::stringstream content;
        content << in.rdbuf();
        in.close();
        boost::filesystem::remove(path);
        gcode = content.str();
        moves.clear();

        std::istringstream lines(gcode);
        std::string        line;
        Move               state;
        Vec3d              pos = Vec3d::Zero();
        double             next_print_z = 0.;
        while (std::getline(lines, line)) {
            if (line.find("; FEATURE: ") == 0) state.role = line.substr(11);
            if (line.find("; Z_HEIGHT: ") == 0) next_print_z = std::atof(line.c_str() + 12);
            if (line == "; Z_CONTOUR_START") state.contoured = true;
            if (line == "; Z_CONTOUR_END") state.contoured = false;
            if (line.find("G1 ") != 0) continue;
            std::istringstream words(line.substr(0, line.find(';')));
            std::string        word;
            Move               move = state;
            move.from = pos;
            bool               has_e = false;
            while (words >> word) {
                const double value = std::atof(word.c_str() + 1);
                switch (word.front()) {
                case 'X': pos.x() = value; break;
                case 'Y': pos.y() = value; break;
                case 'Z': pos.z() = value; break;
                case 'E': move.e = value; has_e = true; break;
                default: break;
                }
            }
            move.to     = pos;
            move.travel = ! has_e || move.e <= 0.;
            // The nozzle stays at the top of the previous layer until the first extrusion.
            if (! move.travel && next_print_z != state.print_z) {
                state.layer_bottom = move.layer_bottom = state.print_z;
                state.print_z      = move.print_z      = next_print_z;
            }
            if (move.print_z > 0. && (move.to - move.from).norm() > 0.)
                moves.push_back(move);
        }
    }

    size_t contoured_count(const std::string &role = {}) const
    {
        return std::count_if(moves.begin(), moves.end(), [&](const Move &m) { return m.contoured && (role.empty() || m.role == role); });
    }
};

void add_wedge(ModelObject &object) { object.add_volume(make_wedge()); }

// The nozzle must neither be pressed into the layer below nor dragged through the current one.
void check_safe(const ContourSlicing &slicing, double lowest_ironing = 0.)
{
    size_t too_low = 0, too_high = 0, low_travel = 0, flat_moved = 0;
    for (const Move &m : slicing.moves) {
        if (! m.travel) {
            const double margin = m.role == "Ironing" ? lowest_ironing : MIN_Z;
            too_low += std::min(m.from.z(), m.to.z()) < m.layer_bottom + margin - 0.002;
            if (m.contoured)
                too_high += m.to.z() > m.print_z + (m.role == "Ironing" ? LAYER_HEIGHT : MIN_Z) + 0.002;
            else
                flat_moved += std::abs(m.from.z() - m.print_z) > 0.002 || std::abs(m.to.z() - m.print_z) > 0.002;
        } else if (! m.contoured && m.length() > 1.01)
            // The connections of monotonic lines without extrusion follow the surface as well.
            low_travel += std::min(m.from.z(), m.to.z()) < m.print_z - 0.002;
    }
    CHECK(too_low == 0);
    CHECK(too_high == 0);
    CHECK(low_travel == 0);
    CHECK(flat_moved == 0);
}

// Largest distance of the middle of the top of the contoured lines from the surface of the wedge, where the surface is reachable.
double wedge_error(const ContourSlicing &slicing, const std::string &role, double z_shift = 0.)
{
    double error = 0.;
    for (const Move &m : slicing.moves)
        if (m.contoured && ! m.travel && m.role == role && m.length() > 0.05)
            for (const Vec3d &p : { m.from, m.to }) {
                const double surface = wedge_z(std::abs(p.x())) + z_shift;
                if (surface < m.print_z + MIN_Z - 0.01 && surface > m.layer_bottom + MIN_Z + 0.01)
                    error = std::max(error, std::abs(surface - p.z()));
            }
    return error;
}

} // namespace

TEST_CASE("Z contouring is off by default", "[ZContouring]")
{
    CHECK_FALSE(DynamicPrintConfig::full_print_config().opt_bool("zaa_enabled"));
    ContourSlicing slicing({ { "zaa_enabled", 0 } }, add_wedge);
    CHECK(slicing.contoured_count() == 0);
    for (const Layer *layer : slicing.print.objects().front()->layers())
        CHECK(layer->slice_z == Approx(layer->print_z - 0.5 * layer->height));
    check_safe(slicing);
}

TEST_CASE("Top surface follows a slope", "[ZContouring]")
{
    const std::string wall_generator = GENERATE(as<std::string>{}, "classic", "arachne");
    CAPTURE(wall_generator);
    ContourSlicing slicing({ { "wall_generator", wall_generator } }, add_wedge);
    CHECK(slicing.contoured_count("Top surface") > 100);
    CHECK(slicing.contoured_count("Outer wall") > 10);
    CHECK(wedge_error(slicing, "Top surface") < 0.01);
    check_safe(slicing);

    // The flow is proportional to the height of the extrusion.
    double flat = 0.;
    for (const Move &m : slicing.moves)
        if (m.contoured && ! m.travel && m.role == "Top surface" && m.length() > 0.3) {
            const double height = 0.5 * (m.from.z() + m.to.z()) - m.layer_bottom;
            const double flow   = m.e / m.length() / height;
            if (flat == 0.) flat = flow;
            CHECK(flow == Approx(flat).epsilon(0.05));
        }

    // The preview has to keep the contoured moves in their layers.
    size_t contoured = 0;
    for (const GCodeProcessorResult::MoveVertex &move : slicing.result.moves)
        if (move.z_contoured) {
            ++ contoured;
            CHECK(std::abs(move.position.z() - move.print_z) < LAYER_HEIGHT);
        }
    CHECK(contoured > 100);
}

TEST_CASE("Gap fill does not stick out of a contoured surface", "[ZContouring]")
{
    // The round outline leaves small gaps between the top surface and the walls.
    constexpr double RADIUS = 25., CURVATURE = 130.;
    const auto dome_z = [](double r) { return 2. + std::sqrt(CURVATURE * CURVATURE - r * r) - std::sqrt(CURVATURE * CURVATURE - RADIUS * RADIUS); };
    ContourSlicing slicing({ { "only_one_wall_top", 1 }, { "top_surface_pattern", "monotonicline" } }, [&dome_z](ModelObject &object) {
        constexpr int RINGS = 50, SIDES = 180;
        indexed_triangle_set its;
        its.vertices = { Vec3f(0.f, 0.f, float(dome_z(0.))), Vec3f::Zero() };
        const auto vertex = [](int ring, int side) { return 2 + ring * SIDES + side % SIDES; };
        for (int ring = 0; ring <= RINGS; ++ ring) {
            // The last ring is the bottom one.
            const double r = RADIUS * std::min(ring + 1, RINGS) / RINGS;
            for (int side = 0; side < SIDES; ++ side) {
                const double a = 2. * PI * side / SIDES;
                its.vertices.emplace_back(float(r * std::cos(a)), float(r * std::sin(a)), ring == RINGS ? 0.f : float(dome_z(r)));
            }
        }
        for (int side = 0; side < SIDES; ++ side) {
            its.indices.emplace_back(0, vertex(0, side), vertex(0, side + 1));
            its.indices.emplace_back(1, vertex(RINGS, side + 1), vertex(RINGS, side));
            for (int ring = 0; ring < RINGS; ++ ring) {
                its.indices.emplace_back(vertex(ring, side), vertex(ring + 1, side), vertex(ring + 1, side + 1));
                its.indices.emplace_back(vertex(ring, side), vertex(ring + 1, side + 1), vertex(ring, side + 1));
            }
        }
        object.add_volume(TriangleMesh(std::move(its)));
    });
    BoundingBoxf bbox;
    for (const Move &m : slicing.moves)
        if (! m.travel)
            bbox.merge(Vec2d(m.to.head<2>()));
    size_t gap_fill = 0;
    double highest  = 0.;
    for (const Move &m : slicing.moves)
        if (! m.travel && m.role == "Gap infill" && m.print_z > 2.) {
            ++ gap_fill;
            for (const Vec3d &p : { m.from, m.to })
                highest = std::max(highest, p.z() - dome_z((p.head<2>() - bbox.center()).norm()));
        }
    CHECK(gap_fill > 10);
    CHECK(highest < 0.02);
    check_safe(slicing);
}

TEST_CASE("Z contouring with other features", "[ZContouring]")
{
    SECTION("raft") {
        ContourSlicing slicing({ { "raft_layers", 3 }, { "enable_support", 0 } }, add_wedge);
        const double z_min = slicing.print.objects().front()->slicing_parameters().object_print_z_min;
        CHECK(z_min > 0.5);
        CHECK(slicing.contoured_count("Top surface") > 100);
        CHECK(wedge_error(slicing, "Top surface", z_min) < 0.01);
    }
    SECTION("ironing") {
        ContourSlicing slicing({ { "ironing_type", "top" } }, add_wedge);
        CHECK(slicing.contoured_count("Ironing") > 100);
        CHECK(wedge_error(slicing, "Ironing") < 0.01);
        check_safe(slicing, -0.1);
    }
    SECTION("scarf seam") {
        ContourSlicing slicing({ { "override_filament_scarf_seam_setting", 1 }, { "seam_slope_type", "all" }, { "seam_slope_conditional", 0 } }, add_wedge);
        CHECK(slicing.contoured_count("Top surface") > 100);
        CHECK(wedge_error(slicing, "Top surface") < 0.01);
        for (const Move &m : slicing.moves)
            if (! m.travel)
                REQUIRE(m.to.z() > m.layer_bottom - 0.002);
    }
    SECTION("overlapping parts") {
        // The boundary of a part inside of another one is not a surface.
        ContourSlicing slicing({}, [](ModelObject &object) {
            add_wedge(object);
            TriangleMesh inner = make_wedge();
            inner.scale(Vec3f(0.5f, 0.5f, 0.5f));
            inner.translate(5.f, 5.f, 0.f);
            object.add_volume(std::move(inner));
        });
        CHECK(wedge_error(slicing, "Top surface") < 0.01);
        CHECK(slicing.contoured_count("Top surface") > 100);
        check_safe(slicing);
    }
    SECTION("mirrored instance") {
        ContourSlicing slicing({}, [](ModelObject &object) {
            add_wedge(object);
            object.add_instance()->set_mirror(Vec3d(-1., 1., 1.));
        });
        CHECK(slicing.contoured_count("Top surface") > 100);
        CHECK(wedge_error(slicing, "Top surface") < 0.01);
        check_safe(slicing);
    }
    SECTION("minimum height above the layer height") {
        ContourSlicing slicing({ { "zaa_min_z", 5. } }, add_wedge);
        for (const Move &m : slicing.moves)
            if (! m.travel)
                REQUIRE(m.to.z() > m.print_z - 0.002);
    }
    SECTION("modifier") {
        ContourSlicing slicing({ { "zaa_enabled", 0 } }, [](ModelObject &object) {
            add_wedge(object);
            TriangleMesh half = make_cube(WEDGE_X / 2., WEDGE_Y + 2., 20.);
            half.translate(0.f, -1.f, -1.f);
            ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Disable);
            object.add_volume(std::move(half), ModelVolumeType::PARAMETER_MODIFIER)->config.set_deserialize("zaa_enabled", "1", context);
        });
        CHECK(slicing.contoured_count("Top surface") > 50);
        CHECK(slicing.contoured_count("Outer wall") > 5);
        CHECK(wedge_error(slicing, "Top surface") < 0.01);
        check_safe(slicing);
        double max_x = 0.;
        for (const Move &m : slicing.moves)
            if (m.contoured && ! m.travel)
                max_x = std::max(max_x, m.to.x());
        CHECK(max_x < WEDGE_X / 2. + 0.5);
    }
}

TEST_CASE("Z contouring is updated by a change of its settings", "[ZContouring]")
{
    ContourSlicing slicing({}, add_wedge);
    const std::string contoured = slicing.gcode;
    slicing.config.set_deserialize_strict({ { "zaa_enabled", 0 } });
    slicing.process();
    CHECK(slicing.contoured_count() == 0);
    slicing.config.set_deserialize_strict({ { "zaa_enabled", 1 } });
    slicing.process();
    const size_t count = slicing.contoured_count("Top surface");
    CHECK(count > 100);
    // Only the infill is generated again, the walls keep their contours.
    slicing.config.set_deserialize_strict({ { "top_surface_density", "90%" } });
    slicing.process();
    CHECK(slicing.contoured_count("Outer wall") > 10);
    CHECK(slicing.contoured_count("Top surface") > 100);
    CHECK(wedge_error(slicing, "Top surface") < 0.01);
    check_safe(slicing);
}
