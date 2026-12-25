#include <nlohmann/json.hpp>
#include "DevInfo.h"
#include "DevManager.h"
#include "DevUtil.h"

/* mac need the macro while including <boost/stacktrace.hpp>*/
#ifdef  __APPLE__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#include <boost/stacktrace.hpp>

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/DeviceWeb/DeviceWebPage.hpp"
#include "slic3r/Utils/BBLUtil.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Time.hpp"

#include <boost/thread.hpp>
#include "libslic3r/Log.hpp"

using namespace nlohmann;

namespace Slic3r
{
    DeviceManager::DeviceManager(NetworkAgent* agent)
    {
        m_agent = agent;
        m_refresher = new DeviceManagerRefresher(this);

        DevPrinterConfigUtil::InitFilePath(resources_dir());
    }

    DeviceManager::~DeviceManager()
    {
        stop_restore_local_machines();

        delete m_refresher;

        for (auto it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            if (it->second)
            {
                delete it->second;
                it->second = nullptr;
            }
        }
        localMachineList.clear();

        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second)
            {
                delete it->second;
                it->second = nullptr;
            }
        }
        userMachineList.clear();
    }


    void DeviceManager::EnableMultiMachine(bool enable)
    {
        m_agent->enable_multi_machine(enable);
        m_enable_mutil_machine = enable;
    }

    void DeviceManager::start_refresher() { m_refresher->Start(); }
    void DeviceManager::stop_refresher() { m_refresher->Stop(); }


    void DeviceManager::keep_alive()
    {
        MachineObject* obj = this->get_selected_machine();
        if (obj)
        {
            if (obj->keep_alive_count == 0)
            {
                obj->last_keep_alive = std::chrono::system_clock::now();
            }
            obj->keep_alive_count++;
            std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
            auto internal = std::chrono::duration_cast<std::chrono::milliseconds>(start - obj->last_keep_alive);
            if (internal.count() > TIMEOUT_FOR_KEEPALIVE && (internal.count() < 1000 * 60 * 60 * 300))
            {
                BOOST_LOG_TRIVIAL(info) << "keep alive = " << internal.count() << ", count = " << obj->keep_alive_count;
                obj->command_request_push_all();
                obj->last_keep_alive = start;
            }
            else if (obj->m_push_count == 0)
            {
                BOOST_LOG_TRIVIAL(info) << "keep alive = " << internal.count() << ", push_count = 0, count = " << obj->keep_alive_count;
                obj->command_request_push_all();
                obj->last_keep_alive = start;
            }
        }
    }

    void DeviceManager::check_pushing()
    {
        keep_alive();
        MachineObject* obj = this->get_selected_machine();

        std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
        auto internal = std::chrono::duration_cast<std::chrono::milliseconds>(start - obj->last_update_time);

        if (obj && !obj->is_support_mqtt_alive)
        {
            if (internal.count() > TIMEOUT_FOR_STRAT && internal.count() < 1000 * 60 * 60 * 300)
            {
                BOOST_LOG_TRIVIAL(info) << "command_pushing: diff = " << internal.count();
                obj->command_pushing("start");
            }
        }
    }

    void DeviceManager::on_machine_alive(std::string json_str)
    {
        try {
            json j = json::parse(json_str);
            std::string dev_name        = j["dev_name"].get<std::string>();
            std::string dev_id          = j["dev_id"].get<std::string>();
            std::string dev_ip          = j["dev_ip"].get<std::string>();
            if (!DevUtil::is_valid_ipv4(dev_ip)) {
                return;
            }
            std::string printer_type_str= j["dev_type"].get<std::string>();
            std::string printer_signal  = j["dev_signal"].get<std::string>();
            std::string connect_type    = j["connect_type"].get<std::string>();
            std::string bind_state      = j["bind_state"].get<std::string>();

            if (connect_type == "farm") {
                connect_type ="lan";
                bind_state   = "free";
            }

            std::string sec_link = "";
            std::string ssdp_version = "";
            if (j.contains("sec_link")) {
                sec_link = j["sec_link"].get<std::string>();
            }
            if (j.contains("ssdp_version")) {
                ssdp_version = j["ssdp_version"].get<std::string>();
            }
            std::string connection_name = "";
            if (j.contains("connection_name")) {
                connection_name = j["connection_name"].get<std::string>();
            }

            const std::string parsed_type = _parse_printer_type(printer_type_str);
            const std::string type_by_sn  = DevPrinterConfigUtil::get_printer_type_by_dev_id(dev_id);
            if (!DevPrinterConfigUtil::is_printer_visible_in_this_build(parsed_type) ||
                (!type_by_sn.empty() && !DevPrinterConfigUtil::is_printer_visible_in_this_build(type_by_sn))) {
                BOOST_LOG_TRIVIAL(trace) << "skip printer without fdm mode, type=" << parsed_type << ", sn_type=" << type_by_sn << " "
                                         << KV(log_key::dev_id, dev_id);
                return;
            }

            MachineObject* obj;

            /* update userMachineList info */
            auto it = userMachineList.find(dev_id);
            if (it != userMachineList.end()) {
                if (it->second->get_dev_ip() != dev_ip ||
                    it->second->bind_state != bind_state ||
                    it->second->bind_sec_link != sec_link ||
                    it->second->connection_type() != connect_type ||
                    it->second->bind_ssdp_version != ssdp_version)
                {
                    if (it->second->bind_state != bind_state) {
                        OnMachineBindStateChanged(it->second, bind_state);
                    }

                    it->second->set_dev_ip(dev_ip);
                    it->second->bind_state          = bind_state;
                    it->second->bind_sec_link       = sec_link;
                    it->second->GetInfo()->SetConnectionType(connect_type);
                    it->second->bind_ssdp_version   = ssdp_version;
                    BOOST_LOG_TRIVIAL(info) << "UpdateUserMachineInfo " << KV(log_key::dev_id, dev_id) << KV(log_key::dev_ip, dev_ip)
                                            << "printer_name= " << KV(log_key::dev_name, dev_name) << "con_type= " << connect_type << ", signal= "
                                            << printer_signal << ", bind_state= " << bind_state;
                }
            }

            /* update localMachineList */
            bool remove_local_machine = false;
            it = localMachineList.find(dev_id);
            if (it != localMachineList.end()) {
                // update properties
                /* ip changed */
                obj = it->second;
                remove_local_machine = connect_type == "cloud" && obj->is_lan_mode_printer();

                if (obj->get_dev_ip().compare(dev_ip) != 0) {
                    if ( connection_name.empty() ) {
                        BOOST_LOG_TRIVIAL(info) << "MachineObject IP changed from " << KV(log_key::dev_ip, obj->get_dev_ip()) << "to "
                                                << KV(log_key::dev_ip, dev_ip);
                        obj->set_dev_ip(dev_ip);
                    }
                    else {
                        if ( obj->dev_connection_name.empty() || obj->dev_connection_name.compare(connection_name) == 0) {
                            BOOST_LOG_TRIVIAL(info) << "MachineObject IP changed from " << KV(log_key::dev_ip, obj->get_dev_ip()) << "to "
                                                    << KV(log_key::dev_ip, dev_ip) << "connection_name is " << connection_name;
                            if(obj->dev_connection_name.empty()){obj->dev_connection_name = connection_name;}
                            obj->set_dev_ip(dev_ip);
                        }
                    }
                    /* ip changed reconnect mqtt */
                }

                if (obj->wifi_signal != printer_signal ||
                    obj->connection_type() != connect_type ||
                    obj->bind_state != bind_state ||
                    obj->bind_sec_link != sec_link ||
                    obj->bind_ssdp_version != ssdp_version ||
                    obj->printer_type != _parse_printer_type(printer_type_str))
                {
                    if (obj->connection_type() != connect_type ||
                        obj->bind_state != bind_state ||
                        obj->bind_sec_link != sec_link ||
                        obj->bind_ssdp_version != ssdp_version ||
                        obj->printer_type != _parse_printer_type(printer_type_str))
                    {
                        BOOST_LOG_TRIVIAL(info) << "UpdateLocalMachineInfo " << KV(log_key::dev_id, dev_id) << KV(log_key::dev_ip, dev_ip)
                                                << "printer_name= " << KV(log_key::dev_name, dev_name) << "con_type= " << connect_type << ", signal= "
                                                << printer_signal << ", bind_state= " << bind_state;
                    }
                    else
                    {
                        BOOST_LOG_TRIVIAL(info) << "UpdateLocalMachineInfo_WIFI " << KV(log_key::dev_id, dev_id) << KV(log_key::dev_ip, dev_ip)
                                                << "printer_name= " << KV(log_key::dev_name, dev_name) << "con_type= " << connect_type << ", signal= "
                                                << printer_signal << ", bind_state= " << bind_state;
                    }

                    obj->wifi_signal         = printer_signal;
                    it->second->GetInfo()->SetConnectionType(connect_type);
                    obj->bind_state          = bind_state;
                    obj->bind_sec_link       = sec_link;
                    obj->bind_ssdp_version   = ssdp_version;
                    obj->printer_type        = _parse_printer_type(printer_type_str);
                }

                // U0 firmware
                if (obj->connection_type().empty() && obj->bind_state.empty())
                    obj->bind_state = "free";

                obj->m_is_online = true;
                obj->set_dev_name(dev_name);
                /* if (!obj->dev_ip.empty()) {
                Slic3r::GUI::wxGetApp().app_config->set_str("ip_address", obj->dev_id, obj->dev_ip);
                Slic3r::GUI::wxGetApp().app_config->save();
                }*/
            }
            else {
                /* insert a new machine */
                obj = new MachineObject(this, m_agent, dev_name, dev_id, dev_ip);
                obj->printer_type = _parse_printer_type(printer_type_str);
                obj->wifi_signal = printer_signal;
                obj->GetInfo()->SetConnectionType(connect_type);
                obj->bind_state     = bind_state;
                obj->bind_sec_link  = sec_link;
                obj->dev_connection_name = connection_name;
                obj->bind_ssdp_version = ssdp_version;
                obj->m_is_online = true;

                //load access code
                AppConfig* config = Slic3r::GUI::wxGetApp().app_config;
                if (config) {
                    obj->set_access_code(Slic3r::GUI::wxGetApp().app_config->get("access_code", dev_id), false);
                    obj->set_user_access_code(Slic3r::GUI::wxGetApp().app_config->get("user_access_code", dev_id), false);
                }
                localMachineList.insert(std::make_pair(dev_id, obj));

                /* if (!obj->dev_ip.empty()) {
                Slic3r::GUI::wxGetApp().app_config->set_str("ip_address", obj->dev_id, obj->dev_ip);
                Slic3r::GUI::wxGetApp().app_config->save();
                }*/
                BOOST_LOG_TRIVIAL(info) << "New Machine " << KV(log_key::dev_id, dev_id) << KV(log_key::dev_ip, dev_ip) << "printer_name = "
                                        << KV(log_key::dev_name, dev_name) << "con_type= " << connect_type << ", signal= " << printer_signal
                                        << ", bind_state= " << bind_state;
            }

            if (remove_local_machine) {
                remove_local_machine_for_cloud_mode(dev_id, "SSDP");
            } else if (obj && obj->is_cloud_mode_printer()) {
                obj->erase_user_access_code();
                obj->erase_user_access_dev_ip();
            }
        }
        catch (...) {
            BOOST_LOG_TRIVIAL(warning) << current_exception_message();
            ;
        }
    }

    void DeviceManager::remove_local_machine_for_cloud_mode(const std::string& dev_id, const char* source)
    {
        auto it = localMachineList.find(dev_id);
        if (it == localMachineList.end() || !it->second) {
            return;
        }

        MachineObject* local_machine = it->second;
        const bool     was_selected  = selected_machine == dev_id;
        BOOST_LOG_TRIVIAL(info) << "remove LAN machine after " << source << " " << KV(log_key::dev_id, dev_id);

        // NetworkAgent manages one local printer connection at a time.
        if (was_selected) {
            local_machine->disconnect();
        }

        local_machine->set_access_code("");
        local_machine->erase_user_access_code();
        local_machine->erase_user_access_dev_ip();
        if (local_selected_machine == dev_id) {
            local_selected_machine.clear();
        }
        localMachineList.erase(it);

        if (was_selected) {
            if (get_user_machine(dev_id)) {
                OnSelectedMachineChanged(dev_id, dev_id);
            } else {
                set_selected_machine("");
            }
        }
    }

    MachineObject* DeviceManager::insert_local_device(std::string dev_name, std::string dev_id,
        std::string dev_ip, std::string connection_type, std::string bind_state,
        std::string version, std::string access_code, std::string printer_type)
    {
        const std::string resolved_type = printer_type.empty() ? _parse_printer_type("C11") : _parse_printer_type(printer_type);
        const std::string type_by_sn    = DevPrinterConfigUtil::get_printer_type_by_dev_id(dev_id);
        if (!DevPrinterConfigUtil::is_printer_visible_in_this_build(resolved_type) ||
            (!type_by_sn.empty() && !DevPrinterConfigUtil::is_printer_visible_in_this_build(type_by_sn))) {
            BOOST_LOG_TRIVIAL(info) << "skip printer without fdm mode, type=" << resolved_type << ", sn_type=" << type_by_sn << " "
                                    << KV(log_key::dev_id, dev_id);
            return nullptr;
        }

        MachineObject* obj;
        obj = new MachineObject(this, m_agent, dev_name, dev_id, dev_ip);
        obj->printer_type = resolved_type;

        if (connection_type == "farm") {
            obj->GetInfo()->SetConnectionType("lan");
        } else {
            obj->GetInfo()->SetConnectionType(connection_type);
        }

        obj->bind_state          = connection_type == "farm" ? "free":bind_state;
        obj->bind_sec_link = "secure";
        obj->bind_ssdp_version = version;
        obj->m_is_online = true;
        obj->set_access_code(access_code, false);
        obj->set_user_access_code(access_code, false);


        auto it = localMachineList.find(dev_id);
        if (it != localMachineList.end()) {
            localMachineList[dev_id] = obj;
        } else {
            localMachineList.insert(std::make_pair(dev_id, obj));
        }

        return obj;
    }

    void DeviceManager::stop_restore_local_machines()
    {
        m_shutting_down.store(true, std::memory_order_release);
        try {
            if (m_restore_local_thread.joinable() && m_restore_local_thread.get_id() != std::this_thread::get_id()) {
                m_restore_local_thread.join();
            }
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(error) << "restore_local_machines thread join failed: " << ex.what();
        }
    }

    void DeviceManager::restore_local_machines_from_user_access_config()
    {
        if (m_shutting_down.load(std::memory_order_acquire) || GUI::wxGetApp().is_closing()) return;
        if (!m_agent || !GUI::wxGetApp().app_config) return;

        if (m_restore_local_running.load(std::memory_order_acquire)) return;
        if (m_restore_local_thread.joinable()) {
            m_restore_local_thread.join();
        }

        AppConfig* config = GUI::wxGetApp().app_config;
        if (!config->has_section("user_access_code") || !config->has_section("user_access_dev_ip")) return;

        struct LocalAccessInfo
        {
            std::string dev_id;
            std::string dev_ip;
            std::string access_code;
        };

        std::vector<LocalAccessInfo> local_access_infos;
        const auto slicer_uuid = config->get("slicer_uuid");
        const auto user_access_codes = config->get_section("user_access_code");
        for (const auto& user_access_code : user_access_codes) {
            const auto& dev_id = user_access_code.first;
            const auto& access_code = user_access_code.second;
            if (dev_id.empty() || access_code.empty() || get_local_machine(dev_id)) continue;

            const auto encoded_dev_ip = config->get("user_access_dev_ip", dev_id);
            if (encoded_dev_ip.empty()) continue;

            const auto dev_ip = BBLCrossTalk::Decode_DevIp(encoded_dev_ip, slicer_uuid);
            if (dev_ip.empty()) {
                BOOST_LOG_TRIVIAL(error) << "Decode_DevIp failed " << KV(log_key::dev_id, dev_id);
                continue;
            }

            local_access_infos.push_back({ dev_id, dev_ip, access_code });
        }

        if (local_access_infos.empty()) return;

        NetworkAgent* agent = m_agent;
        m_restore_local_running.store(true, std::memory_order_release);
        try {
            m_restore_local_thread = std::thread([this, agent, local_access_infos = std::move(local_access_infos)]() {
                struct RunningGuard
                {
                    std::atomic<bool>& flag;
                    ~RunningGuard() { flag.store(false, std::memory_order_release); }
                } guard{ m_restore_local_running };

                for (const auto& local_access_info : local_access_infos) {
                    if (m_shutting_down.load(std::memory_order_acquire) || GUI::wxGetApp().is_closing()) return;

                    // bind_detect is a hint, not a gate. It used to skip the device whenever the probe
                    // was not conclusive, so a sleeping printer or a transient network hiccup was
                    // enough to make a remembered LAN printer disappear from the list. Keep its data
                    // when it answers, otherwise log and connect with the persisted local info.
                    detectResult detectData;
                    const int    result        = agent->bind_detect(local_access_info.dev_ip, "secure", detectData);
                    if (m_shutting_down.load(std::memory_order_acquire) || GUI::wxGetApp().is_closing()) return;

                    const char*  reject_reason = nullptr;
                    if (result < 0) {
                        reject_reason = "bind_detect failed";
                    } else {
                        if (detectData.dev_id.empty()) {
                            detectData.dev_id = local_access_info.dev_id;
                        }
                        if (detectData.dev_name.empty()) {
                            detectData.dev_name = local_access_info.dev_id;
                        }

                        if (detectData.dev_id != local_access_info.dev_id) {
                            reject_reason = "detected dev_id mismatch";
                        } else if (detectData.connect_type != "farm") {
                            if (detectData.bind_state == "occupied") {
                                reject_reason = "the device is already occupied";
                            } else if (detectData.connect_type == "cloud") {
                                reject_reason = "the device is cloud";
                            }
                        }
                    }

                    if (reject_reason) {
                        BOOST_LOG_TRIVIAL(warning) << reject_reason << ", code=" << result << ", falling back to the persisted local info "
                                                   << KV(log_key::dev_id, local_access_info.dev_id) << "detected "
                                                   << KV(log_key::dev_id, detectData.dev_id);

                        detectData              = detectResult();
                        detectData.dev_id       = local_access_info.dev_id;
                        detectData.dev_name     = local_access_info.dev_id;
                        detectData.connect_type = "lan";
                        detectData.bind_state   = "free";
                        detectData.model_id     = DevPrinterConfigUtil::get_model_id_by_dev_id(local_access_info.dev_id);
                    }

                    if (m_shutting_down.load(std::memory_order_acquire) || GUI::wxGetApp().is_closing()) return;

                    GUI::wxGetApp().CallAfter([detectData, local_access_info]() {
                        if (GUI::wxGetApp().is_closing()) return;
                        if (DeviceManager* dev = GUI::wxGetApp().getDeviceManager()) {
                            if (dev->get_local_machine(local_access_info.dev_id)) return;

                            auto obj = dev->insert_local_device(detectData.dev_name, detectData.dev_id, local_access_info.dev_ip,
                                                                detectData.connect_type, detectData.bind_state, detectData.version,
                                                                local_access_info.access_code, detectData.model_id);
                            if (obj) {
                                obj->set_user_access_code(local_access_info.access_code);
                            }
                        }
                    });
                }
            });
        } catch (const std::exception& ex) {
            m_restore_local_running.store(false, std::memory_order_release);
            BOOST_LOG_TRIVIAL(error) << "restore_local_machines thread start failed: " << ex.what();
        }
    }

    int DeviceManager::query_bind_status(std::string& msg)
    {
        if (!m_agent)
        {
            msg = "";
            return -1;
        }

        BOOST_LOG_TRIVIAL(trace);
        std::map<std::string, MachineObject*>::iterator it;
        std::vector<std::string> query_list;
        for (it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            query_list.push_back(it->first);
        }

        unsigned int http_code;
        std::string http_body;
        int result = m_agent->query_bind_status(query_list, &http_code, &http_body);

        if (result < 0)
        {
            msg = (boost::format("code=%1%,body=%2") % http_code % http_body).str();
        }
        else
        {
            msg = "";
            try
            {
                json j = json::parse(http_body);
                if (j.contains("bind_list"))
                {

                    for (auto& item : j["bind_list"])
                    {
                        auto it = localMachineList.find(item["dev_id"].get<std::string>());
                        if (it != localMachineList.end())
                        {
                            if (!item["user_id"].is_null())
                                it->second->bind_user_id = item["user_id"].get<std::string>();
                            if (!item["user_name"].is_null())
                                it->second->bind_user_name = item["user_name"].get<std::string>();
                            else
                                it->second->bind_user_name = "Free";
                        }
                    }
                }
            }
            catch (...)
            {
                BOOST_LOG_TRIVIAL(warning) << current_exception_message();
                ;
            }
        }
        return result;
    }

    MachineObject* DeviceManager::get_user_machine(std::string dev_id)
    {
        if (!m_agent || !m_agent->is_user_login())
        {
            return nullptr;
        }

        std::map<std::string, MachineObject*>::iterator it = userMachineList.find(dev_id);
        if (it == userMachineList.end()) return nullptr;
        return it->second;
    }

    MachineObject* DeviceManager::get_my_machine(std::string dev_id)
    {
        auto list = get_my_machine_list();
        auto it = list.find(dev_id);
        if (it != list.end())
        {
            return it->second;
        }
        return nullptr;
    }

    void DeviceManager::clean_user_info()
    {
        BOOST_LOG_TRIVIAL(trace);
        // reset selected_machine
        selected_machine = "";
        local_selected_machine = "";

        OnSelectedMachineChanged(selected_machine, "");

        // clean user list
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second)
            {
                it->second->set_access_code("");
                delete it->second;
                it->second = nullptr;
            }
        }
        userMachineList.clear();
    }

    bool DeviceManager::set_selected_machine(std::string dev_id)
    {
        BOOST_LOG_TRIVIAL(info) << "set_selected_machine= " << KV(log_key::dev_id, dev_id) << "cur_selected= "
                                << KV(log_key::dev_id, selected_machine);
        auto my_machine_list = get_my_machine_list();
        auto it = my_machine_list.find(dev_id);

        // Check the dev_id is in my_machine_list
        if (!dev_id.empty() && it == my_machine_list.end()) {
            BOOST_LOG_TRIVIAL(error) << KV(log_key::dev_id, dev_id) << "not in my_machine_list";

            static std::unordered_set<std::string> s_unknown_devs;
            if (s_unknown_devs.find(dev_id) == s_unknown_devs.end()) {
                s_unknown_devs.insert(dev_id);
                BOOST_LOG_TRIVIAL(error) << boost::stacktrace::stacktrace();
            };

            return false;
        };

        // disconnect last if dev_id difference from previous one
        auto last_selected = my_machine_list.find(selected_machine);
        if (last_selected != my_machine_list.end() && selected_machine != dev_id)
        {
            if (last_selected->second->connection_type() == "lan")
            {
                m_agent->disconnect_printer();
            }
            else if (last_selected->second->connection_type() == "cloud") {
                m_agent->set_user_selected_machine("");
            }
        }

        // connect curr
        if (it != my_machine_list.end())
        {
            if (selected_machine == dev_id)
            {
                // same dev_id, cloud => reset update time
                if (it->second->connection_type() != "lan")
                {
                    BOOST_LOG_TRIVIAL(info) << "same cloud machine " << KV(log_key::dev_id, dev_id) << "just reset update time";

                    // only reset update time
                    it->second->reset_update_time();

                    // check subscribe state
                    Slic3r::GUI::wxGetApp().on_start_subscribe_again(dev_id);

                    return true;
                }
                // same dev_id, lan => disconnect and reconnect
                else
                {
                    BOOST_LOG_TRIVIAL(info) << "same lan machine " << KV(log_key::dev_id, dev_id) << "disconnect and reconnect";

                    // lan mode printer reconnect printer
                    if (m_agent)
                    {
                        m_agent->disconnect_printer();
                        it->second->reset();

#if !BBL_RELEASE_TO_PUBLIC
                        it->second->connect(Slic3r::GUI::wxGetApp().app_config->get("enable_ssl_for_mqtt") == "true" ? true : false);
#else
                        it->second->connect(it->second->local_use_ssl_for_mqtt);
#endif
                    }
                }
            }
            else
            {
                if (m_agent)
                {
                    if (it->second->connection_type() != "lan" || it->second->connection_type().empty())
                    {
                        BOOST_LOG_TRIVIAL(info) << "select new cloud machine " << KV(log_key::dev_id, dev_id);
                        m_agent->set_user_selected_machine(dev_id);
                        it->second->reset();
                    }
                    else
                    {
                        BOOST_LOG_TRIVIAL(info) << "select new lan machine " << KV(log_key::dev_id, dev_id);
                        it->second->reset();
#if !BBL_RELEASE_TO_PUBLIC
                        it->second->connect(Slic3r::GUI::wxGetApp().app_config->get("enable_ssl_for_mqtt") == "true" ? true : false);
#else
                        it->second->connect(it->second->local_use_ssl_for_mqtt);
#endif
                    }
                }
            }
            for (auto& data : it->second->m_nozzle_filament_data)
            {
                data.second.checked_filament.clear();
            }
        }

        if (selected_machine != dev_id) {
            OnSelectedMachineChanged(selected_machine, dev_id);
        }

        selected_machine = dev_id;
        record_user_last_machine(selected_machine);
        return true;
    }

    MachineObject* DeviceManager::get_selected_machine()
    {
        if (selected_machine.empty()) return nullptr;

        MachineObject* obj = get_user_machine(selected_machine);
        if (obj)
            return obj;

        // return local machine has access code
        auto it = localMachineList.find(selected_machine);
        if (it != localMachineList.end())
        {
            if (it->second->has_access_right())
                return it->second;
        }
        return nullptr;
    }

    void DeviceManager::add_user_subscribe()
    {
        /* user machine */
        std::vector<std::string> dev_list;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            dev_list.push_back(it->first);
            BOOST_LOG_TRIVIAL(trace) << KV(log_key::dev_id, it->first);
        }
        m_agent->add_subscribe(dev_list);
    }


    void DeviceManager::del_user_subscribe()
    {
        /* user machine */
        std::vector<std::string> dev_list;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            dev_list.push_back(it->first);
            BOOST_LOG_TRIVIAL(trace) << KV(log_key::dev_id, it->first);
        }
        m_agent->del_subscribe(dev_list);
    }

    void DeviceManager::subscribe_device_list(std::vector<std::string> dev_list)
    {
        std::vector<std::string> unsub_list;
        subscribe_list_cache.clear();
        for (auto& it : subscribe_list_cache)
        {
            if (it != selected_machine)
            {
                unsub_list.push_back(it);
                BOOST_LOG_TRIVIAL(trace) << "unsub " << KV(log_key::dev_id, it);
            }
        }
        BOOST_LOG_TRIVIAL(trace) << "unsub_list size = " << unsub_list.size();

        if (!selected_machine.empty())
        {
            subscribe_list_cache.push_back(selected_machine);
        }
        for (auto& it : dev_list)
        {
            subscribe_list_cache.push_back(it);
            BOOST_LOG_TRIVIAL(trace) << "sub " << KV(log_key::dev_id, it);
        }
        BOOST_LOG_TRIVIAL(trace) << "sub_list size = " << subscribe_list_cache.size();
        if (!unsub_list.empty())
            m_agent->del_subscribe(unsub_list);
        if (!dev_list.empty())
            m_agent->add_subscribe(subscribe_list_cache);
    }

    std::map<std::string, MachineObject*> DeviceManager::get_my_machine_list()
    {
        std::map<std::string, MachineObject*> result;

        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second && !it->second->is_lan_mode_printer())
            {
                result.insert(std::make_pair(it->first, it->second));
            }
        }

        for (auto it = localMachineList.begin(); it != localMachineList.end(); it++)
        {
            if (it->second && it->second->has_access_right() && it->second->is_avaliable() && it->second->is_lan_mode_printer())
            {
                // remove redundant in userMachineList
                if (result.find(it->first) == result.end())
                {
                    result.emplace(std::make_pair(it->first, it->second));
                }
            }
        }
        return result;
    }

    std::map<std::string, MachineObject*> DeviceManager::get_my_cloud_machine_list()
    {
        std::map<std::string, MachineObject*> result;
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second && !it->second->is_lan_mode_printer()) { result.emplace(*it); }
        }
        return result;
    }

    std::string DeviceManager::get_first_online_user_machine() const
    {
        for (auto it = userMachineList.begin(); it != userMachineList.end(); it++)
        {
            if (it->second && it->second->is_online())
            {
                return it->second->get_dev_id();
            }
        }
        return "";
    }

    void DeviceManager::modify_device_name(std::string dev_id, std::string dev_name)
    {
        BOOST_LOG_TRIVIAL(trace);
        if (m_agent)
        {
            int result = m_agent->modify_printer_name(dev_id, dev_name);
            if (result == 0)
            {
                update_user_machine_list_info();
            }
        }
    }

    bool DeviceManager::parse_user_print_info(std::string body)
    {
        if (device_subseries.size() <= 0) {
            device_subseries = DevPrinterConfigUtil::get_all_subseries();
            if (device_subseries.size() <= 0) {
                device_subseries.insert(std::pair<std::string, std::vector<std::string>>("", std::vector<std::string>()));
            }
        }

        BOOST_LOG_TRIVIAL(trace);
        std::lock_guard<std::mutex> lock(listMutex);
        std::set<std::string> new_list;
        try
        {
            json j = json::parse(body);

#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(info) << j;
#endif

            if (j.contains("devices") && !j["devices"].is_null())
            {
                for (auto& elem : j["devices"])
                {
                    MachineObject* obj = nullptr;
                    std::string dev_id;
                    if (!elem["dev_id"].is_null())
                    {
                        dev_id = elem["dev_id"].get<std::string>();
                    }

                    std::string resolved_type;
                    if (elem.contains("dev_model_name") && !elem["dev_model_name"].is_null()) {
                        auto printer_type = elem["dev_model_name"].get<std::string>();
                        for (const std::pair<std::string, std::vector<std::string>> &pair : device_subseries) {
                            auto it = std::find(pair.second.begin(), pair.second.end(), printer_type);
                            if (it != pair.second.end())
                            {
                                resolved_type = Slic3r::_parse_printer_type(pair.first);
                                break;
                            }
                            else
                            {
                                resolved_type = Slic3r::_parse_printer_type(printer_type);
                            }
                        }
                    }
                    if (resolved_type.empty())
                        resolved_type = DevPrinterConfigUtil::get_printer_type_by_dev_id(dev_id);
                    if (!DevPrinterConfigUtil::is_printer_visible_in_this_build(resolved_type)) {
                        BOOST_LOG_TRIVIAL(info) << "skip printer without fdm mode, type=" << resolved_type << " " << KV(log_key::dev_id, dev_id);
                        continue;
                    }

                    if (!dev_id.empty())
                        new_list.insert(dev_id);

                    std::map<std::string, MachineObject*>::iterator iter = userMachineList.find(dev_id);
                    if (iter != userMachineList.end())
                    {
                        /* update field */
                        obj = iter->second;
                        obj->GetInfo()->SetDevId(dev_id);
                    }
                    else
                    {
                        obj = new MachineObject(this, m_agent, "", dev_id, "");
                        if (m_agent)
                        {
                            obj->set_bind_status(m_agent->get_user_name());
                        }

                        if (obj->get_dev_ip().empty())
                        {
                            obj->get_dev_ip() = Slic3r::GUI::wxGetApp().app_config->get("ip_address", dev_id);
                        }
                        userMachineList.insert(std::make_pair(dev_id, obj));
                    }

                    if (!obj) continue;

                    if (!elem["dev_id"].is_null())
                        obj->GetInfo()->SetDevId(elem["dev_id"].get<std::string>());
                    if (!elem["dev_name"].is_null())
                        obj->set_dev_name(elem["dev_name"].get<std::string>());
                    if (!elem["dev_online"].is_null())
                        obj->m_is_online = elem["dev_online"].get<bool>();
                    if (!resolved_type.empty())
                        obj->printer_type = resolved_type;
                    if (!elem["task_status"].is_null())
                        obj->iot_print_status = elem["task_status"].get<std::string>();
                    if (elem.contains("dev_access_code") && !elem["dev_access_code"].is_null())
                    {
                        std::string acc_code = elem["dev_access_code"].get<std::string>();
                        acc_code.erase(std::remove(acc_code.begin(), acc_code.end(), '\n'), acc_code.end());
                        obj->set_access_code(acc_code);
                    }
                }

                //remove MachineObject from userMachineList
                std::map<std::string, MachineObject*>::iterator iterat;
                for (iterat = userMachineList.begin(); iterat != userMachineList.end(); )
                {
                    if (new_list.find(iterat->first) == new_list.end())
                    {
                        iterat = userMachineList.erase(iterat);
                    }
                    else
                    {
                        iterat++;
                    }
                }
            }
        }
        catch (std::exception& e)
        {
            BOOST_LOG_TRIVIAL(error) << "exception=" << e.what();
            return false;
        }

        return true;
    }

    void DeviceManager::update_user_machine_list_info(std::function<void(bool)> on_completed)
    {
        if (!m_agent || !m_agent->is_user_login()) {
            if (on_completed) {
                Slic3r::GUI::wxGetApp().CallAfter([on_completed]() { on_completed(false); });
            }
            return;
        }

        BOOST_LOG_TRIVIAL(debug);
        unsigned int http_code;
        std::string body;
        int result = m_agent->get_user_print_info(&http_code, &body);
        if (result == 0) {
            Slic3r::GUI::wxGetApp().CallAfter([this, body, on_completed]() {
                const bool parsed = parse_user_print_info(body);
                if (on_completed) {
                    on_completed(parsed);
                }
            });
        } else if (on_completed) {
            Slic3r::GUI::wxGetApp().CallAfter([on_completed]() { on_completed(false); });
        }
    }

    void DeviceManager::record_user_last_machine(const std::string& dev_id)
    {
        if (GUI::wxGetApp().app_config) {
            GUI::wxGetApp().app_config->set("user_last_selected_machine", dev_id);
        }
    }

    std::string DeviceManager::get_user_last_machine() const
    {
        if (GUI::wxGetApp().app_config) {
            const auto& user_last_machine = GUI::wxGetApp().app_config->get("user_last_selected_machine");
            if (!user_last_machine.empty()) {
                return  user_last_machine;
            } else {
                return m_agent->get_user_selected_machine();
            }
        }

        return "";
    }

    void DeviceManager::load_last_machine()
    {
        const auto my_machine_list = get_my_machine_list();
        if (my_machine_list.empty()) return;

        const auto& last_monitor_machine = get_user_last_machine();
        if (my_machine_list.find(last_monitor_machine) != my_machine_list.end()) {
            set_selected_machine(last_monitor_machine);
        } else {
            set_selected_machine(my_machine_list.begin()->second->get_dev_id());
        }
    }

    void DeviceManager::OnMachineBindStateChanged(MachineObject* obj, const std::string& new_state)
    {
        if (!obj) { return; }
        if (obj->get_dev_id() == selected_machine)
        {
            if (new_state == "free") { OnSelectedMachineLost(); }
        }
    }

    void DeviceManager::OnSelectedMachineLost()
    {
        GUI::wxGetApp().sidebar().update_sync_status(nullptr);
        GUI::wxGetApp().sidebar().load_ams_list(nullptr);
    }

    void DeviceManager::OnSelectedMachineChanged(const std::string& /*pre_dev_id*/,
                                                 const std::string& /*new_dev_id*/)
    {
        if (MachineObject* obj_ = get_selected_machine()) {
            GUI::wxGetApp().sidebar().reset_fila_switch();
            GUI::wxGetApp().sidebar().update_sync_status(obj_);
            GUI::wxGetApp().sidebar().load_ams_list(obj_);
        };

        // F4.7: keep the filament-manager web page in sync with the
        // Studio-wide machine selection. Safe to call during early startup /
        // shutdown: the target pointers may be null and we check every hop.
        if (GUI::MainFrame* mf = GUI::wxGetApp().mainframe) {
            if (GUI::DeviceWebPage* web = mf->web_device()) {
                web->NotifyFilamentMachineChanged();
            }
        }
    }

    void DeviceManager::reload_printer_settings()
    {
        for (auto obj : this->userMachineList) { obj.second->reload_printer_settings(); };
    }

    DeviceManagerRefresher::DeviceManagerRefresher(DeviceManager* manger) : wxObject()
    {
        m_manager = manger;
        m_timer = new wxTimer();
        m_timer->Bind(wxEVT_TIMER, &DeviceManagerRefresher::on_timer, this);
    }

    DeviceManagerRefresher::~DeviceManagerRefresher()
    {
        m_timer->Stop();
        delete m_timer;
    }

    void DeviceManagerRefresher::on_timer(wxTimerEvent& event)
    {
        if (!m_manager) { return; }

        NetworkAgent* agent = m_manager->get_agent();
        if (!agent) { return; }

        // reset to active
        Slic3r::GUI::wxGetApp().reset_to_active();

        MachineObject* obj = m_manager->get_selected_machine();
        if (!obj) { return; }

        // check valid machine
        if (obj && m_manager->get_my_machine(obj->get_dev_id()) == nullptr)
        {
            m_manager->set_selected_machine("");
            return;
        }

        // do some refresh
        if (Slic3r::GUI::wxGetApp().is_user_login())
        {
            m_manager->check_pushing();
            try
            {
                agent->refresh_connection();
            }
            catch (...)
            {
                BOOST_LOG_TRIVIAL(warning) << current_exception_message();
                ;
            }
        }

        // certificate
        agent->install_device_cert(obj->get_dev_id(), obj->is_lan_mode_printer());

        // Temporary startup helper: force switch to Device tab after window is shown.
        static bool startup_device_tab_forced = false;
        if (startup_device_tab_forced) {
            Slic3r::GUI::wxGetApp().mainframe->jump_to_monitor();
        }
    }
}