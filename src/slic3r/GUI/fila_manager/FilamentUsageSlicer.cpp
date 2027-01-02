#include "FilamentUsageSlicer.h"

#include <chrono>
#include <thread>

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/process.hpp>
#ifdef _WIN32
#include <boost/process/windows.hpp>
#endif

#include "libslic3r/Log.hpp"

namespace Slic3r { namespace GUI {

namespace fs = boost::filesystem;
namespace bp = boost::process;

namespace {

struct TempDir
{
    fs::path path = fs::temp_directory_path() / fs::unique_path("bambu-usage-%%%%-%%%%-%%%%");
    TempDir() { fs::create_directories(path); }
    ~TempDir()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string string_at(const nlohmann::json& list, size_t index)
{
    return list.is_array() && index < list.size() && list[index].is_string() ? list[index].get<std::string>() : std::string();
}

} // namespace

SliceOutcome slice_for_usage(const std::string& studio_path, const std::string& project_path, const std::atomic<bool>& cancelled)
{
    SliceOutcome out;
    try {
        const TempDir                  dir;
        // Without the checks a project that Studio only warns about still gives its usage. Options take
        // effect in order, so this one has to come before --slice.
        const std::vector<std::string> args = {"--no-check", "--slice", "0", "--allow-newer-file", "--outputdir", dir.path.string(), project_path};

        // The process keeps its scratch files in the working directory.
        bp::child child(bp::exe = studio_path, bp::args = args, bp::start_dir = dir.path, bp::std_in < bp::null, bp::std_out > bp::null,
                        bp::std_err > bp::null
#ifdef _WIN32
                        , bp::windows::hide
#endif
        );
        std::error_code ec;
        while (child.running(ec)) {
            if (cancelled) {
                child.terminate(ec);
                child.wait(ec);
                out.error = "cancelled";
                return out;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        boost::nowide::ifstream in((dir.path / "result.json").string());
        if (!in) {
            out.error = "Studio stopped before finishing (exit code " + std::to_string(child.exit_code()) + ")";
            return out;
        }
        const nlohmann::json result = nlohmann::json::parse(in);
        if (result.value("return_code", -1) != 0) {
            out.error = result.value("error_string", std::string("Slicing failed"));
            return out;
        }

        // The result lists project filament slots; their colors are in the project itself.
        const nlohmann::json settings = nlohmann::json::parse(read_3mf_entry(project_path, "Metadata/project_settings.config"));
        const nlohmann::json colors   = settings.value("filament_colour", nlohmann::json::array());
        const nlohmann::json types    = settings.value("filament_type", nlohmann::json::array());
        for (const auto& plate : result.at("sliced_plates")) {
            std::vector<FilamentUsage> filaments;
            for (const auto& f : plate.at("filaments")) {
                const size_t slot = f.at("id").get<size_t>() - 1;
                filaments.push_back({f.at("filament_id"), string_at(types, slot), normalize_usage_color(string_at(colors, slot)), f.at("total_used_g")});
            }
            const int index = plate.at("id");
            out.usage.expected_plates.insert(index);
            out.usage.plates[index] = std::move(filaments);
            if (std::string warning = plate.value("warning_message", std::string()); !warning.empty()) out.usage.warnings[index] = std::move(warning);
        }
        if (out.usage.plates.empty()) out.error = "Nothing to slice";
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "[FilamentPlan] slicing failed: " << e.what();
        out.error = e.what();
    }
    return out;
}

}} // namespace Slic3r::GUI
