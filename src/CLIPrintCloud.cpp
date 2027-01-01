#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include "CLIPrint.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "CLIPrintSubmit.hpp"
#include <boost/nowide/cstdlib.hpp>
#include <stdexcept>

namespace Slic3r::CLIPrint {

// Use Studio's normal plugin and account. Never fall back to another printer or transport.
static void with_cloud(const std::function<void(NetworkAgent &)> &action)
{
    if (data_dir().empty()) {
        const char *roaming = boost::nowide::getenv("APPDATA");
        if (!roaming || !*roaming) throw std::runtime_error("Cannot locate Studio settings.");
        set_data_dir(std::string(roaming) + "\\BambuStudio");
    }
    AppConfig config;
    if (!config.load().empty() || config.get("installed_networking") != "1")
        throw std::runtime_error("Set up networking in Bambu Studio first.");
    if (NetworkAgent::initialize_network_module() != 0)
        throw std::runtime_error("Could not load the Bambu network plugin.");
    struct Module {
        ~Module() { NetworkAgent::unload_network_module(); }
    } module;
    const auto version = NetworkAgent::get_version();
    if (version.size() < 8 || version.compare(0, 8, std::string(SLIC3R_VERSION), 0, 8) != 0 ||
        !NetworkAgent::get_bambu_source_entry())
        throw std::runtime_error("Incompatible Bambu network plugin.");

    NetworkAgent agent(data_dir());
    const auto region = config.get_country_code();
    if (!agent.get_network_agent() || agent.set_config_dir(data_dir()) != 0 ||
        agent.set_get_country_code_fn([region] { return region; }) != 0 ||
        agent.set_extra_http_header({{"X-BBL-Client-Type", "slicer"},
                                     {"X-BBL-Client-Name", "StudioCLI-Fork"},
                                     {"X-BBL-Client-Version", SLIC3R_VERSION}}) != 0 ||
        agent.set_cert_file(resources_dir() + "/cert", "slicer_base64.cer") != 0 ||
        agent.set_country_code(region) != 0 || agent.start() != 0 ||
        !agent.is_user_login())
        throw std::runtime_error("A signed-in Studio account is required.");

    if (agent.connect_server() != 0)
        throw std::runtime_error("Could not connect to Bambu Cloud.");
    action(agent);
}

void check_cloud()
{
    with_cloud([](NetworkAgent &agent) {
        const auto account = nlohmann::json::parse(printer_list(agent));
        if (!account.contains("devices") || !account.at("devices").is_array())
            throw std::runtime_error("Expected a cloud printer list.");
    });
}

void submit_cloud(BBL::PrintParams &job)
{
    with_cloud([&job](NetworkAgent &agent) { send_once(agent, job); });
}
} // namespace Slic3r::CLIPrint
