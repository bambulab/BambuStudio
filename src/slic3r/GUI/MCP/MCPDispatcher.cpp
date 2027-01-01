#include "MCPDispatcher.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#include <wx/app.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/evtloop.h>
#include <wx/html/htmlwin.h>
#include <wx/stattext.h>
#include <wx/thread.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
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

// 2025-03-26 is left out on purpose: it requires JSON-RPC batches, which this server rejects
// (2025-06-18 removed them again).
const std::vector<std::string>& supported_protocol_versions()
{
    static const std::vector<std::string> versions = {"2025-06-18", "2024-11-05"};
    return versions;
}

// True while the app runs a nested event loop: a modal dialog (ours or the user's), a progress
// dialog or anything else that yields. Queued CallAfter() callbacks run inside such loops, so a
// tool would otherwise act behind a dialog that is waiting for the user.
bool modal_ui_active()
{
    if (!dialogStack.empty())
        return true;
    wxEventLoopBase* active = wxEventLoopBase::GetActive();
    if (active == nullptr || active->IsYielding())
        return true;
    const wxEventLoopBase* main_loop = wxTheApp != nullptr ? wxTheApp->GetMainLoop() : nullptr;
    return main_loop != nullptr && active != main_loop;
}

void collect_dialog_text(wxWindow* window, std::vector<std::string>& out)
{
    for (wxWindowList::compatibility_iterator node = window->GetChildren().GetFirst(); node; node = node->GetNext()) {
        wxWindow* child = node->GetData();
        wxString  text;
        if (auto* html = dynamic_cast<wxHtmlWindow*>(child))
            text = html->ToText();
        else if (auto* label = dynamic_cast<wxStaticText*>(child))
            text = label->GetLabelText();
        text.Trim(true).Trim(false);
        if (!text.empty())
            out.emplace_back(text.ToUTF8().data());
        collect_dialog_text(child, out);
    }
}

// Title and message of a dialog, for the tool result.
std::string dialog_text(wxDialog* dialog)
{
    std::vector<std::string> parts;
    wxString title = dialog->GetTitle();
    title.Trim(true).Trim(false);
    if (!title.empty())
        parts.emplace_back(title.ToUTF8().data());
    collect_dialog_text(dialog, parts);
    std::string text = boost::algorithm::join(parts, " | ");
    if (text.size() > 1000)
        text = text.substr(0, 1000) + "...";
    return text;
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
    if (!it->is_number_integer() ||
        (it->is_number_unsigned() && it->get<unsigned long long>() > static_cast<unsigned long long>(std::numeric_limits<int>::max())))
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

// JSON integers above INT64_MAX are stored unsigned; get<long long>() would turn them negative.
std::string json_integer_to_string(const nlohmann::json& v)
{
    return v.is_number_unsigned() ? std::to_string(v.get<unsigned long long>()) : std::to_string(v.get<long long>());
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
        out = json_integer_to_string(v);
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

// A complete decimal number: optional sign, digits with at most one '.', optional exponent.
// The config parser reads numbers with `istream >> value` and ignores whatever follows, so
// "120%", "0,2" or "4abc" would otherwise be stored as 120, 0 and 4.
bool is_plain_number(const std::string& s)
{
    size_t i = 0;
    const size_t n = s.size();
    if (i < n && (s[i] == '+' || s[i] == '-'))
        ++i;
    size_t digits = 0;
    bool   dot    = false;
    for (; i < n; ++i) {
        if (std::isdigit(static_cast<unsigned char>(s[i])))
            ++digits;
        else if (s[i] == '.' && !dot)
            dot = true;
        else
            break;
    }
    if (digits == 0)
        return false;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            ++i;
        size_t exponent_digits = 0;
        for (; i < n && std::isdigit(static_cast<unsigned char>(s[i])); ++i)
            ++exponent_digits;
        if (exponent_digits == 0)
            return false;
    }
    return i == n;
}

bool is_plain_integer(const std::string& s)
{
    const size_t start = !s.empty() && (s[0] == '+' || s[0] == '-') ? 1 : 0;
    return start < s.size() && s.size() <= start + 10 &&
           std::all_of(s.begin() + start, s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// Converts one JSON value to the text of one element of `def`. Numbers must be complete, whole
// numbers are required for integer settings, and a percentage is accepted only where the setting
// takes one.
bool element_to_config_string(const nlohmann::json& v, const ConfigOptionDef* def, std::string& out, std::string& err)
{
    if (def->nullable && v.is_string() && v.get<std::string>() == "nil") {
        out = "nil";
        return true;
    }
    const auto base = static_cast<ConfigOptionType>(def->type & ~coVectorType);
    switch (base) {
    case coInt: {
        if (v.is_number_integer()) {
            out = json_integer_to_string(v);
            if (is_plain_integer(out))
                return true;
            err = "is out of range";
            return false;
        }
        if (v.is_number_float()) {
            const double d = v.get<double>();
            if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) <= 2147483647.) {
                out = std::to_string(static_cast<long long>(d));
                return true;
            }
        } else if (v.is_string()) {
            out = boost::algorithm::trim_copy(v.get<std::string>());
            if (is_plain_integer(out))
                return true;
        }
        err = "expects a whole number";
        return false;
    }
    case coFloat:
    case coPercent:
    case coFloatOrPercent: {
        const bool percent_allowed = base != coFloat;
        if (v.is_number_integer()) {
            out = json_integer_to_string(v);
        } else if (v.is_number_float()) {
            if (!std::isfinite(v.get<double>())) {
                err = "expects a finite number";
                return false;
            }
            out = float_to_string_decimal_point(v.get<double>());
        } else if (v.is_string()) {
            out = boost::algorithm::trim_copy(v.get<std::string>());
        } else {
            err = "expects a number";
            return false;
        }
        std::string number     = out;
        const bool  is_percent = !number.empty() && number.back() == '%';
        if (is_percent) {
            if (!percent_allowed) {
                err = "expects a value in the setting's own unit, not a percentage";
                return false;
            }
            number.pop_back();
        }
        if (!is_plain_number(number)) {
            err = percent_allowed ? "expects a number or a percentage such as \"50%\" (use '.' as the decimal separator)"
                                  : "expects a number (use '.' as the decimal separator)";
            return false;
        }
        // Same rule as the settings dialog, which asks "is it % or mm?" here; a tool cannot ask.
        if (base == coFloatOrPercent && !is_percent && def->sidetext.rfind("mm ") != std::string::npos &&
            string_to_double_decimal_point(number) > def->max_literal) {
            err = "is ambiguous: give a percentage such as \"" + number + "%\", or a length of at most " +
                  float_to_string_decimal_point(def->max_literal) + " mm";
            return false;
        }
        return true;
    }
    default:
        // Booleans and enums: deserialize() rejects invalid text, but drops an empty last element.
        if (!json_scalar_to_config_string(v, out)) {
            err = "unsupported value type";
            return false;
        }
        boost::algorithm::trim(out);
        if (out.empty()) {
            err = "has an empty value";
            return false;
        }
        return true;
    }
}

// Serializes a JSON value for `def`. Vector settings (one value per extruder or variant) take a
// list of exactly as many values as they have now, either as a JSON array or as the
// comma-separated text get_slicing_params returns, or a single value that is used for all of them.
bool build_config_value(const nlohmann::json& value, const ConfigOptionDef* def, const ConfigOption* current, std::string& out, std::string& err)
{
    const bool is_vector = (def->type & coVectorType) != 0;

    std::vector<nlohmann::json> elements;
    bool                        is_list = false;
    if (value.is_array()) {
        is_list = true;
        for (const auto& element : value)
            elements.push_back(element);
    } else if (value.is_string() && value.get<std::string>().find(',') != std::string::npos) {
        is_list = true;
        std::vector<std::string> parts;
        boost::algorithm::split(parts, value.get<std::string>(), boost::is_any_of(","));
        for (const std::string& part : parts)
            elements.emplace_back(part);
    } else {
        elements.push_back(value);
    }

    if (is_list && !is_vector) {
        err = "expects a single value, not a list (use '.' as the decimal separator)";
        return false;
    }
    const auto*  vec = dynamic_cast<const ConfigOptionVectorBase*>(current);
    const size_t n   = std::max<size_t>(1, vec ? vec->size() : 1);
    if (is_list && elements.size() != n) {
        err = "expects " + std::to_string(n) + (n == 1 ? " value" : " values (one per extruder or variant)") +
              ", or a single value for all of them";
        return false;
    }

    std::vector<std::string> parts;
    for (const auto& element : elements) {
        if (!(element.is_string() || element.is_number() || element.is_boolean())) {
            err = "unsupported value type";
            return false;
        }
        std::string part;
        if (!element_to_config_string(element, def, part, err))
            return false;
        parts.push_back(std::move(part));
    }
    if (is_vector && !is_list) {
        // A copy: assign() must not be given a reference into the vector it refills.
        const std::string single = parts.front();
        parts.assign(n, single);
    }
    out = boost::algorithm::join(parts, ",");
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

#ifdef _WIN32
// Only paths on a local drive: no share, device or object manager prefix (\\server, \\?\, \??\),
// no alternate data stream (notes.txt:cube.stl) and no drive letter mapped to a share.
bool is_local_drive_path(const boost::filesystem::path& p)
{
    const std::wstring full = p.wstring();
    const std::wstring root = p.root_name().wstring();
    if (root.size() != 2 || root[1] != L':' || full.find(L':', 2) != std::wstring::npos)
        return false;
    return ::GetDriveTypeW((root + L"\\").c_str()) != DRIVE_REMOTE;
}

// Follows the links in an absolute path one by one. canonical() opens the target of a link, which
// for a share already makes Windows connect to it with the user's credentials.
bool links_stay_on_local_drives(boost::filesystem::path p)
{
    for (int links = 0; links < 32; ++links) {
        if (!is_local_drive_path(p))
            return false;
        boost::filesystem::path       done     = p.root_path();
        const boost::filesystem::path relative = p.relative_path();
        bool                          is_link  = false;
        for (auto it = relative.begin(); it != relative.end() && !is_link; ++it) {
            done /= *it;
            boost::system::error_code ec;
            if (!boost::filesystem::is_symlink(boost::filesystem::symlink_status(done, ec)))
                continue;
            const boost::filesystem::path target = boost::filesystem::read_symlink(done, ec);
            if (ec)
                return false;
            is_link = true;
            p = target.has_root_name()      ? target :
                target.has_root_directory() ? done.root_name() / target :
                                              done.parent_path() / target;
            for (auto rest = std::next(it); rest != relative.end(); ++rest)
                p /= *rest;
        }
        if (!is_link)
            return true;
    }
    return false;
}
#endif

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
#ifdef _WIN32
    if (!links_stay_on_local_drives(p)) {
        err = "Only files on local drives are allowed";
        return false;
    }
#endif

    boost::system::error_code ec;
    boost::filesystem::path   canon = boost::filesystem::canonical(p, ec);
    if (ec || !boost::filesystem::is_regular_file(canon, ec) || ec) {
        err = "File not found or not a regular file";
        return false;
    }

#ifdef _WIN32
    if (!is_local_drive_path(canon)) {
        err = "Only files on local drives are allowed";
        return false;
    }
    // The short name of a file (NOTAMO~1.STL) can have another ending than its long name.
    std::wstring long_name(32768, L'\0');
    const DWORD  length = ::GetLongPathNameW(canon.wstring().c_str(), &long_name[0], static_cast<DWORD>(long_name.size()));
    if (length == 0 || length >= long_name.size()) {
        err = "The full name of the file could not be read";
        return false;
    }
    long_name.resize(length);
    canon = boost::filesystem::path(long_name);
#endif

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

// Plate of the object's first instance, or -1 when it is not fully on any plate.
int object_plate_index(Plater* plater, size_t obj_idx)
{
    return plater->get_partplate_list().find_instance_belongs(static_cast<int>(obj_idx), 0);
}

nlohmann::json objects_summary(Plater* plater)
{
    const Model&   model   = plater->model();
    nlohmann::json objects = nlohmann::json::array();
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject* obj = model.objects[i];
        if (!obj)
            continue;
        const Vec3d size = obj->raw_bounding_box().size();
        objects.push_back({{"index", i}, {"name", obj->name}, {"plate_index", object_plate_index(plater, i)},
                           {"dimensions_mm", {{"x", size.x()}, {"y", size.y()}, {"z", size.z()}}},
                           {"volumes_count", obj->volumes.size()}});
    }
    return objects;
}

// Bambu Studio asks whether to scale an object down when it is more than 10 times larger than the
// plate (Plater::priv::load_model_objects()). A tool cannot answer, and the object cannot be printed.
std::string too_large_for_plate(const Model& model, const BuildVolume& build_volume)
{
    const Vec2d bed = build_volume.bounding_volume2d().size() - 2. * Vec2d::Ones();
    for (const ModelObject* object : model.objects) {
        std::vector<Vec3d> sizes;
        for (size_t i = 0; i < object->instances.size(); ++i)
            sizes.push_back(object->instance_bounding_box(i).size());
        if (sizes.empty())
            sizes.push_back(object->raw_mesh_bounding_box().size());
        for (const Vec3d& size : sizes)
            if (size.x() > 10. * bed.x() || size.y() > 10. * bed.y())
                return "The model is " + float_to_string_decimal_point(size.x(), 1) + " x " + float_to_string_decimal_point(size.y(), 1) +
                       " x " + float_to_string_decimal_point(size.z(), 1) +
                       " mm, more than 10 times larger than the plate. It was not loaded; check the unit of the file.";
    }
    return std::string();
}

// Settings whose value differs between two states of the same config, with the new value (null when
// the setting is gone).
nlohmann::json changed_settings(const DynamicPrintConfig& before, const DynamicPrintConfig& after)
{
    nlohmann::json changed = nlohmann::json::object();
    for (const std::string& key : after.keys())
        if (!before.has(key) || *before.option(key) != *after.option(key))
            changed[key] = after.opt_serialize(key);
    for (const std::string& key : before.keys())
        if (!after.has(key))
            changed[key] = nullptr;
    return changed;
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

bool MCPDispatcher::is_supported_protocol_version(const std::string& version)
{
    const auto& supported = supported_protocol_versions();
    return std::find(supported.begin(), supported.end(), version) != supported.end();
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

        // is_recreating_gui(): the main window is being rebuilt (language change); between
        // MainFrame::shutdown() and the new window, is_closing() is still false.
        GUI_App& app = wxGetApp();
        if (app.is_closing() || app.is_recreating_gui() || app.mainframe == nullptr || app.plater() == nullptr ||
            app.preset_bundle == nullptr)
            return make_error(id, -32000, "Bambu Studio is closing or not ready yet");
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

static nlohmann::json build_tool_definitions()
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
                        "'thermal'). The 'thermal' group reads the filament preset unless 'category' is given. Keys the preset "
                        "does not have are listed under '_unknown', with the category that has them under '_found_in'. "
                        "Print host credentials are never returned."},
        {"inputSchema", {
            {"type", "object"},
            {"properties", {
                {"category", {{"type", "string"}, {"enum", {"process", "filament", "printer", "project"}},
                              {"description", "Where to read: 'process' (default), 'filament' (the slot given by filament_slot), "
                                              "'printer', or 'project' (per-project values such as wipe_tower_x / wipe_tower_y and "
                                              "the flushing volumes)."}}},
                {"filament_slot", {{"type", "integer"}, {"minimum", 1},
                                   {"description", "Filament slot (1-based) for category 'filament'. Default 1."}}},
                {"keys", {{"type", "array"}, {"items", {{"type", "string"}}}, {"maxItems", 64},
                          {"description", "Setting keys, e.g. ['xy_contour_compensation', 'xy_hole_compensation']."}}},
                {"group", {{"type", "string"}, {"enum", {"precision", "quality", "strength", "speed", "support", "thermal"}}}}
            }}
        }}
    });

    tools.push_back({
        {"name", "set_slicing_params"},
        {"description", "Changes numeric, boolean and enum settings of the active process (print) preset and refreshes the GUI. "
                        "Values must be complete numbers ('.' as decimal separator), whole numbers for counts, and percentages "
                        "only where a setting takes them; they are checked against each setting's range. Bambu Studio then checks "
                        "them against the other settings and may change or reset some: 'applied_parameters' holds the values as "
                        "they are afterwards, and changed values are reported under 'errors'. Other settings it changes along are "
                        "listed under 'also_changed', settings of single plates under 'plate_settings_changed'. A per-extruder setting takes one "
                        "value per extruder (array or comma-separated text, as get_slicing_params returns it) or a single value "
                        "for all. Text settings (custom G-code, post-processing scripts, file name format) and filament/printer "
                        "settings cannot be changed."},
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
        {"description", "Lists the objects in the project: names, the plate each one is on (plate_index, -1 = on no plate), "
                        "dimensions (mm), parts with their type, and assigned filament slots (0 = inherited). slice_project slices "
                        "current_plate_index."},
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
        {"description", "Slices the current plate (current_plate_index in get_plater_info), the same way as the Slice button. "
                        "Returns immediately; poll get_slice_status. Refused when the process preset has post-processing scripts and "
                        "the user has not decided yet whether Bambu Studio may run them."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "get_slice_status"},
        {"description", "Reports whether slicing is running, whether the current plate has a valid slicing result and, when slicing cannot start, the validation or slicing errors shown in Bambu Studio."},
        {"inputSchema", no_args}
    });

    tools.push_back({
        {"name", "load_model"},
        {"description", "Imports a model file (.stl, .step, .stp, .3mf, .obj, .amf) from an absolute local path as one undo step. "
                        "Only geometry is imported: settings, G-code and scripts stored in .3mf projects are ignored, and so are "
                        "colors, textures and .obj material files outside the folder of the model. STEP files that refer "
                        "to other files and network paths are rejected. If the file cannot be loaded or is more than 10 "
                        "times larger than the plate, the project is left as it was. Files without a unit are read as "
                        "millimeters; check dimensions_mm in the result."},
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

    // handle_tools_call() refuses arguments that are not listed.
    for (nlohmann::json& tool : tools)
        tool["inputSchema"]["additionalProperties"] = false;
    return tools;
}

static const nlohmann::json& tool_definitions()
{
    static const nlohmann::json definitions = build_tool_definitions();
    return definitions;
}

// Empty when every argument is one the tool knows.
static std::string unknown_argument_error(const std::string& tool_name, const nlohmann::json& args)
{
    for (const nlohmann::json& tool : tool_definitions()) {
        if (tool["name"] != tool_name)
            continue;
        const nlohmann::json& properties = tool["inputSchema"]["properties"];
        for (auto arg = args.begin(); arg != args.end(); ++arg) {
            if (properties.contains(arg.key()))
                continue;
            std::vector<std::string> known;
            for (auto property = properties.begin(); property != properties.end(); ++property)
                known.push_back(property.key());
            return "Unknown argument '" + arg.key().substr(0, 64) + "'. " +
                   (known.empty() ? "This tool takes no arguments." : "Known arguments: " + boost::algorithm::join(known, ", "));
        }
    }
    return std::string();
}

nlohmann::json MCPDispatcher::handle_tools_list(const nlohmann::json& id)
{
    return make_response(id, {{"tools", tool_definitions()}});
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
    const std::string argument_error = unknown_argument_error(tool_name, args);
    if (!argument_error.empty())
        return make_response(id, make_tool_result(dump_pretty({{"error", argument_error}}), true));

    // Tools change the project and the presets. They must not run inside a nested event loop
    // (a dialog the user has open, a progress window, another tool waiting in one) or while a
    // project is being opened.
    if (g_request_active)
        return make_error(id, -32000, "Bambu Studio is busy with another MCP request. Retry later.");
    if (modal_ui_active())
        return make_error(id, -32000, "Bambu Studio is busy: a dialog or progress window is open. Retry when it has been closed.");
    if (wxGetApp().plater()->is_loading_project())
        return make_error(id, -32000, "Bambu Studio is opening a project. Retry later.");

    g_request_active = true;
    // Dialogs a tool would open are answered with wxID_CANCEL ("no") instead of being shown, and
    // their text is returned with the result.
    std::vector<std::string> suppressed_dialogs;
    dialogInterceptor = [&suppressed_dialogs](wxDialog* dialog) {
        suppressed_dialogs.push_back(dialog_text(dialog));
        BOOST_LOG_TRIVIAL(warning) << "[MCP] Suppressed a dialog: " << suppressed_dialogs.back();
        return static_cast<int>(wxID_CANCEL);
    };
    struct ResetActive
    {
        ~ResetActive()
        {
            dialogInterceptor = nullptr;
            g_request_active  = false;
        }
    } reset_active;

    BOOST_LOG_TRIVIAL(info) << "[MCP] tools/call " << tool_name;
    try {
        nlohmann::json tool_res = tool->second(args);
        if (!suppressed_dialogs.empty() && tool_res.is_object())
            tool_res["dialogs_answered_no"] = suppressed_dialogs;
        const bool is_error = tool_res.is_object() && tool_res.contains("error");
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
            {"plate_index", object_plate_index(plater, i)},
            {"volumes_count", obj->volumes.size()},
            {"dimensions_mm", {{"x", sz.x()}, {"y", sz.y()}, {"z", sz.z()}}}
        });
    }
    j["plater"] = {
        {"is_slicing", plater->is_background_process_slicing()},
        {"current_plate_index", plater->get_partplate_list().get_curr_plate_index()},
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

    bool has_slot = false;
    int  slot     = 1;
    if (!read_int(args, "filament_slot", has_slot, slot))
        return {{"error", "'filament_slot' must be an integer"}};

    // The filament of a slot: the preset open in the editor (with unsaved changes) if it is that
    // one, otherwise the saved preset. get_edited_preset() alone follows whichever slot the user
    // last opened for editing.
    auto filament_config = [bundle](int slot_1based) -> const DynamicPrintConfig* {
        if (slot_1based < 1 || slot_1based > static_cast<int>(bundle->filament_presets.size()))
            return nullptr;
        const std::string& name   = bundle->filament_presets[slot_1based - 1];
        const Preset&      edited = bundle->filaments.get_edited_preset();
        if (edited.name == name)
            return &edited.config;
        const Preset* preset = static_cast<const PresetCollection&>(bundle->filaments).find_preset(name, false);
        return preset != nullptr ? &preset->config : nullptr;
    };

    const DynamicPrintConfig* cfg = nullptr;
    if (category.empty() || category == "process") {
        category = "process";
        cfg      = &bundle->prints.get_edited_preset().config;
    } else if (category == "filament") {
        cfg = filament_config(slot);
        if (cfg == nullptr)
            return {{"error", "filament_slot must be between 1 and " + std::to_string(bundle->filament_presets.size())}};
    } else if (category == "printer" || category == "machine") {
        category = "printer";
        cfg      = &bundle->printers.get_edited_preset().config;
    } else if (category == "project") {
        cfg = &bundle->project_config;
    } else {
        return {{"error", "Unknown category '" + category + "' (use 'process', 'filament', 'printer' or 'project')"}};
    }

    const std::vector<std::pair<std::string, const DynamicPrintConfig*>> other_categories = {
        {"process", &bundle->prints.get_edited_preset().config},
        {"filament", filament_config(1)},
        {"printer", &bundle->printers.get_edited_preset().config},
        {"project", &bundle->project_config},
    };

    nlohmann::json res      = nlohmann::json::object();
    nlohmann::json redacted = nlohmann::json::array();
    nlohmann::json unknown  = nlohmann::json::array();
    nlohmann::json found_in = nlohmann::json::object();
    for (const auto& k : keys) {
        if (is_secret_key(k)) {
            redacted.push_back(k);
            continue;
        }
        if (cfg->has(k)) {
            res[k] = cfg->opt_serialize(k);
            continue;
        }
        // Not a key of this category: say so, and where it lives if anywhere, instead of returning
        // null, which looks the same as a misspelled key.
        unknown.push_back(k);
        for (const auto& [name, other] : other_categories)
            if (name != category && other != nullptr && other->has(k)) {
                found_in[k] = name;
                break;
            }
    }
    if (!redacted.empty())
        res["_redacted"] = redacted;
    if (!unknown.empty())
        res["_unknown"] = unknown;
    if (!found_in.empty())
        res["_found_in"] = found_in;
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

    // To report what Tab::update() changes along: other settings, and settings of single plates
    // (spiral mode).
    PartPlateList&                  plates        = wxGetApp().plater()->get_partplate_list();
    const DynamicPrintConfig        config_before = cfg;
    std::vector<DynamicPrintConfig> plates_before;
    for (int i = 0; i < plates.get_plate_count(); ++i)
        plates_before.push_back(*plates.get_plate(i)->config());

    nlohmann::json written = nlohmann::json::object();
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
        const auto* candidate_vec = dynamic_cast<const ConfigOptionVectorBase*>(candidate.get());
        const auto* current_vec   = dynamic_cast<const ConfigOptionVectorBase*>(current);
        if (candidate_vec != nullptr && current_vec != nullptr && candidate_vec->size() != std::max<size_t>(1, current_vec->size())) {
            errors[key] = "Invalid value: wrong number of values";
            continue;
        }
        if (!value_in_range(candidate.get(), def)) {
            errors[key] = "Value out of range (" + describe_range(def) + ")";
            continue;
        }

        current->set(candidate.get());
        written[key] = cfg.opt_serialize(key);
    }

    nlohmann::json applied       = nlohmann::json::object();
    nlohmann::json also_changed  = nlohmann::json::object();
    nlohmann::json plate_changes = nlohmann::json::array();
    bool           any_change    = false;
    if (!written.empty()) {
        // Tab::update() checks the settings against each other (ConfigManipulation) and may change
        // or reset them, possibly after a question the dialog interceptor answers with "no".
        if (Tab* print_tab = wxGetApp().get_tab(Preset::TYPE_PRINT)) {
            print_tab->update_dirty();
            print_tab->reload_config();
            print_tab->update();
            print_tab->update_dirty();
        }
        wxGetApp().plater()->schedule_background_process();

        // Report the values as they are now, not as they were written.
        const DynamicPrintConfig& now = bundle->prints.get_edited_preset().config;
        for (auto it = written.begin(); it != written.end(); ++it) {
            const std::string value = now.has(it.key()) ? now.opt_serialize(it.key()) : std::string();
            if (value == it.value().get<std::string>())
                applied[it.key()] = value;
            else
                errors[it.key()] = "Bambu Studio changed this value to '" + value +
                                   "' after checking it against the other settings (see dialogs_answered_no, if any)";
        }

        also_changed = changed_settings(config_before, now);
        any_change   = !also_changed.empty();
        for (auto it = written.begin(); it != written.end(); ++it)
            also_changed.erase(it.key());
        for (int i = 0; i < plates.get_plate_count() && i < static_cast<int>(plates_before.size()); ++i) {
            const nlohmann::json changed = changed_settings(plates_before[i], *plates.get_plate(i)->config());
            if (!changed.empty())
                plate_changes.push_back({{"plate_index", i}, {"settings", changed}});
        }
        any_change = any_change || !plate_changes.empty();
    }

    nlohmann::json res;
    if (applied.empty() && !errors.empty())
        res["error"] = any_change ? "No setting has the requested value, but some settings changed. See 'errors', 'also_changed' "
                                    "and 'plate_settings_changed'." :
                                    "No setting was changed";
    res["success"]            = errors.empty();
    res["applied_parameters"] = applied;
    if (!also_changed.empty())
        res["also_changed"] = also_changed;
    if (!plate_changes.empty())
        res["plate_settings_changed"] = plate_changes;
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
        obj_json["plate_index"]       = object_plate_index(plater, obj_idx);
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
    // As in ObjectList::set_extruder_for_selected_items(): the flagged-nozzle warning depends on
    // which slots the current plate prints with.
    plater->sidebar().update_incompatible_nozzle_notifications();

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

    // Plater::reslice() would return without slicing (and without an error to report) in these
    // cases, or ask a question first.
    if (plater->sidebar().has_broken_mixed_filament())
        return {{"error", "Cannot slice: a mixed filament used on this plate is broken. Fix it in the filament list."}};
    if (plater->sidebar().has_incompatible_filament())
        return {{"error", "Cannot slice: this plate uses a filament that is flagged as incompatible with the nozzle."}};
    if (plater->needs_post_process_script_confirmation())
        return {{"error", "Cannot slice over MCP: the process preset has post-processing scripts, and Bambu Studio has to ask "
                          "the user first whether to run them. Slice once from Bambu Studio and answer the question."}};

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
    // Bambu Studio does not add models either while it shows a G-code file.
    if (plater->only_gcode_mode() || plater->using_exported_file())
        return {{"error", "Cannot load a model while Bambu Studio shows a G-code file. Open or create a project first."}};
    const bool remove_objects = clear_first && !plater->model().objects.empty();

    // Runs once the file has been read, so a file that cannot be loaded leaves the objects, the undo
    // history and the slicing result alone. One undo step covers removing the old objects and
    // importing the new ones: load_files() takes none of its own, and the snapshot suppresses the one
    // of delete_all_objects_from_model().
    std::optional<Plater::TakeSnapshot> snapshot;
    std::string                         refused;
    auto before_import = [&](const Model& model) {
        refused = too_large_for_plate(model, plater->build_volume());
        if (!refused.empty())
            return false;
        snapshot.emplace(plater, remove_objects ? "Replace Objects" : "Import Object");
        if (remove_objects)
            plater->delete_all_objects_from_model();
        return true;
    };
    // Geometry only: settings, custom G-code and scripts stored in .3mf projects are not imported.
    std::vector<size_t> loaded;
    std::exception_ptr  failure;
    try {
        loaded = plater->load_files(std::vector<boost::filesystem::path>{path}, LoadStrategy::LoadModel | LoadStrategy::NonInteractive,
                                    false, before_import);
    } catch (...) {
        failure = std::current_exception();
        loaded.clear();
    }
    const bool project_changed = snapshot.has_value();
    snapshot.reset();
    // The import had begun: the user pressed Cancel in the progress window, or it failed half way.
    if (loaded.empty() && project_changed)
        plater->undo();
    if (failure)
        std::rethrow_exception(failure);
    if (!refused.empty())
        return {{"error", refused}};
    if (loaded.empty())
        return {{"error", "The file could not be loaded or has no geometry; the project was not changed"}};

    nlohmann::json res;
    res["success"]                = true;
    res["file_name"]              = path.filename().string();
    res["loaded_objects_count"]   = loaded.size();
    const nlohmann::json objects  = objects_summary(plater);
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
