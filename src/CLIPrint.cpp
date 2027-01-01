#include "CLIPrint.hpp"
#include "miniz/miniz.h"
#include "nlohmann/json.hpp"
#include <expat.h>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace Slic3r::CLIPrint {
using nlohmann::json;
namespace {
void require(bool ok, const char *message)
{
    if (!ok) throw std::runtime_error(message);
}

struct Archive {
    mz_zip_archive zip{};
    ~Archive() { mz_zip_reader_end(&zip); }

    std::string read(const char *name)
    {
        int index = mz_zip_reader_locate_file(&zip, name, nullptr, 0);
        mz_zip_archive_file_stat info{};
        require(index >= 0 && mz_zip_reader_file_stat(&zip, index, &info) &&
                info.m_uncomp_size > 0 && info.m_uncomp_size <= 16 * 1024 * 1024, "Invalid 3MF metadata.");
        std::string text(info.m_uncomp_size, '\0');
        require(mz_zip_reader_extract_to_mem(&zip, index, text.data(), text.size(), 0), "Unreadable 3MF metadata.");
        return text;
    }
};

struct Slice {
    int plates = 0, filaments = 0, nozzles = 0;
    bool invalid = false;
    std::map<std::string, std::string> metadata, filament, nozzle;
};

void XMLCALL element(void *context, const char *tag, const char **fields)
{
    auto &slice = *static_cast<Slice *>(context);
    try {
        std::string name(tag);
        std::map<std::string, std::string> attrs;
        for (; *fields; fields += 2) attrs.emplace(fields[0], fields[1]);
        if (name == "plate") ++slice.plates;
        if (name == "metadata" && !slice.metadata.emplace(attrs["key"], attrs["value"]).second)
            slice.invalid = true;
        if (name == "filament") {
            ++slice.filaments;
            slice.filament = std::move(attrs);
        }
        if (name == "nozzle") {
            ++slice.nozzles;
            slice.nozzle = std::move(attrs);
        }
        if (name == "warning" || (name == "object" && attrs["skipped"] == "true")) slice.invalid = true;
    } catch (...) { slice.invalid = true; }
}

Slice inspect(const std::string &file)
{
    Archive archive;
    require(mz_zip_reader_init_file(&archive.zip, file.c_str(), 0), "Cannot open the sliced 3MF.");
    const auto config = json::parse(archive.read("Metadata/project_settings.config"));
    require(config.value("printer_model", "") == "Bambu Lab X2D" &&
            config.value("curr_bed_type", "") == "Textured PEI Plate", "Expected an X2D textured PEI slice.");
    require(config.at("physical_extruder_map") == json::array({"1", "0"}) &&
            config.at("filament_map") == json::array({"1"}), "Unexpected X2D physical nozzle mapping.");
    const auto plate = json::parse(archive.read("Metadata/plate_1.json"));
    require(plate.value("bed_type", "") == "textured_plate" && plate.value("first_extruder", -1) == 0 &&
            plate.at("filament_ids") == json::array({0}), "Inconsistent plate settings.");
    const auto xml = archive.read("Metadata/slice_info.config");
    Slice slice;
    std::unique_ptr<XML_ParserStruct, decltype(&XML_ParserFree)> parser(XML_ParserCreate(nullptr), XML_ParserFree);
    require(parser && xml.find("<!DOCTYPE") == std::string::npos, "Invalid slice XML.");
    XML_SetUserData(parser.get(), &slice);
    XML_SetStartElementHandler(parser.get(), element);
    require(XML_Parse(parser.get(), xml.data(), static_cast<int>(xml.size()), XML_TRUE) == XML_STATUS_OK &&
            !slice.invalid && slice.plates == 1 && slice.metadata["index"] == "1" &&
            slice.metadata["outside"] == "false", "Expected one in-bounds plate without slice warnings.");
    auto &f = slice.filament;
    require(slice.filaments == 1 && f["id"] == "1" && f["type"] == "PLA" &&
            f["tray_info_idx"] == "GFA00" && f["color"].size() == 7 && f["color"][0] == '#' &&
            f["color"].find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos,
            "Expected one PLA Basic filament.");
    require(slice.nozzles == 1 && !f["group_id"].empty() && slice.nozzle["id"] == f["group_id"] &&
            slice.nozzle["extruder_id"] == "1" && slice.metadata["filament_maps"] == "1" &&
            slice.metadata["nozzle_diameters"] == "0.4,0.4" && slice.metadata["nozzle_volume_type"] == "0 0" &&
            slice.nozzle["volume_type"] == "Standard" && slice.nozzle["nozzle_diameter"] == "0.4",
            "Expected the X2D main nozzle and two standard 0.4 mm hotends.");
    require(plate.at("filament_colors") == json::array({f["color"]}), "Inconsistent filament colour.");
    const int index = mz_zip_reader_locate_file(&archive.zip, "Metadata/plate_1.gcode", nullptr, 0);
    mz_zip_archive_file_stat entry{};
    require(index >= 0 && mz_zip_reader_file_stat(&archive.zip, index, &entry) && entry.m_uncomp_size > 0 &&
            mz_zip_validate_file(&archive.zip, index, 0), "Missing or corrupt plate G-code.");
    return slice;
}
} // namespace

std::string select_device(const std::string &devices, const std::string &name)
{
    const auto account = json::parse(devices);
    std::string id;
    for (const auto &device : account.at("devices")) {
        if (device.value("dev_name", "") != name) continue;
        require(id.empty(), "More than one printer has this name.");
        const auto model = device.value("dev_model_name", "");
        require(model == "N6" || model == "X2D" || model == "Bambu Lab X2D", "Printer model mismatch.");
        require(device.value("dev_online", false) && device.value("task_status", "") == "IDLE",
                "Printer is not confirmed online and idle.");
        id = device.at("dev_id").get<std::string>();
        require(!id.empty(), "Missing device ID.");
    }
    require(!id.empty(), "Printer not found in this account.");
    return id;
}

std::string run(const Request &request, const Submit &submit)
{
    require(!request.printer.empty(), "Specify --printer with the exact printer name.");
    require(request.slot.size() == 2 && request.slot[0] == 'A' && request.slot[1] >= '1' && request.slot[1] <= '4',
            "Specify --ams-slot A1 through A4.");
    auto slice = inspect(request.file);
    const int slot = request.slot[1] - '1';
    const auto color = slice.filament.at("color").substr(1) + "FF";
    if (!request.loaded_rgba.empty()) {
        auto rgba = request.loaded_rgba;
        for (char &digit : rgba)
            if (digit >= 'a' && digit <= 'f') digit -= 'a' - 'A';
        auto expected = color;
        for (char &digit : expected)
            if (digit >= 'a' && digit <= 'f') digit -= 'a' - 'A';
        require(rgba == expected, "AMS colour differs from the sliced filament.");
    }
    if (request.remaining_grams >= 0) {
        const auto &weight = slice.metadata.at("weight");
        size_t parsed = 0;
        const double grams = std::stod(weight, &parsed);
        require(parsed == weight.size() && grams > 0 && grams <= request.remaining_grams,
                "Cannot verify enough filament for the plate.");
    }
    BBL::PrintParams job{};
    job.filename = job.config_filename = std::filesystem::absolute(std::filesystem::u8path(request.file)).u8string();
    auto name = std::filesystem::u8path(job.filename).stem();
    if (name.extension() == ".gcode") name = name.stem();
    job.project_name = job.task_name = name.u8string();
    job.preset_name = job.project_name + "_plate_1";
    job.dev_name = request.printer;
    job.plate_index = 1;
    job.connection_type = "cloud";
    job.print_type = "from_normal";
    job.comments = "no_ip";
    job.task_bed_type = "textured_plate";
    job.task_bed_leveling = job.task_use_ams = true;
    job.ams_mapping = json::array({slot}).dump();
    job.ams_mapping2 = json::array({{{"ams_id", 0}, {"slot_id", slot}}}).dump();
    // SelectMachineDialog uses cloud nozzle 1 for the first (left) extruder.
    job.ams_mapping_info = json::array({{{"ams", slot}, {"filamentType", "PLA"}, {"filamentId", "GFA00"},
                                         {"nozzleId", 1}, {"sourceColor", color}, {"targetColor", color}}}).dump();
    json nozzles = json::array();
    for (int id : {1, 0})
        nozzles.push_back({{"id", id}, {"type", nullptr}, {"flowSize", "standard_flow"}, {"diameter", 0.4}});
    job.nozzles_info = nozzles.dump();
    const auto summary = job.task_name + " / " + job.dev_name + " / textured PEI / main 0.4 mm / PLA Basic #" +
                         color.substr(0, 6) + " / " + request.slot;
    if (!request.confirm) return "Dry run: " + summary;
    submit(job);
    return "Submitted: " + summary;
}
} // namespace Slic3r::CLIPrint
