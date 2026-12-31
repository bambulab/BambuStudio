#define CATCH_CONFIG_RUNNER
#include <catch_main.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioObjectClipboard.hpp"

#include <string_view>

using namespace Slic3r;
namespace Clipboard = Slic3r::GUI::StudioObjectClipboard;

int main(int argc, char* argv[])
{
    set_resources_dir(CLIPBOARD_TEST_RESOURCES_DIR);
    return Catch::Session().run(argc, argv);
}

TEST_CASE("Object clipboard preserves an editable multipart selection", "[object_clipboard]")
{
    Model source;
    auto* single = source.add_object();
    single->name = "Painted object";
    single->origin_translation = Vec3d(-4.125, 6.25, -10.5);
    auto* part = single->add_volume(TriangleMesh(its_make_cube(10, 15, 20)));
    part->set_offset(Vec3d(4, -6, 10));
    part->config.set_key_value("extruder", new ConfigOptionInt(3));
    part->mmu_segmentation_facets.set_triangle_from_string(0, "0C");
    REQUIRE(part->mmu_segmentation_facets.has_facets(*part, EnforcerBlockerType::Extruder3));
    single->add_instance()->set_offset(Vec3d(320, -225, 11));
    auto* second = single->add_instance();
    second->set_rotation(Vec3d(0.2, 0.1, 0.3));
    second->set_scaling_factor(Vec3d(1.1, 0.9, 1.2));
    second->set_offset(Vec3d(360, -225, 5));

    auto* multipart = source.add_object();
    multipart->name = "Multipart object";
    multipart->module_name = "Selected module";
    multipart->origin_translation = Vec3d(0.123456789, -0.987654321, -1.25);
    multipart->brim_points.emplace_back(Vec3f(0.5f, -1.25f, 0.f), 2.25f, 0);
    multipart->layer_config_ranges[{0.25, 1.0}].set_key_value("layer_height", new ConfigOptionFloat(0.1));
    multipart->layer_height_profile.set({0., 0.23456789, 2., 0.23456789});
    auto* embossed = multipart->add_volume(TriangleMesh(its_make_cube(5, 3, 2)));
    embossed->emboss_shape.emplace();
    auto& svg = embossed->emboss_shape->svg_file.emplace();
    svg.path = "C:/source/example.svg";
    svg.file_data = std::make_shared<std::string>("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"5\" height=\"3\"/>");
    auto* modifier = multipart->add_volume(TriangleMesh(its_make_cube(2, 2, 2)), ModelVolumeType::PARAMETER_MODIFIER);
    modifier->name = "Wall modifier";
    modifier->config.set_key_value("wall_loops", new ConfigOptionInt(7));
    auto* text_volume = multipart->add_volume(TriangleMesh(its_make_cube(2, 1, 1)));
    text_volume->emboss_shape.emplace();
    TextInfo text;
    text.m_text = "Editable text";
    text.m_font_name = "Sans";
    text_volume->set_text_info(text);
    auto* group_instance = multipart->add_instance();
    group_instance->set_offset(Vec3d(480.123456789, -170.987654321, 12.123456789));

    const std::vector<Clipboard::Filament> filaments{{1, "PLA", "#FF0000"}, {3, "PETG", "#0000FF"}};
    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(source, filaments, bytes, error, {300., -250.}));
    CHECK(second->get_offset().isApprox(Vec3d(360, -225, 5)));

    mz_zip_archive archive{};
    REQUIRE(mz_zip_reader_init_mem(&archive, bytes.data(), bytes.size(), 0));
    const auto project_settings = mz_zip_reader_locate_file(&archive, "Metadata/project_settings.config", nullptr, 0);
    const auto slice_info = mz_zip_reader_locate_file(&archive, "Metadata/slice_info.config", nullptr, 0);
    mz_zip_reader_end(&archive);
    CHECK(project_settings < 0);
    CHECK(slice_info < 0);

    Model decoded;
    std::vector<Clipboard::Filament> palette;
    Clipboard::PlateLayout legacy_layout{{{"Previous plate"}}, {}};
    REQUIRE(Clipboard::decode(bytes, decoded, palette, error, &legacy_layout));
    CHECK(legacy_layout.plates.empty());
    CHECK(legacy_layout.instance_plates.empty());
    REQUIRE(decoded.objects.size() == 2);
    const auto& first = *decoded.objects[0];
    CHECK(first.name == single->name);
    CHECK(first.origin_translation.isApprox(single->origin_translation));
    REQUIRE(first.instances.size() == 2);
    CHECK(first.instances[0]->get_offset().isApprox(Vec3d(20, 25, 11)));
    Transform3d expected = second->get_matrix();
    expected.translation() -= Vec3d(300, -250, 0);
    CHECK(first.instances[1]->get_matrix().matrix().isApprox(expected.matrix()));
    CHECK(first.raw_mesh_bounding_box().min.isApprox(single->raw_mesh_bounding_box().min, 1e-6));
    REQUIRE(first.volumes.size() == 1);
    REQUIRE(first.volumes[0]->config.option("extruder"));
    CHECK(first.volumes[0]->config.option("extruder")->getInt() == 3);
    CHECK(first.volumes[0]->mmu_segmentation_facets.has_facets(*first.volumes[0], EnforcerBlockerType::Extruder3));

    const auto& group = *decoded.objects[1];
    CHECK(group.name == multipart->name);
    CHECK(group.module_name == multipart->module_name);
    CHECK(group.origin_translation.isApprox(multipart->origin_translation));
    REQUIRE(group.instances.size() == 1);
    expected = group_instance->get_matrix();
    expected.translation() -= Vec3d(300, -250, 0);
    CHECK(group.instances[0]->get_matrix().matrix().isApprox(expected.matrix()));
    REQUIRE(group.brim_points.size() == 1);
    CHECK(group.brim_points.front() == multipart->brim_points.front());
    CHECK(group.brim_points.front().volume_idx == multipart->brim_points.front().volume_idx);
    CHECK(group.layer_config_ranges.size() == 1);
    CHECK(group.layer_height_profile.get() == multipart->layer_height_profile.get());
    REQUIRE(group.volumes.size() == 3);
    REQUIRE(group.volumes[0]->emboss_shape);
    REQUIRE(group.volumes[0]->emboss_shape->svg_file);
    CHECK(group.volumes[0]->emboss_shape->svg_file->path.empty());
    REQUIRE(group.volumes[0]->emboss_shape->svg_file->file_data);
    CHECK(*group.volumes[0]->emboss_shape->svg_file->file_data == *svg.file_data);
    CHECK(group.volumes[1]->is_modifier());
    CHECK(group.volumes[1]->name == modifier->name);
    REQUIRE(group.volumes[1]->config.option("wall_loops"));
    CHECK(group.volumes[1]->config.option("wall_loops")->getInt() == 7);
    CHECK(group.volumes[2]->get_text_info().m_text == text.m_text);
    REQUIRE(palette.size() == filaments.size());
    CHECK(palette[1].id == filaments[1].id);
    CHECK(palette[1].material == filaments[1].material);
}

TEST_CASE("Object clipboard preserves disabled parents and individual instance flags", "[object_clipboard]")
{
    Model source;
    auto* disabled = source.add_object("Disabled", "", TriangleMesh(its_make_cube(10, 10, 10)));
    disabled->printable = false;
    disabled->add_instance()->printable = false;
    disabled->add_instance()->printable = true;
    auto* enabled = source.add_object("Enabled", "", TriangleMesh(its_make_cube(5, 5, 5)));
    enabled->add_instance()->printable = false;

    Model decoded;
    std::vector<unsigned char> bytes;
    std::vector<Clipboard::Filament> filaments;
    std::string error;
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    CHECK(disabled->instances[1]->printable);
    REQUIRE(Clipboard::decode(bytes, decoded, filaments, error));
    REQUIRE(decoded.objects.size() == 2);
    auto* copy = decoded.objects[0];
    REQUIRE(copy->instances.size() == 2);
    CHECK_FALSE(copy->printable);
    CHECK_FALSE(copy->instances[0]->printable);
    CHECK(copy->instances[1]->printable);
    CHECK_FALSE(copy->instances[1]->is_printable());
    CHECK(decoded.objects[1]->printable);
    REQUIRE(decoded.objects[1]->instances.size() == 1);
    CHECK_FALSE(decoded.objects[1]->instances[0]->printable);
}

TEST_CASE("Object clipboard accepts POSIX source filenames containing a colon", "[object_clipboard]")
{
    Model source;
    auto* object = source.add_object("Fixture", "", TriangleMesh(its_make_cube(10, 10, 10)));
    object->add_instance();
    object->volumes[0]->source.input_file = "/models/fixture:large.stl";
    auto* other = object->add_volume(TriangleMesh(its_make_cube(5, 5, 5)));
    other->source.input_file = "C:/models/fixture-small.stl";

    Model decoded;
    std::vector<unsigned char> bytes;
    std::vector<Clipboard::Filament> filaments;
    std::string error;
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    CHECK(object->volumes[0]->source.input_file == "/models/fixture:large.stl");
    REQUIRE(Clipboard::decode(bytes, decoded, filaments, error));
    REQUIRE(decoded.objects.size() == 1);
    REQUIRE(decoded.objects[0]->volumes.size() == 2);
    CHECK(decoded.objects[0]->volumes[0]->source.input_file.empty());
    CHECK(decoded.objects[0]->volumes[1]->source.input_file == "fixture-small.stl");
}

TEST_CASE("Build plate clipboard preserves names, membership, and plate-local placement", "[object_clipboard]")
{
    Model source;
    auto* shared = source.add_object("Shared", "", TriangleMesh(its_make_cube(5, 6, 7)));
    auto* right = shared->add_instance();
    right->set_offset(Vec3d(480.123456789, -170.987654321, 12.123456789));
    auto* left = shared->add_instance();
    left->set_offset(Vec3d(225.987654321, 90.123456789, 8.123456789));
    left->set_rotation(Vec3d(0.2, 0.1, 0.3));
    auto* other = source.add_object("Other", "", TriangleMesh(its_make_cube(2, 3, 4)));
    other->add_instance()->set_offset(Vec3d(310., -210., 2.));

    const Clipboard::PlateLayout layout{
        {{"Left", {50., -30.}}, {"Empty", {650., -250.}}, {"Right", {300., -250.}}},
        {{2, 0}, {2}}
    };
    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(source, {}, bytes, error, {}, &layout));
    CHECK(right->get_offset().isApprox(Vec3d(480.123456789, -170.987654321, 12.123456789)));

    Model decoded;
    std::vector<Clipboard::Filament> filaments;
    CHECK_FALSE(Clipboard::decode(bytes, decoded, filaments, error));
    CHECK(decoded.objects.empty());

    Clipboard::PlateLayout decoded_layout;
    REQUIRE(Clipboard::decode(bytes, decoded, filaments, error, &decoded_layout));
    REQUIRE(decoded_layout.plates.size() == 3);
    CHECK(decoded_layout.plates[0].name == "Left");
    CHECK(decoded_layout.plates[1].name == "Empty");
    CHECK(decoded_layout.plates[2].name == "Right");
    CHECK(decoded_layout.instance_plates == layout.instance_plates);

    REQUIRE(decoded.objects.size() == 2);
    const auto& instances = decoded.objects[0]->instances;
    REQUIRE(instances.size() == 2);
    Transform3d expected = right->get_matrix();
    expected.translation() -= Vec3d(300., -250., 0.);
    CHECK(instances[0]->get_matrix().matrix().isApprox(expected.matrix()));
    expected = left->get_matrix();
    expected.translation() -= Vec3d(50., -30., 0.);
    CHECK(instances[1]->get_matrix().matrix().isApprox(expected.matrix()));
    REQUIRE(decoded.objects[1]->instances.size() == 1);
    CHECK(decoded.objects[1]->instances[0]->get_offset().isApprox(Vec3d(10., 40., 2.)));
}

TEST_CASE("Build plate clipboard transfers explicitly selected empty plates", "[object_clipboard]")
{
    Model source;
    Clipboard::PlateLayout layout{{{"Named empty", {300., -250.}}, {"", {650., -250.}}}, {}};
    std::vector<unsigned char> bytes;
    std::string error;
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));
    REQUIRE(Clipboard::encode(source, {}, bytes, error, {}, &layout));

    Model decoded;
    std::vector<Clipboard::Filament> filaments;
    Clipboard::PlateLayout decoded_layout;
    REQUIRE(Clipboard::decode(bytes, decoded, filaments, error, &decoded_layout));
    CHECK(decoded.objects.empty());
    CHECK(decoded_layout.instance_plates.empty());
    REQUIRE(decoded_layout.plates.size() == 2);
    CHECK(decoded_layout.plates[0].name == "Named empty");
    CHECK(decoded_layout.plates[1].name.empty());

    // A plate-only archive cannot list membership for an absent object.
    constexpr std::string_view invalid_metadata = R"({"version":2,"filaments":[],"objects":[],"plates":["Empty"],"instance_plates":[[0]]})";
    mz_zip_archive input{};
    REQUIRE(mz_zip_reader_init_mem(&input, bytes.data(), bytes.size(), 0));
    const auto content_types = mz_zip_reader_locate_file(&input, "[Content_Types].xml", nullptr, 0);
    REQUIRE(content_types >= 0);
    mz_zip_archive output{};
    REQUIRE(mz_zip_writer_init_heap(&output, 0, 0));
    REQUIRE(mz_zip_writer_add_from_zip_reader(&output, &input, content_types));
    mz_zip_reader_end(&input);
    REQUIRE(mz_zip_writer_add_mem(&output, "Metadata/clipboard.json", invalid_metadata.data(), invalid_metadata.size(), MZ_DEFAULT_COMPRESSION));
    void* archive_data = nullptr;
    std::size_t archive_size = 0;
    REQUIRE(mz_zip_writer_finalize_heap_archive(&output, &archive_data, &archive_size));
    mz_zip_writer_end(&output);
    const auto* first = static_cast<const unsigned char*>(archive_data);
    const std::vector<unsigned char> invalid_bytes(first, first + archive_size);
    mz_free(archive_data);

    const auto* original = decoded.add_object();
    CHECK_FALSE(Clipboard::decode(invalid_bytes, decoded, filaments, error, &decoded_layout));
    REQUIRE(decoded.objects.size() == 1);
    CHECK(decoded.objects[0] == original);
    REQUIRE(decoded_layout.plates.size() == 2);
    CHECK(decoded_layout.plates[0].name == "Named empty");
}

TEST_CASE("Build plate clipboard rejects invalid source membership", "[object_clipboard]")
{
    Model source;
    source.add_object("Cube", "", TriangleMesh(its_make_cube(10, 10, 10)))->add_instance();
    Clipboard::PlateLayout layout{{{"Plate"}}, {{1}}};
    std::vector<unsigned char> bytes{1, 2, 3};
    const auto original = bytes;
    std::string error;
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error, {}, &layout));
    CHECK(bytes == original);
    layout.instance_plates.clear();
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error, {}, &layout));
    CHECK(bytes == original);
}

TEST_CASE("Pasting separate SVG objects reserves distinct project archive paths", "[object_clipboard]")
{
    Model source;
    auto* object = source.add_object("Embossed", "", TriangleMesh(its_make_cube(1, 1, 1)));
    object->add_instance();
    auto& svg = object->volumes.front()->emboss_shape.emplace().svg_file.emplace();
    const std::string first_svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1\" height=\"1\"/>";
    const std::string second_svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"2\" height=\"1\"/>";
    svg.file_data = std::make_shared<std::string>(first_svg);

    std::vector<unsigned char> bytes;
    std::vector<Clipboard::Filament> filaments;
    std::string error;
    Model destination;
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    REQUIRE(Clipboard::decode(bytes, destination, filaments, error));

    svg.file_data = std::make_shared<std::string>(second_svg);
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    Model incoming;
    REQUIRE(Clipboard::decode(bytes, incoming, filaments, error, nullptr, &destination));

    const auto& original = destination.objects.front()->volumes.front()->emboss_shape->svg_file;
    const auto& pasted = incoming.objects.front()->volumes.front()->emboss_shape->svg_file;
    REQUIRE(original);
    REQUIRE(pasted);
    CHECK(original->path_in_3mf != pasted->path_in_3mf);
    REQUIRE(original->file_data);
    REQUIRE(pasted->file_data);
    CHECK(*original->file_data == first_svg);
    CHECK(*pasted->file_data == second_svg);
}

TEST_CASE("Copy rejects an invalid editable layer range", "[object_clipboard]")
{
    Model source;
    auto* object = source.add_object("Cube", "", TriangleMesh(its_make_cube(10, 10, 10)));
    object->add_instance();
    auto& layer = object->layer_config_ranges[{0.2, 1.0}];
    layer.set_key_value("wall_loops", new ConfigOptionInt(3));

    std::vector<unsigned char> bytes;
    std::string error;
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));

    layer.set_key_value("layer_height", new ConfigOptionFloat(0.0));
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));

    layer.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    CHECK(Clipboard::encode(source, {}, bytes, error));
}

TEST_CASE("Copy requires a structurally valid variable layer profile", "[object_clipboard]")
{
    Model source;
    auto* object = source.add_object("Cube", "", TriangleMesh(its_make_cube(10, 10, 10)));
    object->add_instance();

    std::vector<unsigned char> bytes;
    std::string error;
    object->layer_height_profile.set({0.5, 0.2, 10., 0.2});
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));
    object->layer_height_profile.set({0., 0.2, 6., 0.2, 4., 0.15, 10., 0.15});
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));
    object->layer_height_profile.set({0., 0.2, 10., 0.});
    CHECK_FALSE(Clipboard::encode(source, {}, bytes, error));

    // Duplicate Z coordinates express a deliberate change in layer thickness.
    object->layer_height_profile.set({0., 0.2, 4., 0.2, 4., 0.15, 10., 0.15});
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    Model decoded;
    std::vector<Clipboard::Filament> filaments;
    REQUIRE(Clipboard::decode(bytes, decoded, filaments, error));
    REQUIRE(decoded.objects.size() == 1);
    CHECK(decoded.objects.front()->layer_height_profile.get() == object->layer_height_profile.get());
}

TEST_CASE("Rejected clipboard data does not replace detached outputs", "[object_clipboard]")
{
    Model source;
    source.add_object("Cube", "", TriangleMesh(its_make_cube(10, 10, 10)))->add_instance();
    std::vector<unsigned char> bytes;
    std::string error;
    REQUIRE(Clipboard::encode(source, {}, bytes, error));
    bytes.resize(bytes.size() / 2);

    Model existing;
    auto* original = existing.add_object("Existing", "", TriangleMesh(its_make_cube(1, 1, 1)));
    std::vector<Clipboard::Filament> filaments{{1, "PLA", "#FF0000"}};
    Clipboard::PlateLayout layout{{{"Existing plate"}}, {{0}}};
    CHECK_FALSE(Clipboard::decode(bytes, existing, filaments, error, &layout));
    CHECK_FALSE(error.empty());
    REQUIRE(existing.objects.size() == 1);
    CHECK(existing.objects.front() == original);
    REQUIRE(filaments.size() == 1);
    CHECK(filaments.front().material == "PLA");
    REQUIRE(layout.plates.size() == 1);
    CHECK(layout.plates[0].name == "Existing plate");
    REQUIRE(layout.instance_plates.size() == 1);
    CHECK(layout.instance_plates[0] == std::vector<std::size_t>{0});
}
