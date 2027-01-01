// Modifiers which only change printing speeds must not cut the walls of the object into separate islands.
// See GitHub #13803.
#include <catch2/catch.hpp>

#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include <boost/filesystem.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/ClipperUtils.hpp"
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

void set_option(ModelConfigObject &config, const std::string &key, const std::string &value)
{
    ConfigSubstitutionContext context(ForwardCompatibilitySubstitutionRule::Disable);
    config.set_deserialize(key, value, context);
}

constexpr double BAR_X = 40., BAR_Y = 20., BAR_Z = 3.;
// The modifier crosses the bar completely in Y and Z.
constexpr double MOD_MIN_X = 15., MOD_MAX_X = 25.;

struct ModifierSlicing
{
    Model              model;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    Print              print;
    ModelVolume       *modifier = nullptr;

    ModifierSlicing(ConfigItems items, const std::function<void(ModelConfigObject &)> &setup_modifier)
    {
        config.set_deserialize_strict({
            { "layer_height", 0.2 },
            { "initial_layer_print_height", 0.2 },
            { "wall_loops", 2 },
            { "sparse_infill_density", "15%" },
            { "outer_wall_speed", "200" },
            { "inner_wall_speed", "300" },
            { "gap_infill_speed", "250" },
            { "small_perimeter_threshold", "0" },
            { "skirt_loops", 0 },
            { "brim_type", "no_brim" },
            { "enable_prime_tower", 0 },
            { "enable_arc_fitting", 0 },
            { "filament_max_volumetric_speed", "1000" },
            { "slow_down_for_layer_cooling", "0" },
            { "smooth_speed_discontinuity_area", 0 },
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
        object->name        = "bar.stl";
        object->add_volume(make_cube(BAR_X, BAR_Y, BAR_Z));
        if (setup_modifier) {
            TriangleMesh mesh = make_cube(MOD_MAX_X - MOD_MIN_X, BAR_Y + 10., BAR_Z + 10.);
            mesh.translate(float(MOD_MIN_X), -5.f, -5.f);
            modifier = object->add_volume(std::move(mesh), ModelVolumeType::PARAMETER_MODIFIER);
            setup_modifier(modifier->config);
        }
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
    }

    const Layer &middle_layer() const
    {
        const PrintObject &object = *print.objects().front();
        return *object.layers()[object.layers().size() / 2];
    }

    // Distinct outer wall speeds in mm/s, inside and outside of the X range of the modifier, read back from G-code.
    // Moves starting or ending within 0.1 mm of the modifier boundary are attributed by their center.
    std::pair<std::set<int>, std::set<int>> gcode_wall_speeds(const std::string &feature)
    {
        const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("%%%%%%%%.gcode");
        GCodeProcessorResult result;
        print.export_gcode(path.string(), &result, nullptr);
        std::ifstream in(path.string());
        std::string   line, role;
        double        x = 0., f = 0., z = 0.;
        struct Move { double x0, x1, f; };
        std::vector<Move> moves;
        while (std::getline(in, line)) {
            if (line.find("; FEATURE: ") == 0) role = line.substr(11);
            if (line.find("G1 ") != 0) continue;
            std::istringstream words(line.substr(0, line.find(';')));
            std::string        word;
            double             x0 = x, e = 0.;
            bool               moved = false;
            while (words >> word) {
                const double value = std::atof(word.c_str() + 1);
                switch (word.front()) {
                case 'X': x = value; moved = true; break;
                case 'Y': moved = true; break;
                case 'Z': z = value; break;
                case 'E': e = value; break;
                case 'F': f = value; break;
                default: break;
                }
            }
            // Skip the first layer, it has a speed of its own.
            if (moved && e > 0. && z > 0.3 && role == feature)
                moves.push_back({ x0, x, f });
        }
        in.close();
        boost::filesystem::remove(path);
        std::pair<std::set<int>, std::set<int>> out;
        for (const Move &move : moves) {
            const double center = 0.5 * (move.x0 + move.x1);
            (center > MOD_MIN_X && center < MOD_MAX_X ? out.first : out.second).insert(int(std::lround(move.f / 60.)));
        }
        return out;
    }
};

struct WallStats
{
    size_t outer_loops  = 0;
    double outer_length = 0.;
    // Outer walls crossing the bar in the Y direction next to a side of the modifier.
    bool   wall_along_modifier = false;
    bool   continuous          = true;
};

WallStats wall_stats(const Layer &layer)
{
    WallStats stats;
    BoundingBox bbox = get_extents(layer.lslices);
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
            if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(entity)) {
                for (size_t i = 0; i < loop->paths.size(); ++i)
                    if (loop->paths[i].last_point() != loop->paths[(i + 1) % loop->paths.size()].first_point())
                        stats.continuous = false;
            }
            if (entity->role() != erExternalPerimeter) continue;
            ++stats.outer_loops;
            stats.outer_length += unscale<double>(entity->length());
            for (const Line &line : entity->as_polyline().lines()) {
                const double x = unscale<double>((line.a.x() + line.b.x()) / 2 - bbox.min.x());
                if (std::abs(line.a.x() - line.b.x()) < scaled<coord_t>(0.01) && line.length() > scaled<double>(5.) && x > 5. && x < BAR_X - 5.)
                    stats.wall_along_modifier = true;
            }
        }
    return stats;
}

void slow_down(ModelConfigObject &config)
{
    set_option(config, "outer_wall_speed", "30");
    set_option(config, "inner_wall_speed", "40");
}

} // namespace

TEST_CASE("Speed modifier does not add walls", "[ModifierWalls]")
{
    const std::string wall_generator = GENERATE(as<std::string>{}, "classic", "arachne");
    CAPTURE(wall_generator);
    const ConfigItems items = { { "wall_generator", wall_generator } };

    ModifierSlicing plain(items, nullptr);
    ModifierSlicing slowed(items, slow_down);
    const WallStats expected = wall_stats(plain.middle_layer());
    const WallStats actual   = wall_stats(slowed.middle_layer());

    CHECK(expected.outer_loops == 1);
    CHECK(actual.outer_loops == expected.outer_loops);
    CHECK(actual.outer_length == Approx(expected.outer_length).margin(0.05));
    CHECK_FALSE(actual.wall_along_modifier);
    CHECK(actual.continuous);
}

TEST_CASE("Speed modifier still sets the wall speeds", "[ModifierWalls]")
{
    const std::string wall_generator = GENERATE(as<std::string>{}, "classic", "arachne");
    CAPTURE(wall_generator);

    ModifierSlicing slowed({ { "wall_generator", wall_generator } }, slow_down);
    const auto [outer_in, outer_out] = slowed.gcode_wall_speeds("Outer wall");
    CHECK(outer_in == std::set<int>{ 30 });
    CHECK(outer_out == std::set<int>{ 200 });
    const auto [inner_in, inner_out] = slowed.gcode_wall_speeds("Inner wall");
    CHECK(inner_in == std::set<int>{ 40 });
    CHECK(inner_out == std::set<int>{ 300 });
}

TEST_CASE("Seam inside of a wall segment keeps the modifier speed", "[ModifierWalls]")
{
    const std::string wall_generator = GENERATE(as<std::string>{}, "classic", "arachne");
    CAPTURE(wall_generator);

    // A random seam splits the walls anywhere, not only at their corners.
    ModifierSlicing slowed({ { "wall_generator", wall_generator }, { "seam_position", "random" } }, slow_down);
    const auto [outer_in, outer_out] = slowed.gcode_wall_speeds("Outer wall");
    CHECK(outer_in == std::set<int>{ 30 });
    CHECK(outer_out == std::set<int>{ 200 });
}

TEST_CASE("Walls follow a later change of the modifier speed", "[ModifierWalls]")
{
    // The sparse infill density keeps the modifier a region of its own while the speeds are equal.
    ModifierSlicing slicing({}, [](ModelConfigObject &config) { set_option(config, "sparse_infill_density", "40%"); });
    CHECK(slicing.gcode_wall_speeds("Outer wall").first == std::set<int>{ 200 });

    set_option(slicing.modifier->config, "outer_wall_speed", "30");
    slicing.process();
    CHECK(wall_stats(slicing.middle_layer()).outer_loops == 1);
    auto speeds = slicing.gcode_wall_speeds("Outer wall");
    CHECK(speeds.first == std::set<int>{ 30 });
    CHECK(speeds.second == std::set<int>{ 200 });

    set_option(slicing.modifier->config, "outer_wall_speed", "50");
    slicing.process();
    speeds = slicing.gcode_wall_speeds("Outer wall");
    CHECK(speeds.first == std::set<int>{ 50 });
    CHECK(speeds.second == std::set<int>{ 200 });
}

TEST_CASE("Small perimeter speed is resolved per modifier", "[ModifierWalls]")
{
    ModifierSlicing slicing({ { "small_perimeter_threshold", "100" }, { "small_perimeter_speed", "50%" } },
        [](ModelConfigObject &config) { set_option(config, "outer_wall_speed", "30"); });
    const auto [in, out] = slicing.gcode_wall_speeds("Outer wall");
    CHECK(in == std::set<int>{ 15 });
    CHECK(out == std::set<int>{ 100 });
}

TEST_CASE("Modifier changing the wall geometry keeps walls of its own", "[ModifierWalls]")
{
    ModifierSlicing more_walls({}, [](ModelConfigObject &config) { set_option(config, "wall_loops", "4"); });
    CHECK(wall_stats(more_walls.middle_layer()).outer_loops == 3);
    // Disabling the gap fill changes which gaps are filled, thus the walls cannot be shared.
    ModifierSlicing no_gap_fill({}, [](ModelConfigObject &config) { set_option(config, "gap_infill_speed", "0"); });
    CHECK(wall_stats(no_gap_fill.middle_layer()).outer_loops == 3);
}

TEST_CASE("Infill / wall overlap modifier does not add walls", "[ModifierWalls]")
{
    auto fill_area = [](const ModifierSlicing &slicing, bool inside) {
        const Layer      &layer = slicing.middle_layer();
        const BoundingBox bbox  = get_extents(layer.lslices);
        const Polygon     zone  = BoundingBox(Point(bbox.min.x() + scaled<coord_t>(MOD_MIN_X), bbox.min.y()),
                                              Point(bbox.min.x() + scaled<coord_t>(MOD_MAX_X), bbox.max.y())).polygon();
        double out = 0.;
        for (const LayerRegion *region : layer.regions())
            out += area(inside ? intersection_ex(region->fill_expolygons, ExPolygons{ ExPolygon(zone) }) : diff_ex(region->fill_expolygons, ExPolygons{ ExPolygon(zone) }));
        return out;
    };
    ModifierSlicing plain({}, nullptr);
    ModifierSlicing overlapped({}, [](ModelConfigObject &config) { set_option(config, "infill_wall_overlap", "45%"); });
    const WallStats walls = wall_stats(overlapped.middle_layer());
    CHECK(walls.outer_loops == 1);
    CHECK_FALSE(walls.wall_along_modifier);
    // The infill grows towards the walls inside of the modifier only.
    CHECK(fill_area(overlapped, true) > 1.001 * fill_area(plain, true));
    CHECK(fill_area(overlapped, false) == Approx(fill_area(plain, false)).epsilon(0.0001));
}
