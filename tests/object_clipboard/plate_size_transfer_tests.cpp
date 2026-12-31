#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioObjectClipboard.hpp"

using namespace Slic3r;

namespace {
namespace Clipboard = GUI::StudioObjectClipboard;
constexpr int small_plate = 180;
constexpr int large_plate = 256;

void configure_plate(GUI::PartPlate& plate, double size)
{
    plate.set_index(0);
    plate.set_shape({{0, 0}, {size, 0}, {size, size}, {0, size}}, {}, {}, {}, Vec2d::Zero(), 0., 0.);
}

void make_dense_layout(Model& source, int grid_size, int spacing)
{
    for (int row = 0; row < grid_size; ++row)
        for (int col = 0; col < grid_size; ++col) {
            const auto name = "Tile " + std::to_string(row * grid_size + col);
            auto* object = source.add_object(name.c_str(), "", TriangleMesh(its_make_cube(30, 30, 30)));
            object->add_instance()->set_offset(Vec3d(5 + col * spacing, 5 + row * spacing, 0));
        }
}

void transfer_clipboard(const Model& source, const Model& destination, Model& incoming)
{
    std::vector<unsigned char> bytes;
    std::vector<Clipboard::Filament> filaments;
    std::string error;
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    REQUIRE(Clipboard::decode(bytes, incoming, filaments, error, nullptr, &destination));
    REQUIRE(incoming.objects.size() == source.objects.size());
}

GUI::Selection::PasteObjects paste_objects(const Model& incoming)
{
    GUI::Selection::PasteObjects objects;
    for (const auto* object : incoming.objects) {
        REQUIRE(object->instances.size() == 1);
        objects.emplace_back(object, std::vector<const ModelInstance*>{object->instances.front()});
    }
    return objects;
}

void configure_process(PresetBundle& bundle)
{
    bundle.filament_presets = {bundle.filaments.default_preset().name};
    auto& process = bundle.prints.get_edited_preset().config;
    process.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
}
}

TEST_CASE("A dense clipboard layout keeps its positions on a larger plate", "[object_clipboard][placement][plate_size]")
{
    Model source, incoming, destination;
    make_dense_layout(source, 5, 35);
    REQUIRE(source.objects.size() == 25);
    REQUIRE(source.bounding_box().size().head<2>().isApprox(Vec2d::Constant(170.)));
    GUI::PartPlate original_plate(nullptr, Vec3d::Zero(), small_plate, small_plate, small_plate, nullptr, &source);
    configure_plate(original_plate, small_plate);
    REQUIRE(original_plate.contains(source.bounding_box()));

    GUI::PartPlate destination_plate(nullptr, Vec3d::Zero(), large_plate, large_plate, large_plate, nullptr, &destination);
    configure_plate(destination_plate, large_plate);
    PresetBundle bundle;
    configure_process(bundle);
    REQUIRE(destination.objects.empty());
    transfer_clipboard(source, destination, incoming);

    std::string error;
    const auto placement = GUI::Selection::object_model_paste_shift(
        paste_objects(incoming), &destination_plate, false, error, bundle, destination);
    INFO(error);
    REQUIRE(placement.has_value());
    CHECK(placement->shift.isZero());
    for (size_t i = 0; i < incoming.objects.size(); ++i) {
        auto* pasted = destination.add_object(*incoming.objects[i]);
        INFO(pasted->name);
        auto* instance = pasted->instances.front();
        instance->set_offset(instance->get_offset() + Vec3d(placement->shift.x(), placement->shift.y(), 0.));
        pasted->invalidate_bounding_box();
        CHECK(pasted->name == source.objects[i]->name);
        CHECK(instance->get_offset().isApprox(source.objects[i]->instances.front()->get_offset()));
        CHECK(destination_plate.contains(pasted->bounding_box()));
        REQUIRE(destination_plate.add_instance(int(i), 0, false) == 0);
    }
    CHECK(destination.objects.size() == 25);
    CHECK(destination_plate.printable_instance_size() == 25);
}

TEST_CASE("An overflowing clipboard layout leaves the smaller plate unchanged", "[object_clipboard][placement][plate_size]")
{
    Model source, incoming, destination;
    make_dense_layout(source, 7, 36);
    REQUIRE(source.objects.size() == 49);
    REQUIRE(source.bounding_box().size().head<2>().isApprox(Vec2d::Constant(246.)));
    GUI::PartPlate original_plate(nullptr, Vec3d::Zero(), large_plate, large_plate, large_plate, nullptr, &source);
    configure_plate(original_plate, large_plate);
    REQUIRE(original_plate.contains(source.bounding_box()));

    auto* existing = destination.add_object("Keep this object", "", TriangleMesh(its_make_cube(3, 3, 3)));
    auto* existing_instance = existing->add_instance();
    existing_instance->set_offset(Vec3d(1., 1., 0.));
    existing->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(12.));
    const auto offset = existing_instance->get_offset();
    const auto original_config = existing->config.get();
    const auto object_id = existing->id();
    const auto instance_id = existing_instance->id();

    GUI::PartPlate destination_plate(nullptr, Vec3d::Zero(), small_plate, small_plate, small_plate, nullptr, &destination);
    configure_plate(destination_plate, small_plate);
    REQUIRE(destination_plate.add_instance(0, 0, false) == 0);
    const auto original_plate_config = *destination_plate.config();
    PresetBundle bundle;
    configure_process(bundle);
    transfer_clipboard(source, destination, incoming);
    const auto objects = paste_objects(incoming);

    std::string error;
    Model empty_large_plate_model;
    GUI::PartPlate empty_large_plate(
        nullptr, Vec3d::Zero(), large_plate, large_plate, large_plate, nullptr, &empty_large_plate_model);
    configure_plate(empty_large_plate, large_plate);
    REQUIRE(GUI::Selection::object_model_paste_shift(objects, &empty_large_plate, false, error, bundle,
                                                     empty_large_plate_model).has_value());

    error.clear();
    CHECK_FALSE(GUI::Selection::object_model_paste_shift(objects, &destination_plate, false, error, bundle,
                                                         destination).has_value());
    REQUIRE(destination.objects.size() == 1);
    REQUIRE(destination.objects.front()->instances.size() == 1);
    CHECK(destination.objects.front()->id() == object_id);
    CHECK(destination.objects.front()->name == "Keep this object");
    CHECK(destination.objects.front()->config.get() == original_config);
    CHECK(destination.objects.front()->instances.front()->id() == instance_id);
    CHECK(destination.objects.front()->instances.front()->get_offset().isApprox(offset));
    CHECK(destination_plate.contain_instance(0, 0));
    CHECK(destination_plate.printable_instance_size() == 1);
    CHECK(*destination_plate.config() == original_plate_config);
}
