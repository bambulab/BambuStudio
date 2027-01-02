#ifndef slic3r_FilamentUsageCache_h_
#define slic3r_FilamentUsageCache_h_

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace Slic3r { namespace GUI {

struct FilamentUsage
{
    std::string filament_id; // e.g. "GFA00"
    std::string type;        // e.g. "PLA"
    std::string color;       // "#RRGGBB"
    double      grams = 0;   // includes purge and prime tower
};

using PlateUsage = std::map<int, std::vector<FilamentUsage>>; // 1-based plate index

struct FileUsage
{
    std::set<int> expected_plates; // plates that have something to print
    PlateUsage    plates;
    std::map<int, std::string> warnings; // plates that were sliced despite a problem

    // A partially sliced project must never be mistaken for a low total.
    bool complete() const;
    // Usage of the whole file, merged by filament id and color.
    std::vector<FilamentUsage> totals() const;
};

struct FileStamp
{
    std::uint64_t size  = 0;
    std::int64_t  mtime = 0;

    bool operator==(const FileStamp& o) const { return size == o.size && mtime == o.mtime; }
    static std::optional<FileStamp> of(const std::string& path);
};

// "#RRGGBB" in upper case, or empty when the input is not a color.
std::string normalize_usage_color(const std::string& color);

// Filament usage of sliced projects, keyed by the MD5 of the 3mf so that the numbers follow the
// content: a renamed file keeps its usage and an edited one loses it. All methods are thread safe.
class FilamentUsageCache
{
public:
    explicit FilamentUsageCache(std::string storage_path);

    // Checksum known for the file as it is on disk now; empty when the file has to be hashed.
    std::string known_checksum(const std::string& path) const;
    // Hashes the file unless its checksum is known. Empty when it can't be read, or when it changed
    // while being read.
    std::string checksum(const std::string& path);

    // Last checksum of the path, even when the file is gone or was edited since.
    std::string last_checksum(const std::string& path) const;

    std::optional<FileUsage> find(const std::string& md5) const;

    // Merges the plates into the entry of this content.
    void record(const std::string& md5, const FileUsage& usage);

    // Usage stored by the slicer inside a sliced 3mf. Empty when the file holds no slicing result.
    static std::optional<FileUsage> read_sliced_3mf(const std::string& path);

private:
    void load();
    void save_locked() const;

    struct PathEntry { FileStamp stamp; std::string md5; };

    const std::string                m_storage_path;
    mutable std::mutex               m_mutex;
    std::map<std::string, FileUsage> m_entries;
    std::map<std::string, PathEntry> m_paths;
};

// Writes through a temporary file, so that a crash never leaves a truncated file behind.
bool write_json_atomically(const std::string& path, const nlohmann::json& json);

// Content of one file of a 3mf archive; empty when missing.
std::string read_3mf_entry(const std::string& path, const std::string& entry);

}} // namespace Slic3r::GUI

#endif // slic3r_FilamentUsageCache_h_
