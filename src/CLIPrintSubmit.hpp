#pragma once

#include "CLIPrint.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace Slic3r::CLIPrint {
template<class Agent> std::string printer_list(Agent &agent)
{
    unsigned int status = 0;
    std::string response;
    const int rc = agent.get_user_print_info(&status, &response);
    if (rc == BAMBU_NETWORK_SIGNED_ERROR)
        throw std::runtime_error("The network plugin rejected this build's signature.");
    if (status == 401)
        throw std::runtime_error("Cloud authentication failed (HTTP 401). Check the Studio sign-in.");
    if (rc != 0 || status != 200)
        throw std::runtime_error("Could not verify cloud printer status (HTTP " + std::to_string(status) + ").");
    return response;
}

// The main thread receives printer reports while the network worker waits.
struct PrinterAck {
    std::mutex mutex;
    std::condition_variable changed;
    std::string device;
    std::string job;
    bool printing = false;
    bool stopped = false;

    void observe(const std::string &id, const std::string &job_id, bool active) {
        if (id != device) return;
        std::lock_guard<std::mutex> lock(mutex);
        job = job_id;
        printing = active;
        changed.notify_all();
    }
    void stop() {
        std::lock_guard<std::mutex> lock(mutex);
        stopped = true;
        changed.notify_all();
    }
    bool wait(const std::string &info, std::chrono::milliseconds timeout = std::chrono::seconds(25)) {
        const auto data = nlohmann::json::parse(info, nullptr, false);
        std::string expected;
        if (data.contains("job_id")) {
            const auto &id = data.at("job_id");
            if (id.is_string()) expected = id.get<std::string>();
            else if (id.is_number_integer()) expected = id.dump();
        }
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, timeout, [&] {
            return stopped || (!expected.empty() ? job == expected : printing);
        }) && !stopped;
    }
};

inline const char *print_error(int code)
{
    switch (code) {
    case BAMBU_NETWORK_SIGNED_ERROR: return "Studio signature rejected";
    case 401: return "Cloud authentication failed";
    case 403: return "Cloud access denied";
    case BAMBU_NETWORK_ERR_PRINT_SP_REQUEST_PROJECT_ID_FAILED: return "Project ID request failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_CHECK_MD5_FAILED: return "Archive checksum failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_CONFIG_TO_OSS_FAILED: return "Configuration upload failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_PUT_NOTIFICATION_FAILED: return "Notification request failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_TIMEOUT: return "Notification timed out";
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_FAILED: return "Notification lookup failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_NOT_EXIST: return "Plate file missing";
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_USER_UPLOAD_FAILED: return "Upload information request failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_OVER_SIZE: return "Plate file too large";
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_TO_OSS_FAILED: return "Plate upload failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_PATCH_PROJECT_FAILED: return "Project update failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_POST_TASK_FAILED: return "Cloud task submission failed";
    case BAMBU_NETWORK_ERR_PRINT_SP_WAIT_PRINTER_FAILED: return "Printer acknowledgment failed";
    case BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY: return "Plugin encryption status unavailable";
    default: return "Submission unconfirmed";
    }
}

template<class Agent> void send_selected(Agent &agent, BBL::PrintParams &job,
                                         std::shared_ptr<PrinterAck> ack = {})
{
    if (job.dev_id.empty()) throw std::runtime_error("No selected printer.");
    struct Result {
        std::mutex mutex;
        int stage = -1;
        int error_stage = -1;
        int error = 0;
        bool finished = false;
        bool timed_out = false;
    };
    auto result = std::make_shared<Result>();
    auto update = [result](int stage, int code, const std::string &) {
        std::lock_guard<std::mutex> lock(result->mutex);
        result->stage = stage;
        if (stage == BBL::PrintingStageFinished) result->finished = true;
        if (code < 0 || code > 100 || stage == BBL::PrintingStageERROR) {
            result->error_stage = stage;
            result->error = code;
        }
    };
    auto wait = [ack, result](int, const std::string &info) {
        if (!ack || ack->wait(info)) return true;
        std::lock_guard<std::mutex> lock(result->mutex);
        result->timed_out = true;
        return false;
    };
    const int rc = agent.start_print(job, update, [] { return false; }, wait);
    std::lock_guard<std::mutex> lock(result->mutex);
    if (rc == 0 && result->error_stage < 0 && result->finished && !result->timed_out) return;

    std::string reason = print_error(rc);
    if (result->error_stage >= 0 && result->error != rc)
        reason += std::string("; ") + print_error(result->error);
    if (result->timed_out) reason += "; no matching printer acknowledgment";
    if (!result->finished && !rc && result->error_stage < 0) reason += "; no completion callback";
    // Never expose the raw callback body: it may include account or upload details.
    throw std::runtime_error(reason + " (return=" + std::to_string(rc) +
        ", last_stage=" + std::to_string(result->stage) + ", error_stage=" +
        std::to_string(result->error_stage) + ", callback_code=" + std::to_string(result->error) +
        "). Check the printer before retrying.");
}

template<class Agent> void send_once(Agent &agent, BBL::PrintParams &job)
{
    job.dev_id = select_device(printer_list(agent), job.dev_name);
    send_selected(agent, job);
}
} // namespace Slic3r::CLIPrint
