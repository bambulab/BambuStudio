#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#include <wx/app.h>
#include <wx/window.h>
#else
#include <cerrno>
#include <sys/stat.h>
#endif

#include "StudioObjectClipboard.hpp"
#include "StudioClipboardFilaments.hpp"
#include "I18N.hpp"
#include "PartPlate.hpp"

#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/nowide/fstream.hpp>
#include <expat.h>
#include <fast_float/fast_float.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace Slic3r::GUI::StudioObjectClipboard {
namespace {

namespace fs = boost::filesystem;
using Bytes = std::vector<unsigned char>;
using Json = nlohmann::json;
using namespace std::literals;

constexpr std::size_t mib = 1024 * 1024;
constexpr std::size_t max_expanded_bytes = 384 * mib;
constexpr std::size_t max_metadata_bytes = 16 * mib;
constexpr unsigned int max_entries = 2048;
constexpr int max_objects = 4096;
constexpr int max_instances = 16384;
constexpr int max_vertices = 1500000;
constexpr int max_triangles = 2000000;
constexpr std::size_t max_paint_per_facet = 4096;
constexpr std::size_t max_paint_nibbles = 4000000;
constexpr std::size_t max_filament_colors = 64;
constexpr std::size_t max_preset_parameters = 32;
constexpr std::size_t max_filament_variants = (etMaxExtruderType + 1) * (nvtCount - 1);
constexpr std::size_t max_recipe_text = 16 * 1024;
constexpr std::size_t max_plate_name_bytes = 1024;
constexpr int object_payload_version = 1;
constexpr int plate_payload_version = 2;
constexpr auto model_file = "3D/3dmodel.model"sv;
constexpr auto settings_file = "Metadata/model_settings.config"sv;
constexpr auto brim_points_file = "Metadata/brim_ear_points.txt"sv;
constexpr auto clipboard_metadata_file = "Metadata/clipboard.json"sv;
constexpr auto relationships_file = "_rels/.rels"sv;
constexpr auto content_types_file = "[Content_Types].xml"sv;
constexpr auto content_types =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>"
    "<Default Extension=\"config\" ContentType=\"application/xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Default Extension=\"json\" ContentType=\"application/json\"/>"
    "<Default Extension=\"txt\" ContentType=\"text/plain\"/>"
    "<Default Extension=\"svg\" ContentType=\"image/svg+xml\"/>"
    "</Types>"sv;
constexpr auto relationships =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" "
    "Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>"
    "</Relationships>"sv;

bool fail(std::string& error, const std::string& message)
{
    error = message;
    return false;
}

class Workspace
{
public:
    Workspace()
    {
        const fs::path root = fs::temp_directory_path();
        for (int attempt = 0; attempt < 8; ++attempt) {
            m_path = root / fs::unique_path("bambu-clipboard-%%%%%%%%%%%%%%%%");
#ifdef _WIN32
            if (fs::create_directory(m_path))
                return;
#else
            if (::mkdir(m_path.c_str(), S_IRWXU) == 0)
                return;
            if (errno != EEXIST)
                break;
#endif
        }
        throw std::runtime_error("Cannot create clipboard workspace");
    }

    ~Workspace()
    {
        boost::system::error_code error;
        fs::remove_all(m_path, error);
    }

    fs::path file() const { return m_path / "objects.3mf"; }
    std::string path() const { return m_path.string(); }

private:
    fs::path m_path;
};

struct ZipReader
{
    mz_zip_archive archive{};
    ~ZipReader() { if (archive.m_pState) close_zip_reader(&archive); }
};

struct ZipWriter
{
    mz_zip_archive archive{};
    ~ZipWriter() { if (archive.m_pState) mz_zip_writer_end(&archive); }
};

struct ScratchModel
{
    explicit ScratchModel(const Workspace* workspace) { if (workspace) model.set_backup_path(workspace->path()); }
    ~ScratchModel() { model.set_backup_path("detach"); }
    Model model;
};

bool is_svg(std::string_view name)
{
    constexpr auto prefix = "3D/clipboard-"sv;
    constexpr auto suffix = ".svg"sv;
    if (name.size() <= prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix ||
        name.substr(name.size() - suffix.size()) != suffix)
        return false;
    const auto index = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    return index.size() <= 4 && index.find_first_not_of("0123456789") == std::string_view::npos;
}

bool is_native_object_entry(std::string_view name)
{
    return name == model_file || name == settings_file ||
        name == "Metadata/layer_config_ranges.xml"sv ||
        name == brim_points_file || name == "Metadata/cut_information.xml"sv ||
        is_svg(name);
}

bool valid_entry(mz_zip_archive& archive, mz_uint index, mz_zip_archive_file_stat& entry)
{
    return mz_zip_reader_file_stat(&archive, index, &entry) && entry.m_is_supported &&
        !entry.m_is_directory && !entry.m_is_encrypted &&
        mz_zip_reader_get_filename(&archive, index, nullptr, 0) == std::strlen(entry.m_filename) + 1;
}

std::string extract(mz_zip_archive& archive, const mz_zip_archive_file_stat& entry)
{
    std::string data(static_cast<std::size_t>(entry.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&archive, entry.m_file_index, data.data(), data.size(), 0))
        throw std::runtime_error("Invalid clipboard archive entry");
    return data;
}

bool integer(std::string_view text, int& value)
{
    if (text.empty())
        return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool number(std::string_view text, double& value)
{
    if (text.empty())
        return false;
    const auto result = fast_float::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() && std::isfinite(value);
}

std::string_view take_field(std::string_view& text, char separator)
{
    const auto end = text.find(separator);
    const auto field = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    return field;
}

bool valid_brim_points(std::string_view data)
{
    constexpr auto version_key = "brim_points_format_version="sv;
    constexpr auto object_key = "object_id="sv;
    int version = 0;
    if (data.substr(0, version_key.size()) == version_key) {
        data.remove_prefix(version_key.size());
        if (!integer(take_field(data, '\n'), version) || (version != 0 && version != 1))
            return false;
    }
    if (data.empty())
        return false;

    // The native importer reads each point as a fixed-width group of fields.
    while (!data.empty()) {
        auto points = take_field(data, '\n');
        if (points.substr(0, object_key.size()) != object_key)
            return false;
        points.remove_prefix(object_key.size());
        int object_id = 0;
        if (!integer(take_field(points, '|'), object_id) || object_id < 1 || object_id > max_objects ||
            points.empty() || points.back() == ' ')
            return false;

        while (!points.empty()) {
            for (int coordinate = 0; coordinate < 4; ++coordinate) {
                double value = 0.;
                if (!number(take_field(points, ' '), value) || std::abs(value) > std::numeric_limits<float>::max())
                    return false;
            }
            int volume_index = 0;
            if (version == 1 && !integer(take_field(points, ' '), volume_index))
                return false;
        }
    }
    return true;
}

bool transform(std::string_view text)
{
    Eigen::Matrix3d linear;
    for (int index = 0; index < 12; ++index) {
        const auto begin = text.find_first_not_of(' ');
        if (begin == std::string_view::npos)
            return false;
        text.remove_prefix(begin);
        const auto end = text.find(' ');
        double value = 0.;
        if (!number(text.substr(0, end), value))
            return false;
        if (index < 9)
            linear(index % 3, index / 3) = value;
        text.remove_prefix(end == std::string_view::npos ? text.size() : end);
    }
    const double determinant = linear.determinant();
    return text.find_first_not_of(' ') == std::string_view::npos && std::isfinite(determinant) && determinant != 0.;
}

std::string_view attribute(const XML_Char** attributes, std::string_view key)
{
    for (; *attributes; attributes += 2)
        if (key == attributes[0])
            return attributes[1];
    return {};
}

// The clipboard encoder writes one model part containing meshes, one level of
// component references, and build items. Check counts and references before
// handing those bytes to the full project importer.
enum class XmlKind { Model, Metadata, LayerRanges };

class ModelXml
{
public:
    explicit ModelXml(XML_Parser parser, XmlKind kind)
        : m_parser(parser), m_geometry(kind == XmlKind::Model), m_layer_ranges(kind == XmlKind::LayerRanges) {}

    static void XMLCALL start(void* user, const XML_Char* tag, const XML_Char** attributes)
    {
        auto& self = *static_cast<ModelXml*>(user);
        try {
            if (!self.start_element(tag, attributes))
                XML_StopParser(self.m_parser, XML_FALSE);
        } catch (...) {
            XML_StopParser(self.m_parser, XML_FALSE);
        }
    }

    static void XMLCALL end(void* user, const XML_Char* tag)
    {
        auto& self = *static_cast<ModelXml*>(user);
        --self.m_depth;
        if (self.m_geometry && "object"sv == tag)
            self.m_object = 0;
    }

    static void XMLCALL doctype(void* user, const XML_Char*, const XML_Char*, const XML_Char*, int)
    {
        XML_StopParser(static_cast<ModelXml*>(user)->m_parser, XML_FALSE);
    }

    bool complete() const
    {
        return !m_geometry || (m_items > 0 && m_triangles > 0 &&
            std::all_of(m_resources.begin(), m_resources.end(), [](const auto& entry) { return entry.second.used; }));
    }

private:
    struct Resource
    {
        int vertices = 0;
        int triangles = 0;
        bool mesh = false;
        bool vertex_list = false;
        bool triangle_list = false;
        bool components = false;
        bool used = false;
    };

    bool start_element(std::string_view tag, const XML_Char** attributes)
    {
        if (tag.size() > 128 || m_depth == static_cast<int>(m_tags.size()))
            return false;
        const std::string_view parent = m_depth > 0 ? std::string_view(m_tags[m_depth - 1]) : std::string_view{};
        m_tags[m_depth++] = tag;
        if (!m_geometry) {
            if (m_layer_ranges && parent == "object"sv && tag == "range"sv) {
                double low, high;
                return number(attribute(attributes, "min_z"), low) && number(attribute(attributes, "max_z"), high) &&
                    low >= 0. && high > low;
            }
            if (tag == "BambuStudioShape"sv || tag == "slic3rpe:shape"sv) {
                const auto svg = attribute(attributes, "filepath3mf");
                return attribute(attributes, "filepath").empty() && (svg.empty() || is_svg(svg));
            }
            if (tag == "metadata"sv && attribute(attributes, "key") == "source_file"sv)
                return attribute(attributes, "value").find_first_of("/\\:") == std::string_view::npos;
            return tag != "plate"sv && tag != "model_instance"sv;
        }

        if (m_depth == 1)
            return tag == "model"sv && attribute(attributes, "unit") == "millimeter"sv;
        if (tag == "object") {
            return parent == "resources" && m_object == 0 && m_resources.size() < max_objects &&
                integer(attribute(attributes, "id"), m_object) && m_object > 0 &&
                m_resources.emplace(m_object, Resource{}).second;
        }
        if (tag == "item") {
            int id = 0;
            if (parent != "build" || ++m_items > max_instances || !integer(attribute(attributes, "objectid"), id) ||
                !attribute(attributes, "p:path").empty() || !transform(attribute(attributes, "transform")))
                return false;
            const auto item = m_resources.find(id);
            if (item == m_resources.end() || !item->second.components)
                return false;
            item->second.used = true;
            return true;
        }
        if (tag == "metadata" || tag == "resources" || tag == "build") {
            return parent == "model";
        }

        if (m_object == 0)
            return false;
        auto& object = m_resources.at(m_object);
        if (tag == "mesh") {
            if (parent != "object" || object.mesh || object.components)
                return false;
            object.mesh = true;
            return true;
        }
        if (tag == "vertices") {
            if (parent != "mesh" || object.vertex_list)
                return false;
            object.vertex_list = true;
            return true;
        }
        if (tag == "triangles") {
            if (parent != "mesh" || !object.vertex_list || object.triangle_list)
                return false;
            object.triangle_list = true;
            return true;
        }
        if (tag == "components") {
            if (parent != "object" || object.mesh || object.components)
                return false;
            object.components = true;
            return true;
        }
        if (tag == "component") {
            int id = 0;
            if (parent != "components" || !integer(attribute(attributes, "objectid"), id) ||
                !attribute(attributes, "p:path").empty() || !transform(attribute(attributes, "transform")))
                return false;
            const auto component = m_resources.find(id);
            if (component == m_resources.end() || component->second.triangles == 0 || component->second.used)
                return false;
            component->second.used = true;
            return true;
        }
        if (tag == "vertex") {
            if (parent != "vertices")
                return false;
            for (const auto name : {"x", "y", "z"}) {
                double coordinate = 0.;
                if (!number(attribute(attributes, name), coordinate) ||
                    std::abs(coordinate) > static_cast<double>(std::numeric_limits<float>::max()))
                    return false;
            }
            ++object.vertices;
            return ++m_vertices <= max_vertices;
        }

        if (tag != "triangle" || parent != "triangles")
            return false;
        for (const auto name : {"v1", "v2", "v3"}) {
            int index = 0;
            if (!integer(attribute(attributes, name), index) || index < 0 || index >= object.vertices)
                return false;
        }
        for (const auto name : {"paint_supports", "paint_fuzzy_skin", "paint_seam", "paint_color"}) {
            const auto paint = attribute(attributes, name);
            if (paint.size() > max_paint_per_facet || paint.size() > max_paint_nibbles - m_paint_nibbles ||
                paint.find_first_not_of("0123456789ABCDEF") != std::string_view::npos)
                return false;
            m_paint_nibbles += paint.size();
        }
        ++object.triangles;
        return ++m_triangles <= max_triangles;
    }

    XML_Parser m_parser;
    bool m_geometry;
    bool m_layer_ranges;
    int m_depth = 0;
    int m_object = 0;
    int m_items = 0;
    int m_vertices = 0;
    int m_triangles = 0;
    std::size_t m_paint_nibbles = 0;
    std::array<std::string, 32> m_tags;
    std::map<int, Resource> m_resources;
};

bool valid_xml(std::string_view data, XmlKind kind)
{
    std::unique_ptr<std::remove_pointer_t<XML_Parser>, decltype(&XML_ParserFree)>
        parser(XML_ParserCreate(nullptr), &XML_ParserFree);
    if (!parser)
        return false;

    ModelXml checker(parser.get(), kind);
    XML_SetUserData(parser.get(), &checker);
    XML_SetElementHandler(parser.get(), ModelXml::start, ModelXml::end);
    XML_SetStartDoctypeDeclHandler(parser.get(), ModelXml::doctype);
    return XML_Parse(parser.get(), data.data(), static_cast<int>(data.size()), XML_TRUE) == XML_STATUS_OK &&
        checker.complete();
}

bool validate_archive(const Bytes& bytes, Json& metadata)
{
    if (bytes.empty() || bytes.size() > max_clipboard_bytes)
        return false;

    ZipReader zip;
    auto& archive = zip.archive;
    if (!mz_zip_reader_init_mem(&archive, bytes.data(), bytes.size(), 0))
        return false;

    const mz_uint size = mz_zip_reader_get_num_files(&archive);
    if (size > max_entries)
        return false;

    std::set<std::string> seen;
    std::size_t expanded = 0;
    for (mz_uint index = 0; index < size; ++index) {
        mz_zip_archive_file_stat entry{};
        if (!valid_entry(archive, index, entry))
            return false;

        const std::string_view name(entry.m_filename);
        if ((!is_native_object_entry(name) && name != relationships_file && name != content_types_file &&
             name != clipboard_metadata_file) ||
            !seen.insert(std::string(name)).second || entry.m_uncomp_size > max_expanded_bytes - expanded ||
            (name != model_file && entry.m_uncomp_size > max_metadata_bytes) ||
            !mz_zip_validate_file(&archive, index, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY))
            return false;
        expanded += static_cast<std::size_t>(entry.m_uncomp_size);

        const auto data = extract(archive, entry);
        if ((name == relationships_file && data != relationships) || (name == content_types_file && data != content_types))
            return false;
        if (name == clipboard_metadata_file) {
            metadata = Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
                if (depth > 8)
                    throw std::runtime_error("Invalid clipboard metadata");
                return true;
            });
        } else if (name == model_file || name == settings_file ||
                   name == "Metadata/layer_config_ranges.xml"sv || name == "Metadata/cut_information.xml"sv) {
            const auto kind = name == model_file ? XmlKind::Model :
                name == "Metadata/layer_config_ranges.xml"sv ? XmlKind::LayerRanges : XmlKind::Metadata;
            if (!valid_xml(data, kind))
                return false;
        } else if (name == brim_points_file && !valid_brim_points(data)) {
            return false;
        }
    }
    if (!seen.count(std::string(content_types_file)) || !seen.count(std::string(clipboard_metadata_file)) ||
        !metadata.is_object())
        return false;

    const auto& version = metadata.at("version");
    if (!version.is_number_integer() || (version != object_payload_version && version != plate_payload_version) ||
        (version == object_payload_version && (metadata.contains("plates") || metadata.contains("instance_plates"))))
        return false;
    const auto& objects = metadata.at("objects");
    if (!objects.is_array() || objects.size() > max_objects)
        return false;
    if (objects.empty())
        return version == plate_payload_version && seen.size() == 2;
    return seen.count(std::string(model_file)) && seen.count(std::string(settings_file)) &&
        seen.count(std::string(relationships_file));
}

bool make_clipboard_archive(const fs::path& file, const std::string& metadata, Bytes& bytes)
{
    if ((!file.empty() && fs::file_size(file) > max_clipboard_bytes) || metadata.size() > max_metadata_bytes)
        return false;

    ZipReader input;
    ZipWriter output;
    if (!mz_zip_writer_init_heap(&output.archive, 0, 0))
        return false;

    if (!file.empty()) {
        if (!open_zip_reader(&input.archive, file.string()))
            return false;
        for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&input.archive); ++index) {
            mz_zip_archive_file_stat entry{};
            if (!valid_entry(input.archive, index, entry))
                return false;
            if (is_native_object_entry(entry.m_filename) &&
                !mz_zip_writer_add_from_zip_reader(&output.archive, &input.archive, index))
                return false;
        }
    }

    if (!mz_zip_writer_add_mem(&output.archive, content_types_file.data(), content_types.data(), content_types.size(), MZ_DEFAULT_COMPRESSION) ||
        (!file.empty() && !mz_zip_writer_add_mem(&output.archive, relationships_file.data(), relationships.data(), relationships.size(), MZ_DEFAULT_COMPRESSION)) ||
        !mz_zip_writer_add_mem(&output.archive, clipboard_metadata_file.data(), metadata.data(), metadata.size(), MZ_DEFAULT_COMPRESSION))
        return false;

    void* data = nullptr;
    std::size_t size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&output.archive, &data, &size))
        return false;
    std::unique_ptr<void, decltype(&mz_free)> storage(data, &mz_free);
    if (size > max_clipboard_bytes)
        return false;
    const auto* first = static_cast<const unsigned char*>(storage.get());
    bytes.assign(first, first + size);
    return true;
}

std::string_view recipe_field(std::string_view& text)
{
    const auto field = take_field(text, ',');
    const auto first = field.find_first_not_of(" \t");
    return first == field.npos ? std::string_view{} : field.substr(first, field.find_last_not_of(" \t") - first + 1);
}

bool recipe_number(std::string_view field, double& value)
{
    if (!field.empty() && field.front() == '+') {
        field.remove_prefix(1);
        if (!field.empty() && field.front() == '-')
            return false;
    }
    return number(field, value);
}

bool valid_ratio_list(std::string_view text, std::size_t count, bool fractional)
{
    if (text.empty())
        return true; // The native mixer supplies equal ratios or its default gradient range.
    if (text.size() > max_recipe_text || static_cast<std::size_t>(std::count(text.begin(), text.end(), ',')) + 1 != count)
        return false;
    double sum = 0.;
    for (std::size_t i = 0; i < count; ++i) {
        double value;
        if (!recipe_number(recipe_field(text), value) || value <= 0. || (fractional && value >= 1.))
            return false;
        sum += value;
    }
    return std::isfinite(sum);
}

bool valid_gradient_curve(std::string_view text)
{
    if (text.empty())
        return true;
    if (text.size() > max_recipe_text || text.back() == '|' || text.find('|') == text.npos)
        return false;
    while (!text.empty()) {
        auto point = take_field(text, '|');
        const auto fields = std::count(point.begin(), point.end(), ',') + 1;
        if (fields != 2 && fields != 4)
            return false;
        for (int i = 0; i < fields; ++i) {
            const auto field = recipe_field(point);
            if (i >= 2 && (field.empty() || boost::iequals(field, "nan"sv)))
                continue; // Optional tangents use the mixer's default interpolation.
            double value;
            if (!recipe_number(field, value) || (i < 2 && (value < 0. || value > 1.)))
                return false;
        }
    }
    return true;
}

bool valid_filaments(const std::vector<Filament>& filaments)
{
    std::set<int> ids;
    std::set<int> physical_ids;
    for (const auto& filament : filaments) {
        if (filament.id < 1 || filament.id > static_cast<int>(MAX_FILAMENT_COUNT) ||
            filament.material.size() > 256 || filament.color.size() > 64 || filament.preset_name.size() > 1024 ||
            std::any_of(filament.preset_name.begin(), filament.preset_name.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }) ||
            !ids.insert(filament.id).second || filament.preset_parameters.size() > max_preset_parameters)
            return false;
        for (const auto& [key, value] : filament.preset_parameters)
            if (!is_portable_filament_parameter(key) || !std::isfinite(value))
                return false;
        if (filament.variant_parameters.size() > max_filament_variants ||
            (filament.is_mixed && !filament.variant_parameters.empty()))
            return false;
        for (const auto& [variant, settings] : filament.variant_parameters) {
            if (!is_portable_filament_variant(variant) || settings.empty() || settings.size() > max_preset_parameters)
                return false;
            for (const auto& [key, value] : settings)
                if (!is_portable_filament_variant_parameter(key) || !std::isfinite(value))
                    return false;
        }
        if (!filament.is_mixed)
            physical_ids.insert(filament.id);
        if (const auto& details = filament.color_details; details &&
            (details->colors.size() > max_filament_colors || details->colors.size() == 1 ||
             (details->is_gradient && details->colors.empty()) ||
             std::any_of(details->colors.begin(), details->colors.end(),
                         [](const std::string& color) { return color.empty() || color.size() > 64; })))
            return false;
    }
    for (const auto& filament : filaments) {
        if (!filament.mixed)
            continue; // Legacy mixed descriptors contain no recipe.
        const auto& recipe = *filament.mixed;
        if (!filament.is_mixed || recipe.components.size() < 2 || recipe.components.size() > MAX_FILAMENT_COUNT ||
            (recipe.gradient && recipe.components.size() != 2) ||
            !std::all_of(recipe.components.begin(), recipe.components.end(), [&](int id) { return physical_ids.count(id) != 0; }) ||
            !valid_ratio_list(recipe.ratios, recipe.components.size(), false) ||
            !valid_ratio_list(recipe.gradient_range, 2, true) || !valid_gradient_curve(recipe.gradient_curve))
            return false;
    }
    return true;
}

bool read_filament_preset(const Json& row, Filament& filament)
{
    if (!row.is_array() || (row.size() != 3 && row.size() != 4) || !row[0].is_string() || !row[1].is_object() ||
        row[1].size() > max_preset_parameters)
        return false;
    filament.preset_name = row[0].get<std::string>();
    for (auto it = row[1].begin(); it != row[1].end(); ++it) {
        if (!it.value().is_number())
            return false;
        filament.preset_parameters.emplace(it.key(), it.value().get<double>());
    }
    if (row.size() == 4) {
        const auto& variants = row[3];
        if (!variants.is_object() || variants.size() > max_filament_variants)
            return false;
        for (auto variant = variants.begin(); variant != variants.end(); ++variant) {
            if (!variant.value().is_object() || variant.value().size() > max_preset_parameters)
                return false;
            auto& settings = filament.variant_parameters[variant.key()];
            for (auto setting = variant.value().begin(); setting != variant.value().end(); ++setting) {
                if (!setting.value().is_number())
                    return false;
                settings.emplace(setting.key(), setting.value().get<double>());
            }
        }
    }
    const auto& mix = row[2];
    if (mix.is_null())
        return true;
    if (!mix.is_array() || mix.size() != 6 || !mix[0].is_array() || mix[0].size() > MAX_FILAMENT_COUNT ||
        !mix[1].is_string() || !mix[2].is_boolean() || !mix[3].is_string() || !mix[4].is_string() || !mix[5].is_boolean())
        return false;
    auto& recipe = filament.mixed.emplace();
    for (const auto& id : mix[0]) {
        if (!id.is_number_unsigned() || id.get<std::uint64_t>() < 1 || id.get<std::uint64_t>() > MAX_FILAMENT_COUNT)
            return false;
        recipe.components.push_back(id.get<int>());
    }
    recipe.ratios = mix[1].get<std::string>();
    recipe.gradient = mix[2].get<bool>();
    recipe.gradient_range = mix[3].get<std::string>();
    recipe.gradient_curve = mix[4].get<std::string>();
    recipe.per_part_gradient = mix[5].get<bool>();
    return true;
}

Json extruder(const ModelConfig& config)
{
    const auto* option = dynamic_cast<const ConfigOptionInt*>(config.option("extruder"));
    return option ? Json(option->getInt()) : Json(nullptr);
}

bool restore_extruder(ModelConfig& config, const Json& value)
{
    if (value.is_null()) {
        config.erase("extruder");
        return true;
    }
    if (!value.is_number_integer())
        return false;
    const auto id = value.get<std::int64_t>();
    if (id < std::numeric_limits<int>::min() || id > std::numeric_limits<int>::max())
        return false;
    config.set_key_value("extruder", new ConfigOptionInt(static_cast<int>(id)));
    return true;
}

bool usable_model(const Model& model)
{
    std::size_t resources = model.objects.size();
    std::size_t instances = 0;
    std::size_t vertices = 0;
    std::size_t triangles = 0;
    for (const ModelObject* object : model.objects) {
        if (!object || object->instances.empty() || object->volumes.empty() || !object->origin_translation.allFinite())
            return false;
        resources += object->volumes.size();
        instances += object->instances.size();
        if (resources > max_objects || instances > max_instances)
            return false;

        for (const auto& [range, config] : object->layer_config_ranges) {
            const auto* height = dynamic_cast<const ConfigOptionFloat*>(config.option("layer_height"));
            if (!std::isfinite(range.first) || !std::isfinite(range.second) || range.first < 0. ||
                range.second <= range.first || !height || !std::isfinite(height->value) || height->value <= 0.)
                return false;
        }

        for (const ModelInstance* instance : object->instances)
            if (!instance || !instance->get_matrix().matrix().allFinite())
                return false;

        bool has_model_part = false;
        for (const ModelVolume* volume : object->volumes) {
            if (!volume || volume->mesh().empty() || !volume->get_matrix().matrix().allFinite())
                return false;
            has_model_part |= volume->is_model_part();
            vertices += volume->mesh().its.vertices.size();
            triangles += volume->mesh().its.indices.size();
            if (vertices > max_vertices || triangles > max_triangles)
                return false;
        }
        if (!has_model_part)
            return false;
    }
    return !model.objects.empty();
}

bool valid_plate_name(std::string_view name)
{
    return name.size() <= max_plate_name_bytes && name.find('\0') == std::string_view::npos;
}

bool valid_source_layout(const PlateLayout& layout, const Model& model)
{
    if (layout.plates.empty() || layout.plates.size() > PartPlateList::MAX_PLATES_COUNT ||
        layout.instance_plates.size() != model.objects.size())
        return false;

    for (const auto& plate : layout.plates)
        if (!valid_plate_name(plate.name) || !std::isfinite(plate.origin[0]) || !std::isfinite(plate.origin[1]))
            return false;

    for (std::size_t i = 0; i < layout.instance_plates.size(); ++i) {
        const auto& row = layout.instance_plates[i];
        if (row.size() != model.objects[i]->instances.size() ||
            std::any_of(row.begin(), row.end(), [&](std::size_t plate) { return plate >= layout.plates.size(); }))
            return false;
    }
    return true;
}

bool read_layout(const Json& metadata, PlateLayout& layout)
{
    const auto& names = metadata.at("plates");
    const auto& rows = metadata.at("instance_plates");
    const auto& objects = metadata.at("objects");
    if (!names.is_array() || names.empty() || names.size() > PartPlateList::MAX_PLATES_COUNT ||
        !rows.is_array() || rows.size() != objects.size())
        return false;

    for (const auto& name : names) {
        if (!name.is_string() || !valid_plate_name(name.get_ref<const std::string&>()))
            return false;
        layout.plates.push_back({name.get<std::string>()});
    }

    std::size_t instance_count = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const auto& object = objects[i];
        if (!object.is_array() || object.size() != 4 || !object[2].is_array() || !row.is_array() ||
            row.empty() || row.size() != object[2].size() || row.size() > max_instances - instance_count)
            return false;
        instance_count += row.size();
        auto& membership = layout.instance_plates.emplace_back();
        membership.reserve(row.size());
        for (const auto& value : row) {
            if (!value.is_number_unsigned() || value.get<std::uint64_t>() >= layout.plates.size())
                return false;
            membership.push_back(value.get<std::size_t>());
        }
    }
    return true;
}

bool stage_selection(const Model& selection, Model& staged, const Vec3d& source_plate_origin,
                     const PlateLayout* layout, Json& metadata, std::string& error)
{
    auto& objects = metadata["objects"];
    objects = Json::array();
    auto& origins = metadata["origin_translations"];
    origins = Json::array();
    // Native 3MF stores only instance printability. Older clipboard readers must
    // also keep every instance of a disabled object out of the print.
    const bool has_disabled_objects = std::any_of(selection.objects.begin(), selection.objects.end(),
        [](const ModelObject* object) { return !object->printable; });
    Json disabled_instance_flags = Json::array();
    unsigned int svg_index = 0;
    for (std::size_t object_index = 0; object_index < selection.objects.size(); ++object_index) {
        const auto* object = selection.objects[object_index];
        if (!object->sla_support_points.empty() || !object->sla_drain_holes.empty())
            return fail(error, _u8L("Objects with SLA support points or drain holes can only be pasted in this window."));

        auto* copy = staged.add_object(*object);
        Json parts = Json::array();
        for (std::size_t i = 0; i < copy->volumes.size(); ++i) {
            parts.push_back(extruder(object->volumes[i]->config));
            // The native writer keeps only the basename. A colon is legal in a
            // POSIX basename but cannot travel as a portable source filename.
            auto& source_file = copy->volumes[i]->source.input_file;
            const auto basename = std::string_view(source_file).substr(source_file.find_last_of("/\\") + 1);
            if (basename.find(':') != std::string_view::npos)
                source_file.clear();
            auto& shape = copy->volumes[i]->emboss_shape;
            if (!shape || !shape->svg_file)
                continue;

            auto& svg = *shape->svg_file;
            if (svg.path.empty() && svg.path_in_3mf.empty() && !svg.file_data &&
                !copy->volumes[i]->get_text_info().m_text.empty()) {
                shape->svg_file.reset();
                continue;
            }
            if (!svg.file_data && !svg.path.empty()) {
                boost::nowide::ifstream file(svg.path, std::ios::binary | std::ios::ate);
                const auto size = file.tellg();
                if (size > 0 && size <= static_cast<std::streamsize>(max_metadata_bytes)) {
                    svg.file_data = std::make_shared<std::string>(static_cast<std::size_t>(size), '\0');
                    if (!file.seekg(0).read(svg.file_data->data(), static_cast<std::streamsize>(size)))
                        svg.file_data.reset();
                }
            }
            if (!svg.file_data || svg.file_data->empty() || svg.file_data->size() > max_metadata_bytes)
                return fail(error, _u8L("An editable SVG source is missing or too large to copy."));

            svg.path.clear();
            svg.path_in_3mf = "3D/clipboard-" + std::to_string(svg_index++) + ".svg";
        }

        Json transforms = Json::array();
        Json instance_flags = nullptr;
        for (std::size_t i = 0; i < copy->instances.size(); ++i) {
            ModelInstance* instance = copy->instances[i];
            if (!object->printable) {
                instance_flags.push_back(instance->printable);
                instance->printable = false;
            }
            Vec3d origin = source_plate_origin;
            if (layout) {
                const auto& plate = layout->plates[layout->instance_plates[object_index][i]];
                origin = Vec3d(plate.origin[0], plate.origin[1], 0.);
            }
            const Vec3d offset = instance->get_offset() - origin;
            if (!offset.allFinite())
                return fail(error, _u8L("An object has an invalid position and could not be copied."));
            instance->set_offset(offset);
            const auto& matrix = instance->get_matrix().matrix();
            Json transform = Json::array();
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 3; ++row)
                    transform.push_back(matrix(row, column));
            transforms.push_back(std::move(transform));
        }
        copy->invalidate_bounding_box();
        // The native layer profile file rounds to six decimal places and the
        // importer drops profiles with exactly two height pairs.
        const auto profile = object->layer_height_profile.get();
        if (!valid_layer_height_profile(profile))
            return fail(error, _u8L("An object has an invalid layer height profile and could not be copied."));
        copy->layer_height_profile.clear();
        objects.push_back(Json::array({extruder(object->config), std::move(parts), std::move(transforms), profile}));
        const auto& object_origin = object->origin_translation;
        origins.push_back(Json::array({object_origin.x(), object_origin.y(), object_origin.z()}));
        if (has_disabled_objects)
            disabled_instance_flags.push_back(std::move(instance_flags));
    }
    if (has_disabled_objects)
        metadata["disabled_object_instance_flags"] = std::move(disabled_instance_flags);
    return true;
}

bool restore_build_offset(const Vec3d& saved, Vec3d& rounded)
{
    // Match the native build writer's precision before measuring an imported volume's folded offset.
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(std::numeric_limits<float>::max_digits10);
    out << saved.x() << ' ' << saved.y() << ' ' << saved.z();
    const auto text = out.str();
    std::string_view fields = text;
    for (int axis = 0; axis < 3; ++axis)
        if (!number(take_field(fields, ' '), rounded(axis)))
            return false;
    return true;
}

bool apply_metadata(const Json& metadata, Model& model, const std::string& path, std::vector<Filament>& filaments)
{
    const auto& palette = metadata.at("filaments");
    if (!palette.is_array() || palette.size() > MAX_FILAMENT_COUNT)
        return false;
    const auto color_details = metadata.find("filament_color_details");
    if (color_details != metadata.end() && (!color_details->is_array() || color_details->size() != palette.size()))
        return false;
    const auto presets = metadata.find("filament_presets");
    if (presets != metadata.end() && (!presets->is_array() || presets->size() != palette.size()))
        return false;
    for (std::size_t i = 0; i < palette.size(); ++i) {
        const auto& entry = palette[i];
        if (!entry.is_array() || entry.size() != 4 || !entry[0].is_number_integer() ||
            entry[0].get<std::int64_t>() < 1 || entry[0].get<std::int64_t>() > static_cast<std::int64_t>(MAX_FILAMENT_COUNT) ||
            !entry[1].is_string() || !entry[2].is_string() || !entry[3].is_boolean())
            return false;
        Filament filament{entry[0].get<int>(), entry[1].get<std::string>(), entry[2].get<std::string>(), entry[3].get<bool>()};
        if (color_details != metadata.end()) {
            const auto& details = (*color_details)[i];
            if (!details.is_null()) {
                if (!details.is_array() || details.size() != 2 || !details[0].is_boolean() || !details[1].is_array() ||
                    details[1].size() > max_filament_colors || !std::all_of(details[1].begin(), details[1].end(),
                                                         [](const Json& color) { return color.is_string(); }))
                    return false;
                filament.color_details = FilamentColorDetails{details[0].get<bool>(), details[1].get<std::vector<std::string>>()};
            }
        }
        if (presets != metadata.end() && !read_filament_preset((*presets)[i], filament))
            return false;
        filaments.push_back(std::move(filament));
    }
    if (!valid_filaments(filaments))
        return false;

    const auto& objects = metadata.at("objects");
    if (!objects.is_array() || objects.size() != model.objects.size())
        return false;
    const auto origins = metadata.find("origin_translations");
    if (origins != metadata.end() && (!origins->is_array() || origins->size() != objects.size()))
        return false;
    const auto disabled_flags = metadata.find("disabled_object_instance_flags");
    if (disabled_flags != metadata.end() && (!disabled_flags->is_array() || disabled_flags->size() != objects.size()))
        return false;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        auto& object = *model.objects[i];
        const auto& entry = objects[i];
        if (!entry.is_array() || entry.size() != 4 || !restore_extruder(object.config, entry[0]) ||
            !entry[1].is_array() || entry[1].size() != object.volumes.size() ||
            !entry[2].is_array() || entry[2].size() != object.instances.size() ||
            !entry[3].is_array())
            return false;

        auto profile = entry[3].get<std::vector<coordf_t>>();
        if (!valid_layer_height_profile(profile))
            return false;
        object.layer_height_profile.set(std::move(profile));

        if (disabled_flags != metadata.end() && !(*disabled_flags)[i].is_null()) {
            const auto& flags = (*disabled_flags)[i];
            if (!flags.is_array() || flags.size() != object.instances.size() ||
                !std::all_of(flags.begin(), flags.end(), [](const Json& flag) { return flag.is_boolean(); }))
                return false;
            object.printable = false;
            for (std::size_t instance = 0; instance < flags.size(); ++instance)
                object.instances[instance]->printable = flags[instance].get<bool>();
        }

        if (origins != metadata.end()) {
            const auto& origin = (*origins)[i];
            if (!origin.is_array() || origin.size() != 3 ||
                !std::all_of(origin.begin(), origin.end(), [](const Json& coordinate) { return coordinate.is_number(); }))
                return false;
            object.origin_translation = Vec3d(origin[0].get<double>(), origin[1].get<double>(), origin[2].get<double>());
            if (!object.origin_translation.allFinite())
                return false;
        }

        if (object.input_file == path)
            object.input_file.clear();
        for (std::size_t part = 0; part < object.volumes.size(); ++part) {
            auto& volume = *object.volumes[part];
            if (!restore_extruder(volume.config, entry[1][part]))
                return false;
            if (volume.source.input_file == path)
                volume.source.input_file.clear();
            if (volume.emboss_shape && volume.emboss_shape->svg_file) {
                auto& source = volume.emboss_shape->svg_file;
                if (source->path.empty() && source->path_in_3mf.empty() && !source->file_data &&
                    !volume.get_text_info().m_text.empty())
                    source.reset();
                else if (!source->path.empty() || !is_svg(source->path_in_3mf) || !source->file_data || source->file_data->empty())
                    return false;
            }
        }

        // The project build section rounds instance transforms to nine significant digits.
        // Only objects with one volume have its local offset folded into the instance by the importer.
        const bool single_volume = object.volumes.size() == 1;
        Vec3d local_shift = Vec3d::Zero();
        for (std::size_t instance = 0; instance < object.instances.size(); ++instance) {
            const auto& saved = entry[2][instance];
            if (!saved.is_array() || saved.size() != 12)
                return false;
            Transform3d matrix = Transform3d::Identity();
            for (int component = 0; component < 12; ++component) {
                if (!saved[component].is_number())
                    return false;
                matrix(component % 3, component / 3) = saved[component].get<double>();
            }
            auto& current = *object.instances[instance];
            const auto& imported = current.get_matrix();
            if (!matrix.matrix().allFinite() || !matrix.linear().isApprox(imported.linear(), 1e-7))
                return false;
            if (single_volume) {
                Vec3d rounded;
                if (!restore_build_offset(matrix.translation(), rounded))
                    return false;
                const Vec3d shift = imported.translation() - rounded;
                if (instance == 0)
                    local_shift = imported.linear().inverse() * shift;
                if (!local_shift.allFinite() ||
                    (imported.linear() * local_shift - shift).norm() > 1e-7 * std::max(1., shift.norm()))
                    return false;
            } else if (!imported.translation().isApprox(matrix.translation(), 1e-8)) {
                return false;
            }
            current.set_transformation(Geometry::Transformation(matrix));
        }
        if (single_volume && !local_shift.isZero(1e-7))
            object.volumes.front()->translate(local_shift);
        object.invalidate_bounding_box();
    }
    return true;
}

} // namespace

bool encode(const Model& model, const std::vector<Filament>& filaments, Bytes& bytes,
            std::string& error, const std::array<double, 2>& source_plate_origin, const PlateLayout* layout)
{
    error.clear();
    try {
        const bool has_objects = !model.objects.empty();
        const Vec3d origin(source_plate_origin[0], source_plate_origin[1], 0.);
        if (!origin.allFinite() || (has_objects ? !usable_model(model) : !layout) || !valid_filaments(filaments))
            return fail(error, _u8L("This selection cannot be copied. Try selecting fewer complete objects."));
        if (layout && !valid_source_layout(*layout, model))
            return fail(error, _u8L("The selected build plates contain invalid clipboard data."));

        Json metadata = {{"version", layout ? plate_payload_version : object_payload_version},
                         {"filaments", Json::array()}, {"objects", Json::array()}};
        auto& color_details = metadata["filament_color_details"] = Json::array();
        auto& presets = metadata["filament_presets"] = Json::array();
        for (const auto& filament : filaments) {
            metadata["filaments"].push_back({filament.id, filament.material, filament.color, filament.is_mixed});
            color_details.push_back(filament.color_details
                ? Json::array({filament.color_details->is_gradient, filament.color_details->colors})
                : Json(nullptr));
            Json recipe = nullptr;
            if (const auto& mix = filament.mixed)
                recipe = Json::array({mix->components, mix->ratios, mix->gradient, mix->gradient_range,
                                      mix->gradient_curve, mix->per_part_gradient});
            presets.push_back(Json::array({filament.preset_name, filament.preset_parameters, std::move(recipe)}));
            if (!filament.variant_parameters.empty())
                presets.back().push_back(filament.variant_parameters);
        }
        if (layout) {
            auto& names = metadata["plates"] = Json::array();
            for (const auto& plate : layout->plates)
                names.push_back(plate.name);
            metadata["instance_plates"] = layout->instance_plates;
        }

        std::optional<Workspace> workspace;
        fs::path native_file;
        if (has_objects) {
            workspace.emplace();
            ScratchModel staged(&*workspace);
            if (!stage_selection(model, staged.model, origin, layout, metadata, error))
                return false;

            native_file = workspace->file();
            const auto path = native_file.string();
            DynamicPrintConfig config;
            StoreParams params;
            params.path = path.c_str();
            params.model = &staged.model;
            params.config = &config;
            params.strategy = SaveStrategy::Silence | SaveStrategy::SkipStatic | SaveStrategy::SkipAuxiliary;
            if (!store_bbs_3mf(params))
                return fail(error, _u8L("The selected objects could not be packaged for copying. Try copying fewer objects."));
        }

        Bytes encoded;
        if (!make_clipboard_archive(native_file, metadata.dump(), encoded))
            return fail(error, _u8L("The selected objects could not be packaged for copying. Try copying fewer objects."));
        Json verified;
        if (!validate_archive(encoded, verified))
            return fail(error, _u8L("This selection exceeds a clipboard data limit or contains unsupported object data."));

        bytes = std::move(encoded);
        return true;
    } catch (const std::exception&) {
        return fail(error, _u8L("The selected objects could not be prepared for copying."));
    }
}

bool decode(const Bytes& bytes, Model& model, std::vector<Filament>& filaments, std::string& error, PlateLayout* layout,
            const Model* destination_model)
{
    error.clear();
    try {
        Json metadata;
        if (!validate_archive(bytes, metadata))
            return fail(error, _u8L("The clipboard contains invalid, unsupported, or oversized Bambu Studio object data."));

        PlateLayout decoded_layout;
        if (metadata.at("version") == plate_payload_version) {
            if (!layout)
                return fail(error, _u8L("The clipboard contains build plates that cannot be pasted here."));
            if (!read_layout(metadata, decoded_layout))
                return fail(error, _u8L("The clipboard contains invalid build plate data."));
        }

        const bool has_objects = !metadata.at("objects").empty();
        std::optional<Workspace> workspace;
        if (has_objects)
            workspace.emplace();
        ScratchModel scratch(workspace ? &*workspace : nullptr);
        auto& decoded = scratch.model;
        std::string path;
        if (workspace) {
            const auto native_file = workspace->file();
            fs::ofstream file(native_file, std::ios::binary);
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            file.close();
            if (!file)
                return fail(error, _u8L("The clipboard objects could not be written to temporary storage."));

            path = native_file.string();
            DynamicPrintConfig config;
            ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Disable);
            PlateDataPtrs plates;
            std::vector<Preset*> presets;
            bool is_bambu_3mf = false;
            Semver version;
            if (!load_bbs_3mf(path.c_str(), &config, &substitutions, &decoded, &plates, &presets,
                              &is_bambu_3mf, &version, nullptr, LoadStrategy::LoadModel) ||
                !is_bambu_3mf || !usable_model(decoded))
                return fail(error, _u8L("The clipboard objects could not be loaded. Copy them again from the source window."));
        }

        std::vector<Filament> decoded_filaments;
        if (!apply_metadata(metadata, decoded, path, decoded_filaments))
            return fail(error, _u8L("The clipboard objects could not be loaded. Copy them again from the source window."));

        if (destination_model) {
            // The names in the clipboard archive are local to that copy. Reserve names
            // against the destination before the pasted shapes can be saved together.
            std::set<std::string> used_paths;
            for (const auto* object : destination_model->objects)
                for (const auto* volume : object->volumes)
                    if (volume->emboss_shape && volume->emboss_shape->svg_file)
                        used_paths.insert(volume->emboss_shape->svg_file->path_in_3mf);
            size_t index = 0;
            for (auto* object : decoded.objects)
                for (auto* volume : object->volumes)
                    if (volume->emboss_shape && volume->emboss_shape->svg_file) {
                        std::string name;
                        do {
                            name = "3D/clipboard-" + std::to_string(index++) + ".svg";
                        } while (!used_paths.insert(name).second);
                        volume->emboss_shape->svg_file->path_in_3mf = std::move(name);
                    }
        }

        decoded.set_backup_path("detach");
        decoded.model_info.reset();
        decoded.profile_info.reset();
        decoded.design_info.reset();
        model = std::move(decoded);
        filaments = std::move(decoded_filaments);
        if (layout)
            *layout = std::move(decoded_layout);
        return true;
    } catch (const std::exception&) {
        return fail(error, _u8L("The clipboard contains invalid or unsupported Bambu Studio object data."));
    }
}

bool publish(const Model& model, const std::vector<Filament>& filaments,
             const std::array<double, 2>& source_plate_origin, std::string& error, const PlateLayout* layout)
{
    try {
        Bytes bytes;
        return encode(model, filaments, bytes, error, source_plate_origin, layout) && write_bytes(bytes, error);
    } catch (const std::exception&) {
        return fail(error, _u8L("The selected objects could not be copied to the clipboard."));
    }
}

bool read(Model& model, std::vector<Filament>& filaments, std::string& error, PlateLayout* layout,
          const Model* destination_model)
{
    try {
        Bytes bytes;
        return read_bytes(bytes, error) && decode(bytes, model, filaments, error, layout, destination_model);
    } catch (const std::exception&) {
        return fail(error, _u8L("The clipboard objects could not be read. Try pasting again."));
    }
}

#ifdef _WIN32
namespace {

UINT clipboard_format()
{
    static const UINT format = RegisterClipboardFormatW(L"BambuStudio.BuildPlateObjects.v1");
    return format;
}

struct OpenClipboardGuard
{
    explicit OpenClipboardGuard(HWND owner) : opened(OpenClipboard(owner) != FALSE) {}
    ~OpenClipboardGuard() { if (opened) CloseClipboard(); }
    const bool opened;
};

struct GlobalMemory
{
    HGLOBAL handle;
    ~GlobalMemory() { if (handle) GlobalFree(handle); }
};

struct GlobalLockGuard
{
    explicit GlobalLockGuard(HGLOBAL handle) : handle(handle), data(GlobalLock(handle)) {}
    ~GlobalLockGuard() { if (data) GlobalUnlock(handle); }
    const HGLOBAL handle;
    void* const data;
};

} // namespace

bool available()
{
    const UINT format = clipboard_format();
    return format != 0 && IsClipboardFormatAvailable(format);
}

unsigned long sequence()
{
    return GetClipboardSequenceNumber();
}

bool write_bytes(const Bytes& bytes, std::string& error)
{
    const UINT format = clipboard_format();
    HWND owner = GetActiveWindow();
    if (!owner && wxTheApp && wxTheApp->GetTopWindow())
        owner = reinterpret_cast<HWND>(wxTheApp->GetTopWindow()->GetHandle());
    if (format == 0 || !owner)
        return fail(error, _u8L("Bambu Studio could not access the system clipboard. Try copying again."));
    if (bytes.empty() || bytes.size() > max_clipboard_bytes)
        return fail(error, _u8L("The selected objects exceed the clipboard size limit."));

    GlobalMemory memory{GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes.size())};
    if (!memory.handle)
        return fail(error, _u8L("The selected objects could not be copied to the clipboard."));
    {
        GlobalLockGuard lock(memory.handle);
        if (!lock.data)
            return fail(error, _u8L("The selected objects could not be copied to the clipboard."));
        std::memcpy(lock.data, bytes.data(), bytes.size());
    }

    OpenClipboardGuard clipboard(owner);
    if (!clipboard.opened)
        return fail(error, _u8L("The system clipboard is busy. Try copying again."));
    if (!EmptyClipboard() || !SetClipboardData(format, memory.handle))
        return fail(error, _u8L("The selected objects could not be copied to the clipboard."));

    memory.handle = nullptr; // The system owns the populated allocation.
    return true;
}

bool read_bytes(Bytes& bytes, std::string& error)
{
    const UINT format = clipboard_format();
    OpenClipboardGuard clipboard(nullptr);
    if (!clipboard.opened)
        return fail(error, _u8L("The system clipboard is busy. Try pasting again."));

    const HGLOBAL memory = format == 0 ? nullptr : GetClipboardData(format);
    if (!memory)
        return fail(error, _u8L("Copy complete objects from another Bambu Studio window, then try pasting again."));

    const std::size_t size = GlobalSize(memory);
    if (size == 0 || size > max_clipboard_bytes)
        return fail(error, _u8L("The clipboard contains invalid or oversized Bambu Studio object data."));

    GlobalLockGuard lock(memory);
    if (!lock.data)
        return fail(error, _u8L("The clipboard objects could not be read. Try pasting again."));
    const auto* data = static_cast<const unsigned char*>(lock.data);
    bytes.assign(data, data + size);
    return true;
}
#endif

} // namespace Slic3r::GUI::StudioObjectClipboard
