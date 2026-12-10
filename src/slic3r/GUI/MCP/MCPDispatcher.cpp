#include "MCPDispatcher.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/thread.h>

#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/NotificationManager.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Tab.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {
namespace GUI {

namespace {

// Main thread only. Nested wx event loops (progress and modal dialogs) can run queued
// CallAfter() callbacks re-entrantly; a second MCP request is refused instead of being
// interleaved with the one that opened the dialog.
bool g_request_active = false;

std::string dump_pretty(const nlohmann::json& j)
{
    return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

const std::vector<std::string>& supported_protocol_versions()
{
    static const std::vector<std::string> versions = {"2025-06-18", "2025-03-26", "2024-11-05"};
    return versions;
}

// Argument readers: return false when the key is present with the wrong type.
bool read_string(const nlohmann::json& args, const char* key, std::string& out)
{
    const auto it = args.find(key);
    if (it == args.end() || it->is_null())
        return true;
    if (!it->is_string())
        return false;
    out = it->get<std::string>();
    return true;
}

bool read_bool(const nlohmann::json& args, const char* key, bool& out)
{
    const auto it = args.find(key);
    if (it == args.end() || it->is_null())
        return true;
    if (!it->is_boolean())
        return false;
    out = it->get<bool>();
    return true;
}

bool read_int(const nlohmann::json& args, const char* key, bool& present, int& out)
{
    present       = false;
    const auto it = args.find(key);
    if (it == args.end() || it->is_null())
        return true;
    if (!it->is_number_integer())
        return false;
    const long long v = it->get<long long>();
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max())
        return false;
    present = true;
    out     = static_cast<int>(v);
    return true;
}

// Third-party print host credentials live in the printer preset; never hand them out.
bool is_secret_key(const std::string& key)
{
    return boost::algorithm::starts_with(key, "print_host") || boost::algorithm::starts_with(key, "printhost_");
}

// Never writable over MCP, whatever their type: they carry scripts, G-code, file names,
// preset relationships or credentials.
bool is_denied_key(const std::string& key)
{
    static const char* const fragments[] = {"gcode", "post_process", "filename_format", "inherits", "compatible_",
                                            "notes", "print_host", "printhost_"};
    for (const char* f : fragments)
        if (key.find(f) != std::string::npos)
            return true;
    return false;
}

bool is_settable_type(ConfigOptionType type)
{
    switch (type) {
    case coFloat: case coFloats:
    case coInt: case coInts:
    case coPercent: case coPercents:
    case coFloatOrPercent: case coFloatsOrPercents:
    case coBool: case coBools:
    case coEnum: case coEnums:
        return true;
    default:
        return false;
    }
}

// Locale-independent: std::to_string(double) follows LC_NUMERIC and yields "0,1" in
// comma-decimal locales, which the config parser would misread.
bool json_scalar_to_config_string(const nlohmann::json& v, std::string& out)
{
    if (v.is_boolean()) {
        out = v.get<bool>() ? "1" : "0";
        return true;
    }
    if (v.is_number_integer()) {
        out = std::to_string(v.get<long long>());
        return true;
    }
    if (v.is_number_float()) {
        const double d = v.get<double>();
        if (!std::isfinite(d))
            return false;
        out = float_to_string_decimal_point(d);
        return true;
    }
    if (v.is_string()) {
        out = v.get<std::string>();
        return true;
    }
    return false;
}

// Serializes a JSON value for `def`. A single value given for a vector setting is applied to
// every extruder / variant, so per-extruder vectors keep their length.
bool build_config_value(const nlohmann::json& value, const ConfigOptionDef* def, const ConfigOption* current, std::string& out, std::string& err)
{
    const bool is_vector = (def->type & coVectorType) != 0;
    if (value.is_array()) {
        if (!is_vector) {
            err = "expects a single value, not an array";
            return false;
        }
        if (value.empty()) {
            err = "empty array";
            return false;
        }
        std::vector<std::string> parts;
        for (const auto& element : value) {
            std::string part;
            if (!json_scalar_to_config_string(element, part)) {
                err = "unsupported value type";
                return false;
            }
            parts.push_back(std::move(part));
        }
        out = boost::algorithm::join(parts, ",");
        return true;
    }

    std::string single;
    if (!json_scalar_to_config_string(value, single)) {
        err = "unsupported value type";
        return false;
    }
    if (is_vector) {
        const auto*  vec = dynamic_cast<const ConfigOptionVectorBase*>(current);
        const size_t n   = std::max<size_t>(1, vec ? vec->size() : 1);
        out              = boost::algorithm::join(std::vector<std::string>(n, single), ",");
    } else {
        out = single;
    }
    return true;
}

bool value_in_range(const ConfigOption* opt, const ConfigOptionDef* def)
{
    auto ok = [def](double v) { return std::isnan(v) || (v >= def->min && v <= def->max); };
    if (const auto* s = dynamic_cast<const ConfigOptionSingle<double>*>(opt))
        return ok(s->value);
    if (const auto* s = dynamic_cast<const ConfigOptionSingle<int>*>(opt))
        return ok(double(s->value));
    if (const auto* v = dynamic_cast<const ConfigOptionVector<double>*>(opt)) {
        for (size_t i = 0; i < v->values.size(); ++i)
            if (!v->is_nil(i) && !ok(v->values[i]))
                return false;
        return true;
    }
    if (const auto* v = dynamic_cast<const ConfigOptionVector<int>*>(opt)) {
        for (size_t i = 0; i < v->values.size(); ++i)
            if (!v->is_nil(i) && !ok(double(v->values[i])))
                return false;
        return true;
    }
    if (const auto* v = dynamic_cast<const ConfigOptionVector<FloatOrPercent>*>(opt)) {
        for (size_t i = 0; i < v->values.size(); ++i)
            if (!v->is_nil(i) && !ok(v->values[i].value))
                return false;
        return true;
    }
    return true; // booleans and enums are validated by deserialize()
}

std::string describe_range(const ConfigOptionDef* def)
{
    std::string s;
    if (def->min > ConfigOptionDef::min_default)
        s += ">= " + float_to_string_decimal_point(def->min);
    if (def->max < ConfigOptionDef::max_default) {
        if (!s.empty())
            s += ", ";
        s += "<= " + float_to_string_decimal_point(def->max);
    }
    return s.empty() ? "invalid value" : s;
}

const char* volume_type_name(ModelVolumeType type)
{
    switch (type) {
    case ModelVolumeType::MODEL_PART: return "model_part";
    case ModelVolumeType::NEGATIVE_VOLUME: return "negative_volume";
    case ModelVolumeType::PARAMETER_MODIFIER: return "modifier";
    case ModelVolumeType::SUPPORT_BLOCKER: return "support_blocker";
    case ModelVolumeType::SUPPORT_ENFORCER: return "support_enforcer";
    default: return "other";
    }
}

// Validates a path for load_model and returns its canonical form. Error messages never echo the path.
bool validate_model_path(const std::string& raw, boost::filesystem::path& out, std::string& err)
{
    if (raw.empty()) {
        err = "file_path is empty";
        return false;
    }
    // UNC and device paths (\\server\share, \\?\, \\.\, //server) make Windows connect to a remote
    // host with the user's credentials, or open devices.
    if (raw.size() >= 2 && (raw[0] == '\\' || raw[0] == '/') && (raw[1] == '\\' || raw[1] == '/')) {
        err = "Network and device paths are not allowed";
        return false;
    }
#ifdef __APPLE__
    if (boost::algorithm::starts_with(raw, "/net/")) { // autofs: touching it mounts a network share
        err = "Network paths are not allowed";
        return false;
    }
#endif

#ifdef _WIN32
    const boost::filesystem::path p(boost::nowide::widen(raw));
#else
    const boost::filesystem::path p(raw);
#endif
    if (!p.is_absolute()) {
        err = "file_path must be an absolute path";
        return false;
    }

    boost::system::error_code ec;
    const boost::filesystem::path canon = boost::filesystem::canonical(p, ec);
    if (ec || !boost::filesystem::is_regular_file(canon, ec) || ec) {
        err = "File not found or not a regular file";
        return false;
    }

    std::string ext = canon.extension().string();
    boost::algorithm::to_lower(ext);
    static const std::set<std::string> allowed = {".stl", ".step", ".stp", ".3mf", ".obj", ".amf"};
    if (allowed.count(ext) == 0) {
        err = "Unsupported file type (allowed: .stl, .step, .stp, .3mf, .obj, .amf)";
        return false;
    }
    out = canon;
    return true;
}

nlohmann::json objects_summary(const Model& model)
{
    nlohmann::json objects = nlohmann::json::array();
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject* obj = model.objects[i];
        if (!obj)
            continue;
        objects.push_back({{"index", i}, {"name", obj->name}, {"volumes_count", obj->volumes.size()}});
    }
    return objects;
}

// Validation and slicing errors Bambu Studio currently shows as notifications.
nlohmann::json active_error_texts(Plater* plater)
{
    nlohmann::json errors = nlohmann::json::array();
    if (NotificationManager* nm = plater->get_notification_manager())
        for (const std::string& text : nm->get_active_error_texts())
            errors.push_back(text);
    return errors;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// JSON-RPC plumbing
// ---------------------------------------------------------------------------------------------

nlohmann::json MCPDispatcher::make_response(const nlohmann::json& id, const nlohmann::json& result)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

nlohmann::json MCPDispatcher::make_error(const nlohmann::json& id, int code, const std::string& message)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

nlohmann::json MCPDispatcher::make_tool_result(const std::string& text, bool is_error)
{
    nlohmann::json res;
    res["content"] = nlohmann::json::array({{{"type", "text"}, {"text", text}}});
    res["isError"] = is_error;
    return res;
}

nlohmann::json MCPDispatcher::dispatch_on_main_thread(const nlohmann::json& request)
{
    nlohmann::json id = nullptr;
    try {
        if (request.is_object()) {
            const auto it = request.find("id");
            if (it != request.end() && (it->is_string() || it->is_number_integer()))
                id = *it;
        }
        if (!wxIsMainThread())
            return make_error(id, -32603, "Internal error: MCP request dispatched off the main thread");

        GUI_App& app = wxGetApp();
        if (app.is_closing() || app.mainframe == nullptr || app.plater() == nullptr || app.preset_bundle == nullptr)
            return make_error(id, -32000, "Bambu Studio is closing or not ready yet");
        if (g_request_active)
            return make_error(id, -32000, "Bambu Studio is busy with another MCP request (a dialog may be open). Retry later.");

        g_request_active = true;
        struct ResetActive { ~ResetActive() { g_request_active = false; } } reset_active;
        return dispatch(request);
    } catch (const std::exception& e) {
        return make_error(id, -32603, std::string("Internal error: ") + e.what());
    } catch (...) {
        return make_error(id, -32603, "Internal error");
    }
}

nlohmann::json MCPDispatcher::dispatch(const nlohmann::json& request)
{
    if (!request.is_object())
        return make_error(nullptr, -32600, "Invalid Request: expected a JSON object");

    const auto     id_it           = request.find("id");
    const bool     is_notification = id_it == request.end();
    nlohmann::json id              = nullptr;
    if (!is_notification) {
        if (!(id_it->is_string() || id_it->is_number_integer()))
            return make_error(nullptr, -32600, "Invalid Request: id must be a string or an integer");
        id = *id_it;
    }

    const auto method_it = request.find("method");
    if (method_it == request.end() || !method_it->is_string())
        return is_notification ? nlohmann::json() : make_error(id, -32600, "Invalid Request: method must be a string");
    const std::string method = method_it->get<std::string>();

    nlohmann::json params    = nlohmann::json::object();
    const auto     params_it = request.find("params");
    if (params_it != request.end() && !params_it->is_null()) {
        if (!params_it->is_object())
            return is_notification ? nlohmann::json() : make_error(id, -32602, "Invalid params: expected an object");
        params = *params_it;
    }

    // JSON-RPC 2.0: notifications are never answered.
    if (is_notification) {
        if (method == "notifications/initialized")
            BOOST_LOG_TRIVIAL(info) << "[MCP] Client initialized";
        return nlohmann::json();
    }

    if (method == "initialize")
        return handle_initialize(params, id);
    if (method == "ping")
        return make_response(id, nlohmann::json::object());
    if (method == "tools/list")
        return handle_tools_list(id);
    if (method == "tools/call")
        return handle_tools_call(params, id);
    return make_error(id, -32601, "Method not found: " + method);
}

nlohmann::json MCPDispatcher::handle_initialize(const nlohmann::json& params, const nlohmann::json& id)
{
    std::string requested;
    read_string(params, "protocolVersion", requested);
    const auto& supported = supported_protocol_versions();
    const bool  known     = std::find(supported.begin(), supported.end(), requested) != supported.end();

    nlohmann::json result;
    result["protocolVersion"] = known ? requested : supported.front();
    result["capabilities"]    = {{"tools", nlohmann::json::object()}};
    result["serverInfo"]      = {{"name", "bambu-studio-mcp"}, {"version", SLIC3R_VERSION}};
    return make_response(id, result);
}

nlohmann::json MCPDispatcher::handle_tools_list(const nlohmann::json& id)
{
    const nlohmann::json no_args = {{"type", "object"}, {"properties", nlohmann::json::object()}};
    nlohmann::json       tools   = nlohmann::json::array();

    tools.push_back({
        {"name", "get_profile_summary"},
        {"description", "Returns a concise summary of the active setup: printer, process preset, filament slots with colors, "
                        "fit tolerances (xy_contour_compensation, xy_hole_compensation, elefant_foot_compensation), quality, "
                        "infill and speeds, and the objects in the project."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "get_slicing_params"},
        {"description", "Reads specific settings by key list or by group ('precision', 'quality', 'strength', 'speed', 'support', "
                        "'thermal'). The 'thermal' group reads the filament preset unless 'category' is given. Print host "
                        "credentials are never returned."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"category", {{"type", "string"}, {"enum", {"process", "filament", "printer"}},
                              {"description", "Preset to read: 'process' (default), 'filament' (first slot) or 'printer'."}}},
                {"keys", {{"type", "array"}, {"items", {{"type", "string"}}}, {"maxItems", 64},
                          {"description", "Setting keys, e.g. ['xy_contour_compensation', 'xy_hole_compensation']."}}},
                {"group", {{"type", "string"}, {"enum", {"precision", "quality", "strength", "speed", "support", "thermal"}}}}
            }}
        }}
    });

    tools.push_back({
        {"name", "set_slicing_params"},
        {"description", "Changes numeric, boolean and enum settings of the active process (print) preset and refreshes the GUI. "
                        "Values are checked against each setting's allowed range. Text settings (custom G-code, post-processing "
                        "scripts, file name format) and filament/printer settings cannot be changed. A single value given for a "
                        "per-extruder setting is applied to every extruder."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"params", {{"type", "object"},
                            {"description", "Settings to change, e.g. {\"xy_hole_compensation\": 0.1, \"wall_loops\": 3, \"sparse_infill_density\": \"20%\"}."}}}
            }},
            {"required", nlohmann::json::array({"params"})}
        }}
    });

    tools.push_back({
        {"name", "get_plater_info"},
        {"description", "Lists the objects in the project: names, dimensions (mm), parts with their type, and assigned filament slots "
                        "(0 = inherited)."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "paint_part"},
        {"description", "Assigns a filament slot to a whole object, or to one of its parts (model part or modifier). For a part, "
                        "0 means 'inherit from the object'. Assigning an object clears its parts' own assignments, like the GUI. "
                        "Undoable with Ctrl+Z."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"object_index", {{"type", "integer"}, {"minimum", 0}, {"description", "Object index (0-based), as in get_plater_info."}}},
                {"object_name", {{"type", "string"}, {"description", "Alternative to object_index."}}},
                {"volume_index", {{"type", "integer"}, {"minimum", 0}, {"description", "Optional part index within the object."}}},
                {"extruder_id", {{"type", "integer"}, {"minimum", 0}, {"description", "Filament slot, 1-based."}}}
            }},
            {"required", nlohmann::json::array({"extruder_id"})}
        }}
    });

    tools.push_back({
        {"name", "slice_project"},
        {"description", "Slices the current plate, the same way as the Slice button. Returns immediately; poll get_slice_status."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "get_slice_status"},
        {"description", "Reports whether slicing is running, whether the current plate has a valid slicing result and, when slicing cannot start, the validation or slicing errors shown in Bambu Studio."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "load_model"},
        {"description", "Imports a model file (.stl, .step, .stp, .3mf, .obj, .amf) from an absolute local path. Only geometry is "
                        "imported: settings, G-code and scripts stored in .3mf projects are ignored. Network paths are rejected."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"file_path", {{"type", "string"}, {"description", "Absolute path to a local model file."}}},
                {"clear_plate", {{"type", "boolean"}, {"description", "Remove all existing objects first (undoable). Default false."}}}
            }},
            {"required", nlohmann::json::array({"file_path"})}
        }}
    });

    tools.push_back({
        {"name", "clear_plate"},
        {"description", "Removes all objects from the project (all plates). Presets and plate settings are kept. Undoable with Ctrl+Z."},
        {"inputSchema", no_args}
    });

    return make_response(id, {{"tools", tools}});
}

nlohmann::json MCPDispatcher::handle_tools_call(const nlohmann::json& params, const nlohmann::json& id)
{
    const auto name_it = params.find("name");
    if (name_it == params.end() || !name_it->is_string())
        return make_error(id, -32602, "Invalid params: 'name' must be a string");
    const std::string tool_name = name_it->get<std::string>();

    nlohmann::json args    = nlohmann::json::object();
    const auto     args_it = params.find("arguments");
    if (args_it != params.end() && !args_it->is_null()) {
        if (!args_it->is_object())
            return make_error(id, -32602, "Invalid params: 'arguments' must be an object");
        args = *args_it;
    }

    using ToolFn = nlohmann::json (*)(const nlohmann::json&);
    static const std::map<std::string, ToolFn> tools = {
        {"get_profile_summary", &MCPDispatcher::tool_get_profile_summary},
        {"get_slicing_params", &MCPDispatcher::tool_get_slicing_params},
        {"set_slicing_params", &MCPDispatcher::tool_set_slicing_params},
        {"get_plater_info", &MCPDispatcher::tool_get_plater_info},
        {"paint_part", &MCPDispatcher::tool_paint_part},
        {"slice_project", &MCPDispatcher::tool_slice_project},
        {"get_slice_status", &MCPDispatcher::tool_get_slice_status},
        {"load_model", &MCPDispatcher::tool_load_model},
        {"clear_plate", &MCPDispatcher::tool_clear_plate},
    };
    const auto tool = tools.find(tool_name);
    if (tool == tools.end())
        return make_error(id, -32602, "Unknown tool: " + tool_name);

    BOOST_LOG_TRIVIAL(info) << "[MCP] tools/call " << tool_name;
    try {
        const nlohmann::json tool_res = tool->second(args);
        const bool           is_error = tool_res.is_object() && tool_res.contains("error");
        return make_response(id, make_tool_result(dump_pretty(tool_res), is_error));
    } catch (const std::exception& e) {
        return make_response(id, make_tool_result("Error executing tool " + tool_name + ": " + e.what(), true));
    }
}

// ---------------------------------------------------------------------------------------------
// Tools (main thread)
// ---------------------------------------------------------------------------------------------

nlohmann::json MCPDispatcher::tool_get_profile_summary(const nlohmann::json& /*args*/)
{
    PresetBundle* bundle = wxGetApp().preset_bundle;
    Plater*       plater = wxGetApp().plater();

    nlohmann::json j;
    Preset&        printer = bundle->printers.get_edited_preset(); // get_printer_type() is not const
    j["printer"] = {
        {"name", printer.name},
        {"model", printer.get_printer_type(bundle)},
        {"technology", printer.printer_technology() == ptFFF ? "FFF" : "SLA"}
    };

    const Preset& print = bundle->prints.get_edited_preset();
    j["process_preset"] = print.name;

    const DynamicPrintConfig& cfg     = print.config;
    auto                      get_opt = [&cfg](const std::string& key) -> std::string { return cfg.has(key) ? cfg.opt_serialize(key) : ""; };

    j["tolerances"] = {
        {"xy_contour_compensation", get_opt("xy_contour_compensation")},
        {"xy_hole_compensation", get_opt("xy_hole_compensation")},
        {"elefant_foot_compensation", get_opt("elefant_foot_compensation")},
        {"precise_outer_wall", get_opt("precise_outer_wall")},
        {"slice_closing_radius", get_opt("slice_closing_radius")}
    };
    j["quality"] = {
        {"layer_height", get_opt("layer_height")},
        {"initial_layer_print_height", get_opt("initial_layer_print_height")},
        {"wall_loops", get_opt("wall_loops")},
        {"seam_position", get_opt("seam_position")}
    };
    j["infill"] = {
        {"sparse_infill_density", get_opt("sparse_infill_density")},
        {"sparse_infill_pattern", get_opt("sparse_infill_pattern")}
    };
    j["speeds"] = {
        {"outer_wall_speed", get_opt("outer_wall_speed")},
        {"inner_wall_speed", get_opt("inner_wall_speed")},
        {"sparse_infill_speed", get_opt("sparse_infill_speed")},
        {"travel_speed", get_opt("travel_speed")}
    };

    const std::vector<std::string> colors   = plater->get_extruder_colors_from_plater_config();
    nlohmann::json                 fila_arr = nlohmann::json::array();
    for (size_t i = 0; i < bundle->filament_presets.size(); ++i) {
        nlohmann::json slot = {{"slot", i + 1}, {"preset_name", bundle->filament_presets[i]}};
        if (i < colors.size())
            slot["color"] = colors[i];
        fila_arr.push_back(slot);
    }
    j["filaments"] = fila_arr;

    const Model&   model = plater->model();
    nlohmann::json obj_arr = nlohmann::json::array();
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject* obj = model.objects[i];
        if (!obj)
            continue;
        const Vec3d sz = obj->raw_bounding_box().size();
        obj_arr.push_back({
            {"index", i},
            {"name", obj->name},
            {"volumes_count", obj->volumes.size()},
            {"dimensions_mm", {{"x", sz.x()}, {"y", sz.y()}, {"z", sz.z()}}}
        });
    }
    j["plater"] = {
        {"is_slicing", plater->is_background_process_slicing()},
        {"objects_count", model.objects.size()},
        {"objects", obj_arr}
    };
    return j;
}

nlohmann::json MCPDispatcher::tool_get_slicing_params(const nlohmann::json& args)
{
    PresetBundle* bundle = wxGetApp().preset_bundle;

    std::string category;
    std::string group;
    if (!read_string(args, "category", category) || !read_string(args, "group", group))
        return {{"error", "'category' and 'group' must be strings"}};

    std::vector<std::string> keys;
    if (const auto it = args.find("keys"); it != args.end() && !it->is_null()) {
        if (!it->is_array() || it->size() > 64)
            return {{"error", "'keys' must be an array of at most 64 strings"}};
        for (const auto& k : *it) {
            if (!k.is_string())
                return {{"error", "'keys' must contain strings only"}};
            keys.push_back(k.get<std::string>());
        }
    }

    if (keys.empty() && !group.empty()) {
        if (group == "precision") {
            keys = {"xy_contour_compensation", "xy_hole_compensation", "elefant_foot_compensation", "precise_outer_wall", "slice_closing_radius", "resolution"};
        } else if (group == "quality") {
            keys = {"layer_height", "initial_layer_print_height", "wall_loops", "seam_position", "ironing_type"};
        } else if (group == "strength") {
            keys = {"sparse_infill_density", "sparse_infill_pattern", "top_shell_layers", "bottom_shell_layers", "wall_loops"};
        } else if (group == "speed") {
            keys = {"outer_wall_speed", "inner_wall_speed", "sparse_infill_speed", "internal_solid_infill_speed", "top_surface_speed", "travel_speed"};
        } else if (group == "support") {
            keys = {"enable_support", "support_type", "support_style", "support_top_z_distance", "support_bottom_z_distance"};
        } else if (group == "thermal") {
            keys = {"nozzle_temperature", "nozzle_temperature_initial_layer", "hot_plate_temp", "hot_plate_temp_initial_layer",
                    "textured_plate_temp", "textured_plate_temp_initial_layer"};
            if (category.empty())
                category = "filament"; // these are filament settings
        } else {
            return {{"error", "Unknown group '" + group + "'"}};
        }
    }
    if (keys.empty())
        return {{"error", "Specify 'keys' (array of setting keys) or 'group' ('precision', 'quality', 'strength', 'speed', 'support', 'thermal')."}};

    const DynamicPrintConfig* cfg = nullptr;
    if (category.empty() || category == "process")
        cfg = &bundle->prints.get_edited_preset().config;
    else if (category == "filament")
        cfg = &bundle->filaments.get_edited_preset().config;
    else if (category == "printer" || category == "machine")
        cfg = &bundle->printers.get_edited_preset().config;
    else
        return {{"error", "Unknown category '" + category + "' (use 'process', 'filament' or 'printer')"}};

    nlohmann::json res      = nlohmann::json::object();
    nlohmann::json redacted = nlohmann::json::array();
    for (const auto& k : keys) {
        if (is_secret_key(k)) {
            redacted.push_back(k);
            continue;
        }
        res[k] = cfg->has(k) ? nlohmann::json(cfg->opt_serialize(k)) : nlohmann::json(nullptr);
    }
    if (!redacted.empty())
        res["_redacted"] = redacted;
    return res;
}

nlohmann::json MCPDispatcher::tool_set_slicing_params(const nlohmann::json& args)
{
    PresetBundle* bundle = wxGetApp().preset_bundle;

    const auto params_it = args.find("params");
    if (params_it == args.end() || !params_it->is_object() || params_it->empty())
        return {{"error", "Missing required 'params' object with key-value pairs"}};
    if (params_it->size() > 64)
        return {{"error", "Too many settings in one call (max 64)"}};

    DynamicPrintConfig& cfg = bundle->prints.get_edited_preset().config;

    nlohmann::json applied = nlohmann::json::object();
    nlohmann::json errors  = nlohmann::json::object();
    for (auto it = params_it->begin(); it != params_it->end(); ++it) {
        const std::string&     key     = it.key();
        const ConfigOptionDef* def     = print_config_def.get(key);
        ConfigOption*          current = cfg.option(key);
        if (def == nullptr || current == nullptr) {
            errors[key] = "Not a setting of the process (print) preset";
            continue;
        }
        if (is_denied_key(key) || !is_settable_type(def->type)) {
            errors[key] = "This setting cannot be changed over MCP (only numeric, boolean and enum settings are allowed)";
            continue;
        }

        std::string serialized;
        std::string err;
        if (!build_config_value(it.value(), def, current, serialized, err)) {
            errors[key] = "Invalid value: " + err;
            continue;
        }

        std::unique_ptr<ConfigOption> candidate(current->clone());
        bool                          parsed = false;
        try {
            parsed = candidate->deserialize(serialized);
        } catch (const std::exception&) {
            parsed = false;
        }
        if (!parsed) {
            errors[key] = "Invalid value for this setting";
            continue;
        }
        if (!value_in_range(candidate.get(), def)) {
            errors[key] = "Value out of range (" + describe_range(def) + ")";
            continue;
        }

        current->set(candidate.get());
        applied[key] = cfg.opt_serialize(key);
    }

    if (!applied.empty()) {
        if (Tab* print_tab = wxGetApp().get_tab(Preset::TYPE_PRINT)) {
            print_tab->update_dirty();
            print_tab->reload_config();
            print_tab->update();
        }
        wxGetApp().plater()->schedule_background_process();
    }

    nlohmann::json res;
    res["success"]            = errors.empty();
    res["applied_parameters"] = applied;
    if (!errors.empty())
        res["errors"] = errors;
    return res;
}

nlohmann::json MCPDispatcher::tool_get_plater_info(const nlohmann::json& /*args*/)
{
    Plater*      plater = wxGetApp().plater();
    const Model& model  = plater->model();

    nlohmann::json res;
    res["is_slicing"]          = plater->is_background_process_slicing();
    res["printer_technology"]  = plater->printer_technology() == ptFFF ? "FFF" : "SLA";
    res["current_plate_index"] = plater->get_partplate_list().get_curr_plate_index();

    nlohmann::json obj_list = nlohmann::json::array();
    for (size_t obj_idx = 0; obj_idx < model.objects.size(); ++obj_idx) {
        const ModelObject* obj = model.objects[obj_idx];
        if (!obj)
            continue;

        const Vec3d    size = obj->raw_bounding_box().size();
        nlohmann::json obj_json;
        obj_json["index"]             = obj_idx;
        obj_json["name"]              = obj->name;
        obj_json["input_file"]        = obj->input_file;
        obj_json["printable"]         = obj->printable;
        obj_json["dimensions_mm"]     = {{"x", size.x()}, {"y", size.y()}, {"z", size.z()}};
        obj_json["instances_count"]   = obj->instances.size();
        obj_json["assigned_extruder"] = obj->config.has("extruder") ? obj->config.opt_int("extruder") : 0;

        nlohmann::json vol_list = nlohmann::json::array();
        for (size_t v_idx = 0; v_idx < obj->volumes.size(); ++v_idx) {
            const ModelVolume* vol = obj->volumes[v_idx];
            if (!vol)
                continue;
            vol_list.push_back({
                {"volume_index", v_idx},
                {"name", vol->name},
                {"type", volume_type_name(vol->type())},
                {"facets_count", vol->mesh().facets_count()},
                {"assigned_extruder", vol->config.has("extruder") ? vol->config.opt_int("extruder") : 0}
            });
        }
        obj_json["volumes"] = vol_list;
        obj_list.push_back(obj_json);
    }
    res["objects"] = obj_list;
    return res;
}

// Mirrors ObjectList::set_extruder_for_selected_items() without touching the user's selection.
nlohmann::json MCPDispatcher::tool_paint_part(const nlohmann::json& args)
{
    Plater* plater = wxGetApp().plater();
    Model&  model  = plater->model();
    if (model.objects.empty())
        return {{"error", "No objects loaded"}};

    bool        has_obj_idx = false, has_volume = false, has_extruder = false;
    int         obj_idx = -1, volume_index = -1, extruder_id = 0;
    std::string object_name;
    if (!read_int(args, "object_index", has_obj_idx, obj_idx) || !read_string(args, "object_name", object_name) ||
        !read_int(args, "volume_index", has_volume, volume_index) || !read_int(args, "extruder_id", has_extruder, extruder_id))
        return {{"error", "Invalid argument types (object_index, volume_index, extruder_id: integers; object_name: string)"}};
    if (!has_extruder)
        return {{"error", "Missing required 'extruder_id'"}};

    if (!has_obj_idx) {
        obj_idx = -1;
        for (size_t i = 0; i < model.objects.size() && !object_name.empty(); ++i)
            if (model.objects[i]->name == object_name) {
                obj_idx = static_cast<int>(i);
                break;
            }
    }
    if (obj_idx < 0 || obj_idx >= static_cast<int>(model.objects.size()))
        return {{"error", "Object not found (use object_index from get_plater_info, or an exact object_name)"}};

    ModelObject* obj            = model.objects[obj_idx];
    const int    filament_count = static_cast<int>(plater->get_extruder_colors_from_plater_config().size());

    ModelVolume* vol = nullptr;
    if (has_volume) {
        if (volume_index < 0 || volume_index >= static_cast<int>(obj->volumes.size()))
            return {{"error", "volume_index out of range (0.." + std::to_string(static_cast<int>(obj->volumes.size()) - 1) + ")"}};
        vol = obj->volumes[volume_index];
        if (vol->type() != ModelVolumeType::MODEL_PART && vol->type() != ModelVolumeType::PARAMETER_MODIFIER)
            return {{"error", "Only model parts and modifiers can be assigned a filament"}};
        if (extruder_id < 0 || extruder_id > filament_count)
            return {{"error", "extruder_id must be 0 (inherit) or between 1 and " + std::to_string(filament_count)}};
    } else if (extruder_id < 1 || extruder_id > filament_count) {
        return {{"error", "extruder_id must be between 1 and " + std::to_string(filament_count)}};
    }

    plater->take_snapshot("Change Filaments");

    auto set_extruder = [](ModelConfig& config, int extruder) {
        if (config.has("extruder"))
            config.set("extruder", extruder);
        else
            config.set_key_value("extruder", new ConfigOptionInt(extruder));
    };

    int displayed_extruder = extruder_id;
    if (vol != nullptr) {
        if (extruder_id == 0) {
            vol->config.erase("extruder");
            displayed_extruder = obj->config.has("extruder") ? obj->config.opt_int("extruder") : 1;
        } else {
            set_extruder(vol->config, extruder_id);
        }
    } else {
        set_extruder(obj->config, extruder_id);
        // Like the GUI: an object-level assignment clears its parts' own assignments.
        for (ModelVolume* mv : obj->volumes)
            if (mv->type() == ModelVolumeType::MODEL_PART && mv->config.has("extruder"))
                mv->config.erase("extruder");
    }

    if (ObjectList* list = wxGetApp().obj_list()) {
        ObjectDataViewModel* m    = list->GetModel();
        wxDataViewItem       item = vol != nullptr ? m->GetItemByVolumeId(obj_idx, m->get_real_volume_index_in_ui(obj_idx, volume_index))
                                                   : m->GetItemById(obj_idx);
        if (item.IsOk())
            m->SetExtruder(wxString::Format("%d", displayed_extruder), item);
        list->Refresh();
    }
    plater->get_partplate_list().reset_thumbnail_assembly_view_data();
    plater->update();

    nlohmann::json res;
    res["success"]      = true;
    res["object_index"] = obj_idx;
    res["object_name"]  = obj->name;
    res["extruder_id"]  = extruder_id;
    if (vol != nullptr)
        res["volume_index"] = volume_index;
    return res;
}

nlohmann::json MCPDispatcher::tool_slice_project(const nlohmann::json& /*args*/)
{
    Plater* plater = wxGetApp().plater();
    if (plater->model().objects.empty())
        return {{"error", "Cannot slice: no objects loaded"}};
    if (plater->is_background_process_slicing())
        return {{"status", "already_slicing"}, {"message", "Slicing is already running"}};
    // The Slice button runs check_slice_version_policy() first; honor a blocking policy without UI.
    if (wxGetApp().is_slice_version_blocked())
        return {{"error", "Slicing is blocked for this Bambu Studio version. Update Bambu Studio to slice."}};

    // Non-interactive part of the Slice button handler (MainFrame): bring the background process up
    // to date and validate the plate. validate_current_plate() also marks the plate ready for slicing;
    // without it reslice() refuses plates whose 3D view has not been redrawn since the last change.
    // The button's dialogs (AMS mapping, brittle filament and first-use prompts) are skipped.
    if (plater->is_background_process_update_scheduled())
        plater->update(false, true);
    plater->exit_gizmo();
    plater->update(true, true);

    bool model_fits     = false;
    bool validate_error = false;
    plater->validate_current_plate(model_fits, validate_error);
    if (!model_fits || validate_error) {
        nlohmann::json res = {{"error", !model_fits ? "Cannot slice: an object is outside the plate, exceeds the build height "
                                                      "or uses a filament that cannot be printed on this printer"
                                                    : "Cannot slice: the plate failed validation"}};
        const nlohmann::json errors = active_error_texts(plater);
        if (!errors.empty())
            res["errors"] = errors;
        return res;
    }

    // Same event as the Slice button (Plater::priv::on_action_slice_plate), which prepares the
    // filament and speed tables before reslice().
    wxPostEvent(plater, SimpleEvent(EVT_GLTOOLBAR_SLICE_PLATE));
    return {
        {"status", "requested"},
        {"plate_index", plater->get_partplate_list().get_curr_plate_index()},
        {"message", "Slicing of the current plate was requested. Poll get_slice_status for the result."}
    };
}

nlohmann::json MCPDispatcher::tool_get_slice_status(const nlohmann::json& /*args*/)
{
    Plater*    plater = wxGetApp().plater();
    PartPlate* plate  = plater->get_partplate_list().get_curr_plate();

    nlohmann::json res;
    res["is_slicing"]          = plater->is_background_process_slicing();
    res["current_plate_index"] = plater->get_partplate_list().get_curr_plate_index();
    res["slice_result_valid"]  = plate != nullptr && plate->is_slice_result_valid();
    res["has_toolpaths"]       = plater->has_toolpaths_to_export();
    if (plate != nullptr) {
        // Set when the last validation failed (bed type mismatch, objects outside the plate, ...);
        // reslice() then stops without slicing and the reason is only shown as a notification.
        res["validation_failed"]    = plate->is_apply_result_invalid();
        res["has_outside_objects"]  = plate->has_outside_object();
    }
    const nlohmann::json errors = active_error_texts(plater);
    if (!errors.empty())
        res["errors"] = errors;
    return res;
}

nlohmann::json MCPDispatcher::tool_load_model(const nlohmann::json& args)
{
    std::string file_path;
    bool        clear_first = false;
    if (!read_string(args, "file_path", file_path) || !read_bool(args, "clear_plate", clear_first))
        return {{"error", "Invalid argument types (file_path: string, clear_plate: boolean)"}};
    if (file_path.empty())
        return {{"error", "Missing required parameter 'file_path'"}};

    boost::filesystem::path path;
    std::string             err;
    if (!validate_model_path(file_path, path, err))
        return {{"error", err}};

    Plater* plater = wxGetApp().plater();
    if (clear_first && !plater->model().objects.empty())
        plater->delete_all_objects_from_model();

    // Geometry only: settings, custom G-code and scripts stored in .3mf projects are not imported.
    const std::vector<size_t> loaded = plater->load_files(std::vector<boost::filesystem::path>{path}, LoadStrategy::LoadModel);
    if (loaded.empty())
        return {{"error", "The file could not be loaded"}};

    nlohmann::json res;
    res["success"]                = true;
    res["file_name"]              = path.filename().string();
    res["loaded_objects_count"]   = loaded.size();
    const nlohmann::json objects  = objects_summary(plater->model());
    res["total_objects_on_plate"] = objects.size();
    res["objects"]                = objects;
    return res;
}

nlohmann::json MCPDispatcher::tool_clear_plate(const nlohmann::json& /*args*/)
{
    Plater* plater = wxGetApp().plater();
    if (plater->model().objects.empty())
        return {{"success", true}, {"message", "The project has no objects"}};
    // Undoable ("Delete All Objects" snapshot); unlike Plater::reset() it keeps the project,
    // its presets and plate settings.
    plater->delete_all_objects_from_model();
    return {{"success", true}, {"message", "All objects were removed (undo with Ctrl+Z in Bambu Studio)"}};
}

} // namespace GUI
} // namespace Slic3r
