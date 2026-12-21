#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/PlatePrintConfig.hpp"
#include "slic3r/GUI/Selection.hpp"

#include <algorithm>

using namespace Slic3r;

static DynamicPrintConfig placement_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(2);
    config.set_key_value("filament_colour", new ConfigOptionStrings({"#E8DBB7", "#FF0000"}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PLA", "PLA"}));
    config.set_key_value("filament_diameter", new ConfigOptionFloats({1.75, 1.75}));
    config.set_key_value("filament_map", new ConfigOptionInts({1, 1}));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
    return config;
}

TEST_CASE("Appending a clipboard object observes sequential print height limits", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"print_sequence", "by object"},
        {"extruder_clearance_height_to_lid", 80},
        {"printable_height", 250}
    });
    Model model;
    auto* tall = model.add_object("Tall", "", TriangleMesh(its_make_cube(10, 10, 100)));
    tall->add_instance()->set_offset(Vec3d(20, 20, 0));
    tall->ensure_on_bed();

    Print print;
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());

    auto* short_object = model.add_object("Short", "", TriangleMesh(its_make_cube(10, 10, 5)));
    short_object->add_instance()->set_offset(Vec3d(160, 160, 0));
    short_object->ensure_on_bed();
    print.apply(model, config);
    CHECK(Print::sequential_print_clearance_valid(print).object != nullptr);
    CHECK_FALSE(print.validate().string.empty());
}

TEST_CASE("Spiral vase paste validation detects multiple regions with the same filament", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("spiral_mode", new ConfigOptionBool(true));
    Model model;
    auto* object = model.add_object("Modified vase", "", TriangleMesh(its_make_cube(20, 20, 10)));
    object->add_instance();
    auto* modifier = object->add_volume(TriangleMesh(its_make_cube(10, 10, 10)), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->config.set_key_value("outer_wall_speed", new ConfigOptionFloats({20}));
    object->ensure_on_bed();

    Print print;
    print.apply(model, config);
    REQUIRE(print.objects().size() == 1);
    CHECK(print.objects().front()->all_regions().size() > 1);
    const auto error = print.validate_spiral_vase_mode();
    CHECK_FALSE(error.string.empty());
    CHECK(error.opt_key == "spiral_mode");
}

TEST_CASE("Spiral vase clipboard placement checks settings only for selected printable instances", "[object_clipboard][placement]")
{
    PresetBundle bundle;
    bundle.filament_presets = {bundle.filaments.default_preset().name};
    auto& process = bundle.prints.get_edited_preset().config;
    process.set_key_value("spiral_mode", new ConfigOptionBool(true));
    process.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByLayer));
    process.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    for (const char* key : {"enable_prime_tower", "enable_support", "detect_thin_wall", "alternate_extra_wall", "periodic_modifier",
                           "z_direction_outwall_speed_continuous", "enable_wrapping_detection"})
        process.set_key_value(key, new ConfigOptionBool(false));
    process.set_key_value("enforce_support_layers", new ConfigOptionInt(0));

    Model existing, incoming;
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &existing);
    plate.set_index(0);
    plate.set_shape({{0, 0}, {256, 0}, {256, 256}, {0, 256}}, {}, {}, {}, Vec2d::Zero(), 0., 0.);

    auto* vase = incoming.add_object("Vase", "", TriangleMesh(its_make_cube(10, 10, 10)));
    auto* vase_instance = vase->add_instance();
    vase_instance->set_offset(Vec3d(20, 20, 0));
    auto* reference = incoming.add_object("Reference", "", TriangleMesh(its_make_cube(10, 10, 10)));
    reference->config.set_key_value("wall_loops", new ConfigOptionInt(2));
    auto* selected = reference->add_instance();
    selected->set_offset(Vec3d(70, 70, 0));
    auto* unselected = reference->add_instance();
    unselected->set_offset(Vec3d(120, 120, 0));
    REQUIRE(unselected->printable);

    const GUI::Selection::PasteObjects objects{{vase, {vase_instance}}, {reference, {selected}}};
    const auto plan = [&](std::string& error) {
        return GUI::Selection::object_model_paste_shift(objects, &plate, false, error, bundle, existing);
    };
    std::string error;
    SECTION("Disabled parent") {
        reference->printable = false;
        CHECK(plan(error).has_value());
        CHECK(error.empty());
    }
    SECTION("Disabled selected instance with an enabled unselected instance") {
        selected->printable = false;
        CHECK(plan(error).has_value());
        CHECK(error.empty());

        selected->set_offset(Vec3d(70, 70, 300));
        CHECK_FALSE(plan(error).has_value());
    }
    SECTION("Enabled parent and selected instance") {
        CHECK_FALSE(plan(error).has_value());
        CHECK(error.find("incompatible with spiral vase mode") != std::string::npos);
    }
    SECTION("Disabled parent already on the destination plate") {
        selected->printable = false;
        auto* existing_reference = existing.add_object("Existing reference", "", TriangleMesh(its_make_cube(10, 10, 10)));
        auto* existing_instance = existing_reference->add_instance();
        existing_instance->set_offset(Vec3d(120, 120, 0));
        REQUIRE(existing_instance->printable);
        REQUIRE(plate.add_instance(0, 0, false) == 0);

        existing_reference->printable = false;
        CHECK(plan(error).has_value());
        CHECK(error.empty());

        existing_reference->printable = true;
        CHECK_FALSE(plan(error).has_value());
        CHECK(error.find("By object") != std::string::npos);
    }
}

TEST_CASE("Clipboard placement uses the inherited nozzle assignment in manual grouping", "[object_clipboard][placement]")
{
    PresetBundle bundle;
    const std::string printer_model = "Clipboard Rack";
    DynamicPrintConfig printer = bundle.printers.default_preset().config;
    printer.opt_string("printer_model", true) = printer_model;
    printer.opt_string("printer_variant", true) = "0.4";
    printer.option<ConfigOptionFloatsNullable>("nozzle_diameter", true)->values = {0.4};
    printer.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count", true)->values = {3};
    bundle.printers.load_preset({}, printer_model, std::move(printer), true);
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.sync_machine(printer_model, {{NozzleSlot{},
        {"0.4", nvtStandard, NozzleSlotStatus::Normal}, NozzleSlot{}}});

    bundle.filament_presets = {bundle.filaments.default_preset().name};
    bundle.project_config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000"};
    bundle.project_config.option<ConfigOptionInts>("filament_map")->values = {1};
    bundle.project_config.option<ConfigOptionInts>("filament_nozzle_map")->values = {1};
    bundle.project_config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtStandard};

    Model existing, incoming;
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &existing);
    plate.set_index(0);
    const Pointfs bed{{0, 0}, {256, 0}, {256, 256}, {0, 256}};
    plate.set_shape(bed, {}, {bed}, {256}, Vec2d::Zero(), 0., 0.);
    plate.config()->set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmNozzleManual));
    plate.config()->set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(btPEI));

    auto* object = incoming.add_object("Cube", "", TriangleMesh(its_make_cube(10, 10, 10)));
    auto* instance = object->add_instance();
    instance->set_offset(Vec3d(20, 20, 0));
    const GUI::Selection::PasteObjects objects{{object, {instance}}};
    std::string error;
    const auto plan = [&] {
        return GUI::Selection::object_model_paste_shift(objects, &plate, false, error, bundle, existing);
    };
    REQUIRE(plan().has_value());

    plate.set_filament_maps({});
    plate.set_filament_nozzle_maps({});
    plate.set_filament_volume_maps({});
    const DynamicPrintConfig effective = GUI::plate_print_config(bundle, plate);
    CHECK(effective.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{1});
    CHECK(effective.option<ConfigOptionInts>("filament_nozzle_map")->values == std::vector<int>{1});
    CHECK(effective.option<ConfigOptionInts>("filament_volume_map")->values == std::vector<int>{nvtStandard});
    CHECK(effective.opt_enum<BedType>("curr_bed_type") == btPEI);
    CHECK(plan().has_value());

    plate.set_filament_nozzle_maps({0});
    CHECK_FALSE(plan().has_value());
    CHECK(error.find("selected filament mapping") != std::string::npos);
}

TEST_CASE("Sliced clipboard nozzle footprints follow the configured filament regions", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = placement_config();
    Model model;
    auto* object = model.add_object("Two filament regions", "", TriangleMesh(its_make_cube(20, 10, 2)));
    object->add_instance()->set_offset(Vec3d(40, 20, 0));
    auto* modifier = object->add_volume(TriangleMesh(its_make_cube(12, 12, 4)), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->set_offset(Vec3d(15, 5, 1));
    for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament"})
        modifier->config.set_key_value(key, new ConfigOptionInt(2));
    object->ensure_on_bed();

    Print print;
    print.set_status_silent();
    print.apply(model, config);
    REQUIRE(print.config().filament_diameter.size() == 2);
    REQUIRE(print.objects().size() == 1);
    REQUIRE(print.objects().front()->all_regions().size() > 1);
    auto footprints = print.filament_footprints();
    const auto first = std::find_if(footprints.begin(), footprints.end(), [](const auto& footprint) { return footprint.filament == 1; });
    const auto second = std::find_if(footprints.begin(), footprints.end(), [](const auto& footprint) { return footprint.filament == 2; });
    REQUIRE(first != footprints.end());
    REQUIRE(second != footprints.end());
    CHECK(first->hull.bounding_box().min.x() < second->hull.bounding_box().min.x());
    CHECK(first->hull.bounding_box().max.x() < second->hull.bounding_box().max.x());
}

TEST_CASE("Clipboard nozzle reach uses emitted features on an unpainted part", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = placement_config();
    Model model;
    auto* object = model.add_object("Unpainted", "", TriangleMesh(its_make_cube(20, 20, 3)));
    object->add_instance()->set_offset(Vec3d(40, 40, 0));
    object->ensure_on_bed();
    object->config.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
    object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));

    SECTION("Zero density emits no paths for the sparse infill filament") {
        Print print;
        print.apply(model, config);
        const auto paths = print.filament_footprints();
        REQUIRE(paths.size() == 1);
        CHECK(paths.front().filament == 1);
    }
    SECTION("Solid fill covers less of the bed than the outside walls") {
        object->config.set_key_value("solid_infill_filament", new ConfigOptionInt(2));
        Print print;
        print.apply(model, config);
        const auto paths = print.filament_footprints();
        REQUIRE(paths.size() == 2);
        CHECK(paths[0].filament == 1);
        CHECK(paths[1].filament == 2);
        CHECK(paths[1].hull.bounding_box().size().x() < paths[0].hull.bounding_box().size().x());
    }
    SECTION("A separate raft filament extends outside the part at a lower height") {
        object->config.set_key_value("raft_layers", new ConfigOptionInt(3));
        object->config.set_key_value("raft_expansion", new ConfigOptionFloat(5));
        object->config.set_key_value("support_filament", new ConfigOptionInt(2));
        object->config.set_key_value("support_interface_filament", new ConfigOptionInt(2));
        Print print;
        print.apply(model, config);
        const auto paths = print.filament_footprints();
        REQUIRE(paths.size() == 2);
        CHECK(paths[1].hull.bounding_box().size().x() > paths[0].hull.bounding_box().size().x());
        CHECK(paths[1].max_z < paths[0].max_z);
    }
}

TEST_CASE("A clipboard plate preview sizes a newly materialized tower using the staged palette", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = placement_config();
    config.set_key_value("prime_tower_rib_wall", new ConfigOptionBool(true));
    config.set_key_value("prime_tower_brim_width", new ConfigOptionFloat(3));
    config.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    Model empty, staged;
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &empty);
    plate.set_index(0);
    auto* first = staged.add_object("First", "", TriangleMesh(its_make_cube(10, 10, 5)));
    first->add_instance()->set_offset(Vec3d(30, 30, 0));
    first->ensure_on_bed();
    first->config.set_key_value("extruder", new ConfigOptionInt(1));
    auto* second = staged.add_object("Second", "", TriangleMesh(its_make_cube(10, 10, 45)));
    second->add_instance()->set_offset(Vec3d(150, 150, 0));
    second->ensure_on_bed();
    second->config.set_key_value("extruder", new ConfigOptionInt(2));

    auto preview = plate.make_tower_preview(staged);
    const auto slots = preview->get_extruders_under_cli(true, config);
    REQUIRE(slots == std::vector<int>{1, 2});
    Vec3d pos, size;
    const auto shape = preview->estimate_wipe_tower_polygon(config, -1, pos, size, 1, 2, false, false, &slots);
    CHECK(size.x() > 0.);
    CHECK(size.z() == Approx(45.));
    CHECK(unscaled(shape.poly.contour.bounding_box().size().x()) == Approx(size.x() + 6.).margin(0.001));
}

TEST_CASE("Sequential clearance follows rotated hulls inside overlapping bounding boxes", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"print_sequence", "by object"}, {"nozzle_height", 10}});
    Model model;
    for (const Vec2d& offset : {Vec2d(70, 70), Vec2d(85, 55)}) {
        auto* bar = model.add_object("Bar", "", TriangleMesh(its_make_cube(80, 2, 2)));
        auto* instance = bar->add_instance();
        instance->set_rotation(Vec3d(0., 0., PI / 4));
        instance->set_offset(to_3d(offset, 0.));
        bar->ensure_on_bed();
    }
    const auto& first = *model.objects[0];
    const auto& second = *model.objects[1];
    REQUIRE(first.convex_hull_2d(first.instances.front()->get_matrix()).bounding_box().overlap(
        second.convex_hull_2d(second.instances.front()->get_matrix()).bounding_box()));
    Print print;
    print.apply(model, config);
    CHECK(print.sequential_clearance_offset() > 0.f);
    CHECK(Print::sequential_print_clearance_valid(print).string.empty());
}

TEST_CASE("Sequential clipboard retries can place an object outside the rod collision band", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"print_sequence", "by object"}, {"extruder_clearance_height_to_rod", 25},
        {"extruder_clearance_height_to_lid", 100}, {"extruder_clearance_dist_to_rod", 40}
    });
    Model model;
    auto* fixed = model.add_object("Already on plate", "", TriangleMesh(its_make_cube(10, 10, 50)));
    fixed->add_instance()->set_offset(Vec3d(20, 50, 0));
    fixed->ensure_on_bed();
    auto* incoming = model.add_object("Clipboard", "", TriangleMesh(its_make_cube(10, 10, 5)));
    auto* instance = incoming->add_instance();
    incoming->ensure_on_bed();
    const ExPolygons room{ExPolygon(Polygon::new_scale({Vec2d(150, 20), Vec2d(180, 20), Vec2d(180, 200), Vec2d(150, 200)}))};
    const Vec2d preferred(150, 50);
    const auto safe = [&](const Vec2d& position) {
        instance->set_offset(to_3d(position, instance->get_offset().z()));
        incoming->invalidate_bounding_box();
        Print print;
        print.apply(model, config);
        return Print::sequential_print_clearance_valid(print).string.empty();
    };
    REQUIRE_FALSE(safe(preferred));
    const auto alternatives = GUI::StudioObjectClipboard::alternate_paste_shifts(room, preferred);
    CHECK(alternatives.size() <= 64);
    CHECK(std::any_of(alternatives.begin(), alternatives.end(), safe));
}

TEST_CASE("Clipboard placement validates the required tower on the combined plate", "[object_clipboard][placement]")
{
    DynamicPrintConfig config = placement_config();
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
    config.set_key_value("prime_tower_rib_wall", new ConfigOptionBool(false));
    config.set_key_value("prime_tower_width", new ConfigOptionFloat(20));
    config.set_key_value("prime_tower_brim_width", new ConfigOptionFloat(0));
    config.set_key_value("filament_prime_volume", new ConfigOptionFloats({40, 40}));
    config.set_key_value("wipe_tower_x", new ConfigOptionFloats({100}));
    config.set_key_value("wipe_tower_y", new ConfigOptionFloats({100}));
    config.set_key_value("wipe_tower_no_sparse_layers", new ConfigOptionBool(false));
    config.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    config.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
    config.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByLayer));
    config.set_key_value("extruder_clearance_max_radius", new ConfigOptionFloat(65));
    config.set_key_value("nozzle_height", new ConfigOptionFloat(4));
    config.set_key_value("extruder_clearance_height_to_lid", new ConfigOptionFloat(100));
    config.set_key_value("extruder_clearance_height_to_rod", new ConfigOptionFloat(100));

    Model model;
    const auto add_part = [&](int filament, const Vec3d& offset) {
        auto* object = model.add_object("Part", "", TriangleMesh(its_make_cube(8, 8, 20)));
        object->config.set_key_value("extruder", new ConfigOptionInt(filament));
        object->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(filament));
        object->add_instance()->set_offset(offset);
        return object;
    };
    add_part(1, Vec3d(20, 20, 0));
    Print print;
    print.set_plate_origin(Vec3d::Zero());
    print.set_status_silent();
    print.apply(model, config);
    REQUIRE_FALSE(print.has_wipe_tower());
    CHECK(print.validate_projected_wipe_tower().string.empty());

    auto* pasted = add_part(2, Vec3d(105, 101, 0));
    print.apply(model, config);
    REQUIRE(print.has_wipe_tower());
    const auto overlap = print.validate_projected_wipe_tower();
    CHECK_FALSE(overlap.string.empty());
    CHECK(overlap.object != nullptr);
    CHECK(overlap.type != STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT);

    pasted->instances.front()->set_offset(Vec3d(145, 101, 0));
    pasted->invalidate_bounding_box();
    print.apply(model, config);
    REQUIRE(print.validate_projected_wipe_tower().string.empty());
    config.set_key_value("wipe_tower_no_sparse_layers", new ConfigOptionBool(true));
    print.apply(model, config);
    CHECK_FALSE(print.validate_projected_wipe_tower().string.empty());

    pasted->instances.front()->set_offset(Vec3d(220, 101, 0));
    pasted->invalidate_bounding_box();
    print.apply(model, config);
    CHECK(print.validate_projected_wipe_tower().string.empty());
}

TEST_CASE("By-layer paste and slicing check a rotated prime tower against plate exclusions", "[object_clipboard][placement]")
{
    PresetBundle bundle;
    const std::string default_filament = bundle.filaments.default_preset().name;
    bundle.filament_presets = {default_filament, default_filament};
    bundle.project_config.set_key_value("filament_colour", new ConfigOptionStrings({"#E8DBB7", "#FF0000"}));
    bundle.project_config.set_key_value("filament_map", new ConfigOptionInts({1, 1}));
    bundle.project_config.set_key_value("wipe_tower_x", new ConfigOptionFloats({200, 100}));
    bundle.project_config.set_key_value("wipe_tower_y", new ConfigOptionFloats({200, 100}));
    auto& process = bundle.prints.get_edited_preset().config;
    process.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByLayer));
    process.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
    process.set_key_value("prime_tower_rib_wall", new ConfigOptionBool(false));
    process.set_key_value("prime_tower_brim_width", new ConfigOptionFloat(0));
    process.set_key_value("wipe_tower_no_sparse_layers", new ConfigOptionBool(false));
    process.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(tlTraditional));
    process.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));

    const Pointfs bed{{0, 0}, {256, 0}, {256, 256}, {0, 256}};
    const Pointfs exclusion{{97, 127}, {99, 127}, {99, 132}, {97, 132}};
    const Vec3d origin(300, -300, 0);
    Model existing, incoming;
    GUI::PartPlate plate(nullptr, origin, 256, 256, 256, nullptr, &existing);
    plate.set_index(1);
    plate.set_wipe_tower_placed(true);
    auto& printer = bundle.printers.get_edited_preset().config;
    const auto add_part = [](Model& model, int filament, const Vec3d& position) {
        auto* object = model.add_object("Part", "", TriangleMesh(its_make_cube(8, 8, 10)));
        object->config.set_key_value("extruder", new ConfigOptionInt(filament));
        object->add_instance()->set_offset(position);
        return object;
    };
    add_part(existing, 1, origin + Vec3d(40, 40, 0));
    auto* copied = add_part(incoming, 2, Vec3d(160, 160, 0));
    const GUI::Selection::PasteObjects objects{{copied, {copied->instances.front()}}};
    Model combined = existing;
    add_part(combined, 2, origin + copied->instances.front()->get_offset());

    const auto check_placement = [&](double width, double angle, const std::string& blocked_by = {}) {
        process.set_key_value("prime_tower_width", new ConfigOptionFloat(width));
        bundle.project_config.set_key_value("wipe_tower_rotation_angle", new ConfigOptionFloat(angle));
        std::string error;
        const auto plan = GUI::Selection::object_model_paste_shift(objects, &plate, false, error, bundle, existing);
        Print print;
        print.set_plate_origin(origin);
        print.set_plate_index(1);
        print.set_status_silent();
        print.apply(combined, GUI::plate_print_config(bundle, plate));
        REQUIRE(print.has_wipe_tower());
        const auto result = print.validate();
        if (blocked_by.empty()) {
            REQUIRE(plan.has_value());
            REQUIRE(plan->new_wipe_tower_position.has_value());
            CHECK(*plan->new_wipe_tower_position == Vec2d(100, 100));
            CHECK(error.empty());
            CHECK(result.type != STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT);
        } else {
            CHECK_FALSE(plan.has_value());
            CHECK(error.find(blocked_by) != std::string::npos);
            CHECK(result.string == error);
            const double depth = print.wipe_tower_data(print.extruders().size()).depth;
            Polygon footprint = Polygon::new_scale({{0, 0}, {width, 0}, {width, depth}, {0, depth}});
            footprint.rotate(Geometry::deg2rad(angle));
            footprint.translate(Point::new_scale(origin.x() + 100, origin.y() + 100));
            const auto projected = print.validate_projected_wipe_tower(&footprint);
            CHECK(projected.string == error);
            CHECK(projected.type == STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT);
        }
    };

    SECTION("An enlarged tower reaches a machine exclusion only when rotated") {
        plate.set_shape(bed, exclusion, {}, {}, to_2d(origin), 0., 0.);
        printer.set_key_value("bed_exclude_area", new ConfigOptionPoints(exclusion));
        check_placement(20, 90);
        check_placement(40, 0);
        check_placement(40, 90, "exclusion area");
    }
    SECTION("A clumping exclusion applies only when detection is enabled") {
        plate.set_shape(bed, {}, {}, {}, to_2d(origin), 0., 0.);
        printer.set_key_value("wrapping_exclude_area", new ConfigOptionPoints(exclusion));
        check_placement(40, 90);
        process.set_key_value("enable_wrapping_detection", new ConfigOptionBool(true));
        check_placement(40, 90, "clumping detection area");
    }
}

TEST_CASE("Clipboard palette updates preserve inherited plate maps and remap explicit overrides", "[object_clipboard][placement]")
{
    Model model;
    GUI::PartPlate no_override(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    GUI::PartPlate inherited(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    GUI::PartPlate custom(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    no_override.set_index(0);
    inherited.set_index(1);
    custom.set_index(2);
    inherited.set_filament_maps({});
    inherited.set_filament_nozzle_maps({});
    inherited.set_filament_volume_maps({});
    custom.set_filament_maps({1, 2});
    custom.set_filament_nozzle_maps({0, 1});
    custom.set_filament_volume_maps({1, 0});
    custom.set_first_layer_print_sequence({2, 1});
    const std::vector<LayerPrintSequence> original_layers = {{{2, 5}, {1, 2}}};
    custom.set_other_layers_print_sequence(original_layers);

    DynamicPrintConfig project = placement_config();
    const auto update_count = [&](int count) {
        no_override.set_filament_count(count);
        inherited.set_filament_count(count);
        custom.set_filament_count(count);

        for (const char* key : {"filament_map", "filament_nozzle_map", "filament_volume_map"}) {
            CHECK_FALSE(no_override.config()->has(key));
            const auto* empty = inherited.config()->option<ConfigOptionInts>(key);
            REQUIRE(empty);
            CHECK(empty->values.empty());
        }
        bool uses_global = false;
        CHECK(inherited.get_real_filament_maps(project, &uses_global) == project.option<ConfigOptionInts>("filament_map")->values);
        CHECK(uses_global);
        CHECK(inherited.get_real_filament_volume_maps(project, &uses_global) ==
              project.option<ConfigOptionInts>("filament_volume_map")->values);
        CHECK(uses_global);
        custom.get_real_filament_maps(project, &uses_global);
        CHECK_FALSE(uses_global);
    };
    project.set_key_value("filament_map", new ConfigOptionInts({2, 1}));
    project.set_key_value("filament_nozzle_map", new ConfigOptionInts({1, 0}));
    project.set_key_value("filament_volume_map", new ConfigOptionInts({0, 1}));
    const DynamicPrintConfig original_project = project;
    const DynamicPrintConfig before_paste = *custom.config();

    // Simulate a new slot inserted before a retained slot, as in a mixed filament tail.
    project.option<ConfigOptionInts>("filament_map")->values = {2, 2, 1};
    project.option<ConfigOptionInts>("filament_nozzle_map")->values = {1, 2, 0};
    project.option<ConfigOptionInts>("filament_volume_map")->values = {0, 0, 1};
    const DynamicPrintConfig expanded_project = project;
    for (auto* plate : {&no_override, &inherited, &custom})
        plate->remap_filament_slots({1, 3}, project, 3);
    const DynamicPrintConfig after_paste = *custom.config();
    update_count(3);
    CHECK(custom.get_filament_maps() == std::vector<int>{1, 2, 2});
    CHECK(custom.get_filament_nozzle_maps() == std::vector<int>{0, 2, 1});
    CHECK(custom.get_filament_volume_maps() == std::vector<int>{1, 0, 0});
    CHECK(custom.get_first_layer_print_sequence() == std::vector<int>{3, 1, 2});
    CHECK(custom.get_other_layers_print_sequence() == std::vector<LayerPrintSequence>{{{2, 5}, {1, 3, 2}}});

    custom.remap_filament_slots({1, 0, 2}, original_project, 2);
    CHECK(*custom.config() == before_paste);

    *custom.config() = before_paste;
    project = original_project;
    update_count(2);
    CHECK(custom.get_filament_maps() == std::vector<int>{1, 2});
    CHECK(custom.get_other_layers_print_sequence() == original_layers);

    *custom.config() = after_paste;
    project = expanded_project;
    update_count(3);
    CHECK(custom.get_filament_maps() == std::vector<int>{1, 2, 2});

    inherited.on_filament_added();
    inherited.on_filament_deleted(3, 1);
    update_count(3);
}

TEST_CASE("Plate-set paste can reuse an empty plate with fresh settings", "[object_clipboard][placement]")
{
    Model model;
    GUI::PartPlate active(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &model);
    active.set_index(0);
    REQUIRE(active.empty());
    CHECK(active.has_default_settings_for_paste());

    active.set_filament_maps({});
    CHECK(active.has_default_settings_for_paste());

    SECTION("An explicit bed type reserves the empty plate") {
        active.config()->set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(btPEI));
        CHECK_FALSE(active.has_default_settings_for_paste());
    }
    SECTION("A manual filament assignment reserves the empty plate") {
        active.set_filament_maps({1, 2});
        CHECK_FALSE(active.has_default_settings_for_paste());
    }
    SECTION("A placed wipe tower reserves the empty plate") {
        active.set_wipe_tower_placed(true);
        CHECK_FALSE(active.has_default_settings_for_paste());
    }
}
