#ifndef slic3r_MCP_Dispatcher_hpp_
#define slic3r_MCP_Dispatcher_hpp_

#include <string>
#include "nlohmann/json.hpp"

namespace Slic3r {
namespace GUI {

// Stateless JSON-RPC 2.0 / MCP dispatcher. All tools touch GUI state, so everything here
// runs on the wx main thread; MCPSession hands requests over with wxTheApp->CallAfter().
class MCPDispatcher {
public:
    // Handles one JSON-RPC message and returns the response, or a null json for notifications.
    // Must be called on the main thread. Never throws.
    static nlohmann::json dispatch_on_main_thread(const nlohmann::json& request);

    static nlohmann::json make_response(const nlohmann::json& id, const nlohmann::json& result);
    static nlohmann::json make_error(const nlohmann::json& id, int code, const std::string& message);
    static nlohmann::json make_tool_result(const std::string& text, bool is_error = false);

    // Protocol versions this server negotiates; also checked against the MCP-Protocol-Version header.
    static bool is_supported_protocol_version(const std::string& version);

private:
    static nlohmann::json dispatch(const nlohmann::json& request);

    // MCP protocol methods
    static nlohmann::json handle_initialize(const nlohmann::json& params, const nlohmann::json& id);
    static nlohmann::json handle_tools_list(const nlohmann::json& id);
    static nlohmann::json handle_tools_call(const nlohmann::json& params, const nlohmann::json& id);

    // Tools
    static nlohmann::json tool_get_profile_summary(const nlohmann::json& args);
    static nlohmann::json tool_get_slicing_params(const nlohmann::json& args);
    static nlohmann::json tool_set_slicing_params(const nlohmann::json& args);
    static nlohmann::json tool_get_plater_info(const nlohmann::json& args);
    static nlohmann::json tool_paint_part(const nlohmann::json& args);
    static nlohmann::json tool_slice_project(const nlohmann::json& args);
    static nlohmann::json tool_get_slice_status(const nlohmann::json& args);
    static nlohmann::json tool_load_model(const nlohmann::json& args);
    static nlohmann::json tool_clear_plate(const nlohmann::json& args);
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_MCP_Dispatcher_hpp_
