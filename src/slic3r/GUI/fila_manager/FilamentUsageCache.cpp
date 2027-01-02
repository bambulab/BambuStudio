#include "FilamentUsageCache.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

#include "libslic3r/Log.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"
#include "libslic3r/miniz_extension.hpp"

namespace Slic3r { namespace GUI {

namespace fs = boost::filesystem;
namespace pt = boost::property_tree;

std::string normalize_usage_color(const std::string& color)
{
    std::string hex = !color.empty() && color[0] == '#' ? color.substr(1) : color;
    if (hex.size() != 6 && hex.size() != 8) return {};
    hex.resize(6);
    for (char& c : hex) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return {};
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return "#" + hex;
}

bool FileUsage::complete() const
{
    return !plates.empty() &&
           std::all_of(expected_plates.begin(), expected_plates.end(), [this](int plate) { return plates.count(plate) > 0; });
}

std::vector<FilamentUsage> FileUsage::totals() const
{
    std::map<std::pair<std::string, std::string>, FilamentUsage> merged;
    for (const auto& [plate, filaments] : plates) {
        for (const FilamentUsage& f : filaments) {
            FilamentUsage& total = merged[{f.filament_id, f.color}];
            const double   grams = total.grams + f.grams;
            total                = f;
            total.grams          = grams;
        }
    }
    std::vector<FilamentUsage> out;
    for (auto& [key, usage] : merged) out.push_back(std::move(usage));
    return out;
}

std::optional<FileStamp> FileStamp::of(const std::string& path)
{
    boost::system::error_code size_ec, time_ec;
    FileStamp                 stamp;
    stamp.size  = fs::file_size(fs::path(path), size_ec);
    stamp.mtime = static_cast<std::int64_t>(fs::last_write_time(fs::path(path), time_ec));
    if (size_ec || time_ec) return std::nullopt;
    return stamp;
}

bool write_json_atomically(const std::string& path, const nlohmann::json& json)
{
    try {
        fs::create_directories(fs::path(path).parent_path());
        const std::string tmp = path + ".tmp";
        {
            boost::nowide::ofstream out(tmp);
            out << json.dump(1);
            out.close();
            if (!out) {
                BOOST_LOG_TRIVIAL(error) << "[FilamentPlan] can't write " << fs::path(path).filename().string();
                return false;
            }
        }
        if (const std::error_code ec = rename_file(tmp, path)) {
            BOOST_LOG_TRIVIAL(error) << "[FilamentPlan] can't replace " << fs::path(path).filename().string() << ": " << ec.message();
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "[FilamentPlan] write failed: " << e.what();
        return false;
    }
}

std::string read_3mf_entry(const std::string& path, const std::string& entry)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_reader(&zip, path)) return {};
    std::string content;
    const int   index = mz_zip_reader_locate_file(&zip, entry.c_str(), nullptr, 0);
    mz_zip_archive_file_stat stat;
    if (index >= 0 && mz_zip_reader_file_stat(&zip, index, &stat)) {
        content.resize(static_cast<size_t>(stat.m_uncomp_size));
        if (!mz_zip_reader_extract_to_mem(&zip, index, content.data(), content.size(), 0)) content.clear();
    }
    close_zip_reader(&zip);
    return content;
}

// ---------- FilamentUsageCache ----------

FilamentUsageCache::FilamentUsageCache(std::string storage_path) : m_storage_path(std::move(storage_path)) { load(); }

void FilamentUsageCache::load()
{
    boost::nowide::ifstream in(m_storage_path);
    if (!in) return;
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        for (const auto& [md5, entry] : j.at("entries").items()) {
            FileUsage usage;
            entry.at("expected_plates").get_to(usage.expected_plates);
            for (const auto& [plate, filaments] : entry.at("plates").items()) {
                auto& list = usage.plates[std::stoi(plate)];
                for (const auto& f : filaments)
                    list.push_back({f.at("filament_id"), f.at("type"), f.at("color"), f.at("grams")});
            }
            if (entry.contains("warnings"))
                for (const auto& [plate, warning] : entry["warnings"].items()) usage.warnings[std::stoi(plate)] = warning;
            m_entries.emplace(md5, std::move(usage));
        }
        for (const auto& [path, p] : j.at("paths").items())
            m_paths[path] = {{p.at("size"), p.at("mtime")}, p.at("md5")};
    } catch (const std::exception& e) {
        // It is only a cache: start over, the files will be read or sliced again.
        BOOST_LOG_TRIVIAL(warning) << "[FilamentPlan] ignoring unreadable usage cache: " << e.what();
        m_entries.clear();
        m_paths.clear();
    }
}

void FilamentUsageCache::save_locked() const
{
    nlohmann::json entries = nlohmann::json::object(), paths = nlohmann::json::object();
    for (const auto& [md5, usage] : m_entries) {
        nlohmann::json plates = nlohmann::json::object();
        for (const auto& [plate, filaments] : usage.plates) {
            nlohmann::json list = nlohmann::json::array();
            for (const FilamentUsage& f : filaments)
                list.push_back({{"filament_id", f.filament_id}, {"type", f.type}, {"color", f.color}, {"grams", f.grams}});
            plates[std::to_string(plate)] = std::move(list);
        }
        nlohmann::json warnings = nlohmann::json::object();
        for (const auto& [plate, warning] : usage.warnings) warnings[std::to_string(plate)] = warning;
        entries[md5] = {{"expected_plates", usage.expected_plates}, {"plates", std::move(plates)}, {"warnings", std::move(warnings)}};
    }
    for (const auto& [path, p] : m_paths)
        paths[path] = {{"size", p.stamp.size}, {"mtime", p.stamp.mtime}, {"md5", p.md5}};
    write_json_atomically(m_storage_path, {{"studio_version", SLIC3R_VERSION}, {"entries", std::move(entries)}, {"paths", std::move(paths)}});
}

std::string FilamentUsageCache::known_checksum(const std::string& path) const
{
    const std::optional<FileStamp> stamp = FileStamp::of(path);
    std::lock_guard<std::mutex>    lock(m_mutex);
    const auto                     it = m_paths.find(path);
    return stamp && it != m_paths.end() && it->second.stamp == *stamp ? it->second.md5 : std::string();
}

std::string FilamentUsageCache::checksum(const std::string& path)
{
    if (std::string known = known_checksum(path); !known.empty()) return known;

    const std::optional<FileStamp> before = FileStamp::of(path);
    if (!before) return {};
    std::string md5, name = path;
    try {
        if (!boost::nowide::ifstream(path, std::ios::binary) || !bbl_calc_md5(name, md5)) return {};
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "[FilamentPlan] can't hash file: " << e.what();
        return {};
    }
    const std::optional<FileStamp> after = FileStamp::of(path);
    if (!after || !(*after == *before)) return {};

    std::lock_guard<std::mutex> lock(m_mutex);
    m_paths[path] = {*before, md5};
    save_locked();
    return md5;
}

std::string FilamentUsageCache::last_checksum(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto                  it = m_paths.find(path);
    return it == m_paths.end() ? std::string() : it->second.md5;
}

std::optional<FileUsage> FilamentUsageCache::find(const std::string& md5) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto                  it = m_entries.find(md5);
    return it == m_entries.end() ? std::nullopt : std::make_optional(it->second);
}

void FilamentUsageCache::record(const std::string& md5, const FileUsage& sliced)
{
    if (md5.empty() || sliced.plates.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    FileUsage&                  usage = m_entries[md5];
    usage.expected_plates             = sliced.expected_plates;
    for (const auto& [plate, filaments] : sliced.plates) {
        usage.plates[plate] = filaments;
        usage.warnings.erase(plate);
    }
    for (const auto& [plate, warning] : sliced.warnings) usage.warnings[plate] = warning;
    save_locked();
}

std::optional<FileUsage> FilamentUsageCache::read_sliced_3mf(const std::string& path)
{
    auto parse = [](const std::string& xml) {
        pt::ptree          tree;
        std::istringstream in(xml);
        pt::read_xml(in, tree);
        return tree;
    };
    auto metadata = [](const pt::ptree& plate, const std::string& key) {
        for (const auto& [tag, node] : plate)
            if (tag == "metadata" && node.get("<xmlattr>.key", "") == key) return node.get("<xmlattr>.value", 0);
        return 0;
    };

    try {
        const std::string slice_info = read_3mf_entry(path, "Metadata/slice_info.config");
        if (slice_info.empty()) return std::nullopt;

        FileUsage       usage;
        const pt::ptree slice_tree = parse(slice_info);
        for (const auto& [tag, plate] : slice_tree.get_child("config")) {
            if (tag != "plate") continue;
            std::vector<FilamentUsage> filaments;
            for (const auto& [name, f] : plate) {
                if (name != "filament") continue;
                filaments.push_back({f.get("<xmlattr>.tray_info_idx", ""), f.get("<xmlattr>.type", ""),
                                     normalize_usage_color(f.get("<xmlattr>.color", "")), f.get("<xmlattr>.used_g", 0.)});
            }
            if (!filaments.empty()) usage.plates[metadata(plate, "index")] = std::move(filaments);
        }
        if (usage.plates.empty()) return std::nullopt;
        for (const auto& [plate, filaments] : usage.plates) usage.expected_plates.insert(plate);

        // Plates that hold objects but were not sliced make the file incomplete.
        const std::string settings = read_3mf_entry(path, "Metadata/model_settings.config");
        if (!settings.empty()) {
            const pt::ptree settings_tree = parse(settings);
            for (const auto& [tag, plate] : settings_tree.get_child("config"))
                if (tag == "plate" && plate.count("model_instance") > 0) usage.expected_plates.insert(metadata(plate, "plater_id"));
        }
        return usage;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "[FilamentPlan] can't read slicing result: " << e.what();
        return std::nullopt;
    }
}

}} // namespace Slic3r::GUI
