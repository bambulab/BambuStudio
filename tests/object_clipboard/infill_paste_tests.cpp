#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioObjectClipboard.hpp"

#include <algorithm>
#include <array>

using namespace Slic3r;

static void check_effective_infill(const Print& print, const std::string& name, double expected_density)
{
    INFO(name);
    const auto& objects = print.objects();
    const auto object = std::find_if(objects.begin(), objects.end(), [&](const auto* entry) {
        return entry->model_object()->name == name;
    });
    REQUIRE(object != objects.end());
    const auto regions = (*object)->all_regions();
    REQUIRE(regions.size() == 1);
    CHECK(regions.front().get().config().sparse_infill_density.value == expected_density);
}

static void check_infill_after_successive_pastes(bool use_object_overrides)
{
    namespace Clipboard = GUI::StudioObjectClipboard;
    constexpr auto infill_key = "sparse_infill_density";
    constexpr double destination_default = 20.;
    const std::array<std::string, 2> names{"First source object", "Second source object"};
    const std::array<double, 2> densities{10., 15.};
    const std::array<double, 2> source_defaults{5., 25.};

    PresetBundle bundle;
    bundle.filament_presets = {bundle.filaments.default_preset().name};
    auto& process = bundle.prints.get_edited_preset().config;
    process.set_key_value(infill_key, new ConfigOptionPercent(destination_default));
    process.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
    Model destination;
    GUI::PartPlate plate(nullptr, Vec3d::Zero(), 256, 256, 256, nullptr, &destination);
    plate.set_index(0);
    plate.set_shape({{0, 0}, {256, 0}, {256, 256}, {0, 256}}, {}, {}, {}, Vec2d::Zero(), 0., 0.);
    Print destination_print;
    destination_print.set_status_silent();
    REQUIRE(destination.objects.empty());

    for (size_t i = 0; i < names.size(); ++i) {
        INFO(names[i]);
        Model source;
        auto* object = source.add_object(names[i].c_str(), "", TriangleMesh(its_make_cube(20, 20, 10)));
        object->add_instance()->set_offset(Vec3d(40. + 80. * i, 50., 0.));
        object->ensure_on_bed();
        if (use_object_overrides)
            object->config.set_key_value(infill_key, new ConfigOptionPercent(densities[i]));

        auto source_config = bundle.full_config();
        source_config.set_key_value(infill_key, new ConfigOptionPercent(
            use_object_overrides ? source_defaults[i] : densities[i]));
        Print source_print;
        source_print.set_status_silent();
        source_print.apply(source, source_config);
        check_effective_infill(source_print, names[i], densities[i]);

        std::vector<unsigned char> bytes;
        std::string error;
        REQUIRE(Clipboard::encode(source, {}, bytes, error));
        Model incoming;
        std::vector<Clipboard::Filament> filaments;
        REQUIRE(Clipboard::decode(bytes, incoming, filaments, error, nullptr, &destination));
        REQUIRE(incoming.objects.size() == 1);
        const auto* imported = incoming.objects.front();
        REQUIRE(imported->instances.size() == 1);
        const GUI::Selection::PasteObjects objects{{imported, {imported->instances.front()}}};
        const auto placement = GUI::Selection::object_model_paste_shift(objects, &plate, false, error, bundle, destination);
        INFO(error);
        REQUIRE(placement.has_value());
        auto* pasted = destination.add_object(*imported);
        auto* instance = pasted->instances.front();
        instance->set_offset(instance->get_offset() + Vec3d(placement->shift.x(), placement->shift.y(), 0.));
        pasted->invalidate_bounding_box();

        auto destination_config = bundle.full_config();
        REQUIRE(destination_config.option<ConfigOptionPercent>(infill_key)->value == destination_default);
        destination_print.apply(destination, destination_config);
        REQUIRE(destination.objects.size() == i + 1);
        REQUIRE(destination_print.objects().size() == i + 1);
        for (size_t j = 0; j <= i; ++j) {
            CHECK(destination.objects[j]->name == names[j]);
            const auto* stored_override = destination.objects[j]->config.get().option<ConfigOptionPercent>(infill_key);
            if (use_object_overrides) {
                REQUIRE(stored_override != nullptr);
                CHECK(stored_override->value == densities[j]);
            } else {
                CHECK(stored_override == nullptr);
            }
            check_effective_infill(destination_print, names[j], use_object_overrides ? densities[j] : destination_default);
        }
    }
}

TEST_CASE("Successive clipboard pastes preserve each object's sparse infill override", "[object_clipboard][infill]")
{
    check_infill_after_successive_pastes(true);
}

TEST_CASE("Successive clipboard pastes inherit the destination sparse infill default", "[object_clipboard][infill]")
{
    check_infill_after_successive_pastes(false);
}
