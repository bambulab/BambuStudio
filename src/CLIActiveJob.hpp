#pragma once

#ifdef _WIN32
#include "CLITemperatures.hpp"
#include "CLIPrint.hpp"
#include <cstring>
#include <filesystem>
#include <sstream>
#include <future>

namespace Slic3r::CLIPrint {

// The host chooses the file, printer and slot. Never open a path supplied by IPC.
struct PlateCheck {
    LONG state; // 0 initializing, 1 requested, 2 claimed, 3 finished, 4 cancelled
    DWORD caller;
    ULONGLONG deadline;
    DWORD volume;
    DWORD file_high;
    DWORD file_low;
    char printer[128];
    char slot[3];
    bool confirm;
    bool success;
    char response[768];
};

inline std::wstring plate_channel(DWORD pid)
{
    return L"Local\\BambuStudio.PlateCheck.v1." + std::to_wstring(pid);
}

struct PlateView {
    PlateCheck *data;
    explicit PlateView(HANDLE mapping)
        : data(static_cast<PlateCheck *>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(PlateCheck)))) {}
    ~PlateView() { if (data) UnmapViewOfFile(data); }
    PlateView(const PlateView &) = delete;
    PlateView &operator=(const PlateView &) = delete;
};

struct LockedPlate {
    Temperatures::Handle handle;
    BY_HANDLE_FILE_INFORMATION info{};
    explicit LockedPlate(const std::string &file)
        : handle(CreateFileW(std::filesystem::u8path(file).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr), CloseHandle)
    {
        if (handle.get() == INVALID_HANDLE_VALUE) {
            handle.release();
            throw std::runtime_error("Cannot open plate for reading.");
        }
        if (!GetFileInformationByHandle(handle.get(), &info) || GetFileType(handle.get()) != FILE_TYPE_DISK)
            throw std::runtime_error("Could not identify the plate file.");
    }
};

inline std::string request_plate(DWORD pid, const Request &request)
{
    using Temperatures::Handle;
    if (!pid || request.printer.empty() || request.printer.size() >= sizeof(PlateCheck::printer) ||
        request.slot.size() != 2 || request.slot[0] != 'A' || request.slot[1] < '1' || request.slot[1] > '4')
        throw std::runtime_error("Expected a Studio PID, printer name and AMS slot A1 through A4.");
    LockedPlate plate(request.file);
    const auto status = Temperatures::Channel(pid, false).read(pid);
    if (!status.target) throw std::runtime_error("The running Studio has no selected X2D.");
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(PlateCheck),
                                      plate_channel(pid).c_str()), CloseHandle);
    if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS)
        throw std::runtime_error("A plate request is already pending.");
    PlateView view(mapping.get());
    if (!view.data) throw std::runtime_error("Cannot create the plate request.");
    auto &q = *view.data;
    q.caller = GetCurrentProcessId();
    q.volume = plate.info.dwVolumeSerialNumber;
    q.file_high = plate.info.nFileIndexHigh;
    q.file_low = plate.info.nFileIndexLow;
    strcpy_s(q.printer, request.printer.c_str());
    strcpy_s(q.slot, request.slot.c_str());
    q.confirm = request.confirm;
    q.deadline = GetTickCount64() + 12000;
    InterlockedExchange(&q.state, 1);
    const auto timeout = q.deadline + (request.confirm ? 180000 : 10000);
    while (InterlockedCompareExchange(&q.state, 0, 0) != 3) {
        if (GetTickCount64() > q.deadline && InterlockedCompareExchange(&q.state, 4, 1) == 1)
            throw std::runtime_error("Studio did not receive the request before it expired.");
        if (GetTickCount64() > timeout)
            throw std::runtime_error("Studio did not return a result. Check the printer before retrying.");
        Sleep(60);
    }
    q.response[sizeof(q.response)-1] = 0;
    if (!q.success) throw std::runtime_error(q.response);
    return q.response;
}

using PendingSend = std::function<void()>;

template<class Check> void handle_plate_request(Check check, std::future<void> &worker)
{
    using Temperatures::Handle;
    Handle mapping(OpenFileMappingW(FILE_MAP_WRITE, FALSE, plate_channel(GetCurrentProcessId()).c_str()), CloseHandle);
    if (!mapping) return;
    auto view = std::make_shared<PlateView>(mapping.get());
    if (!view->data || InterlockedCompareExchange(&view->data->state, 2, 1) != 1) return;
    const auto copy = *view->data;
    auto reply = [view](bool ok, const std::string &message) {
        auto &q = *view->data;
        q.success = ok;
        strncpy_s(q.response, message.c_str(), _TRUNCATE);
        InterlockedExchange(&q.state, 3);
    };
    try {
        if (GetTickCount64() > copy.deadline || !memchr(copy.printer, 0, sizeof(copy.printer)) || copy.slot[2])
            throw std::runtime_error("Invalid or expired request.");
        PendingSend send;
        auto summary = check(copy, send);
        if (!copy.confirm || !send) {
            if (copy.confirm || send) throw std::runtime_error("Inconsistent submission request.");
            reply(true, summary);
            return;
        }
        if (worker.valid() && worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            throw std::runtime_error("A submission is already in progress.");
        worker = std::async(std::launch::async, [send = std::move(send), summary, reply]() {
            try {
                send();
                reply(true, summary);
            } catch (const std::runtime_error &e) {
                reply(false, e.what());
            } catch (...) {
                reply(false, "Plugin exception. Check the printer before retrying.");
            }
        });
    } catch (const std::runtime_error &e) {
        reply(false, e.what());
    } catch (...) {
        reply(false, "Could not check the plate.");
    }
}
}
#endif
