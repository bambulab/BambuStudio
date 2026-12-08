#include <catch_main.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/StudioClipboardFilaments.hpp"
#include "slic3r/GUI/StudioObjectClipboard.hpp"

using namespace Slic3r;
namespace Clipboard = Slic3r::GUI::StudioObjectClipboard;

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
    REQUIRE(Clipboard::decode(bytes, decoded, palette, error));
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
    CHECK_FALSE(Clipboard::decode(bytes, existing, filaments, error));
    CHECK_FALSE(error.empty());
    REQUIRE(existing.objects.size() == 1);
    CHECK(existing.objects.front() == original);
    REQUIRE(filaments.size() == 1);
    CHECK(filaments.front().material == "PLA");
}
