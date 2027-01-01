#include "CLIPrintSubmit.hpp"
#include "nlohmann/json.hpp"
#include <stdexcept>
#include <iostream>

using namespace Slic3r::CLIPrint;
using nlohmann::json;

void check(bool ok)
{
    if (!ok) throw std::runtime_error("CLI print test failed");
}

template <class F> void rejects(F fn)
{
    try { fn(); } catch (const std::exception &) { return; }
    throw std::runtime_error("Unexpected success");
}

struct FakeAgent {
    std::string devices;
    int calls = 0;
    int result = 0;
    bool finished = true;
    int error = 0;
    bool wait_for_job = false;
    unsigned int http_status = 200;

    int get_user_print_info(unsigned int *code, std::string *response) {
        *code = http_status;
        *response = devices;
        return 0;
    }

    int start_print(BBL::PrintParams job, BBL::OnUpdateStatusFn update, BBL::WasCancelledFn, BBL::OnWaitFn wait) {
        ++calls;
        check(job.dev_id == "example" && job.plate_index == 1);
        if (error) update(BBL::PrintingStageERROR, error, "private callback body");
        if (wait_for_job) check(wait(0, R"({"job_id":42})"));
        if (finished) update(BBL::PrintingStageFinished, 0, "");
        return result;
    }
};

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    Request request{argv[1], "Test X2D", "A3"};
    int calls = 0;
    auto mock = [&](BBL::PrintParams &p) {
        ++calls;
        check(p.plate_index == 1 && p.task_use_ams && p.task_bed_leveling);
        check(p.ams_mapping == "[2]" && p.task_bed_type == "textured_plate");
        check(json::parse(p.ams_mapping2).at(0).at("slot_id") == 2);
        check(json::parse(p.ams_mapping_info).at(0).at("nozzleId") == 1);
        check(p.connection_type == "cloud");
    };
    std::cout << run(request, mock) << std::endl;
    check(calls == 0);
    request.confirm = true;
    Request wrong_color = request;
    wrong_color.loaded_rgba = "invalid";
    rejects([&] { run(wrong_color, mock); });
    Request empty_spool = request;
    empty_spool.remaining_grams = 0;
    rejects([&] { run(empty_spool, mock); });
    check(calls == 0);
    run(request, mock);
    check(calls == 1);
    for (int i = 2; i < argc; ++i) {
        Request invalid{argv[i], request.printer, request.slot, true};
        rejects([&] { run(invalid, mock); });
    }
    request.slot = "A0";
    rejects([&] { run(request, mock); });
    check(calls == 1);
    json device = {{"dev_id","example"},{"dev_name",request.printer},{"dev_model_name","N6"},
                   {"dev_online",true},{"task_status","IDLE"}};
    json account = {{"devices", json::array({device})}};
    auto select = [&] { return select_device(account.dump(), request.printer); };
    check(select() == "example");
    account["devices"].push_back(device);
    rejects(select);
    account["devices"] = json::array({device});
    auto &printer = account["devices"][0];
    printer["task_status"] = "RUNNING";
    rejects(select);
    printer = device;
    printer["dev_online"] = false;
    rejects(select);
    printer = device;
    printer["dev_model_name"] = "A1";
    rejects(select);
    FakeAgent agent;
    auto send = [&](BBL::PrintParams &job) { send_once(agent, job); };
    request.slot = "A3";
    agent.devices = account.dump();
    rejects([&] { run(request, send); });
    check(agent.calls == 0);
    printer = device;
    agent.devices = account.dump();
    agent.http_status = 401;
    rejects([&] { run(request, send); });
    check(agent.calls == 0);
    agent.http_status = 200;
    check(printer_list(agent) == agent.devices);
    check(agent.calls == 0);
    run(request, send);
    check(agent.calls == 1);
    agent.finished = false;
    rejects([&] { run(request, send); });
    check(agent.calls == 2);
    agent.result = -1;
    rejects([&] { run(request, send); });
    check(agent.calls == 3);
    auto expect_error = [&](int result, int error, const std::string &expected) {
        agent.result = result;
        agent.error = error;
        const int calls_before = agent.calls;
        try { run(request, send); }
        catch (const std::runtime_error &e) {
            const std::string msg = e.what();
            check(msg.find(expected) != std::string::npos);
            check(msg.find("private callback body") == std::string::npos);
            check(agent.calls == calls_before + 1);
            return;
        }
        throw std::runtime_error("Expected a submission failure");
    };
    expect_error(0, 0, "no completion callback");
    expect_error(-26, 0, "signature rejected");
    expect_error(-3120, 401, "callback_code=401");
    expect_error(-3130, 0, "acknowledgment failed");
    agent.finished = true;
    expect_error(0, 403, "Cloud access denied");
    auto ack = std::make_shared<PrinterAck>();
    ack->device = "example";
    ack->observe("other", "42", true);
    check(!ack->wait(R"({"job_id":42})", std::chrono::milliseconds(1)));
    ack->observe("example", "41", true);
    check(!ack->wait(R"({"job_id":42})", std::chrono::milliseconds(1)));
    ack->observe("example", "42", true);
    agent.error = agent.result = 0;
    agent.wait_for_job = true;
    run(request, [&](BBL::PrintParams &job) {
        job.dev_id = "example";
        send_selected(agent, job, ack);
    });
    std::cout << "Offline checks passed. No printer connection." << std::endl;
}
