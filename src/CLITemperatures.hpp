#pragma once
#ifdef _WIN32
#include <Windows.h>
#include <string>
#include <stdexcept>
#include <cstdint>
#include <memory>

namespace Slic3r::Temperatures {

// No account data, commands or printer identifiers cross this channel.
struct Reading {
    ULONGLONG received;
    DWORD process;
    int report;
    int left;
    int right;
    float bed;
    float chamber;
    int light; // -1 unknown, 0 off, 1 on
    bool target;
    bool available;
};

// A one-shot request exists only while its caller waits. The temperature
// mapping remains read-only to clients. There is no arbitrary command payload.
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
inline std::wstring event_name(DWORD pid, bool on)
{
    return L"Local\\BambuStudio.Light." + std::to_wstring(pid) + (on ? L".on" : L".off");
}

inline bool consume_light_request(bool on)
{
    Handle event(OpenEventW(SYNCHRONIZE, FALSE, event_name(GetCurrentProcessId(), on).c_str()), CloseHandle);
    return event && WaitForSingleObject(event.get(), 0) == WAIT_OBJECT_0;
}

class Channel {
    HANDLE mapping = nullptr;
    HANDLE mutex = nullptr;
    void *view = nullptr;
public:
    Channel(DWORD pid, bool publish) {
        const auto name = L"Local\\BambuStudio.Temperatures.v2." + std::to_wstring(pid);
        const auto lock = name + L".lock";
        if (publish) {
            mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Reading), name.c_str());
            if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS) return;
            mutex = CreateMutexW(nullptr, FALSE, lock.c_str());
        } else {
            mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
            mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, lock.c_str());
        }
        if (mapping && mutex)
            view = MapViewOfFile(mapping, publish ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, sizeof(Reading));
    }
    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;
    ~Channel() {
        if (view) UnmapViewOfFile(view);
        if (mutex) CloseHandle(mutex);
        if (mapping) CloseHandle(mapping);
    }
    void publish(const Reading &reading) {
        if (!view) return;
        const auto state = WaitForSingleObject(mutex, 0);
        if (state != WAIT_OBJECT_0 && state != WAIT_ABANDONED) return;
        *static_cast<Reading *>(view) = reading;
        ReleaseMutex(mutex);
    }
    Reading read(DWORD pid) const {
        if (!view) throw std::runtime_error("No live temperature feed for this Studio process.");
        const auto state = WaitForSingleObject(mutex, 250);
        if (state == WAIT_ABANDONED) ReleaseMutex(mutex);
        if (state != WAIT_OBJECT_0) throw std::runtime_error("Temperature feed unavailable.");
        const auto result = *static_cast<const Reading *>(view);
        ReleaseMutex(mutex);
        if (result.process != pid || !result.received || GetTickCount64() - result.received > 15000)
            throw std::runtime_error("No fresh printer report in the last 15 seconds.");
        return result;
    }

    Reading set_light(DWORD pid, bool on) const {
        const auto lock_name = L"Local\\BambuStudio.Light.lock." + std::to_wstring(pid);
        Handle lock(CreateMutexW(nullptr, FALSE, lock_name.c_str()), CloseHandle);
        if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
            throw std::runtime_error("A light request is already pending.");
        const auto before = read(pid);
        if (!before.target || !before.available || before.light < 0)
            throw std::runtime_error("Selected printer is unavailable for light control.");
        if (before.light == int(on)) return before;
        Handle event(CreateEventW(nullptr, FALSE, TRUE, event_name(pid, on).c_str()), CloseHandle);
        if (!event || GetLastError() == ERROR_ALREADY_EXISTS)
            throw std::runtime_error("Could not create a light request.");
        const auto deadline = GetTickCount64() + 12000;
        while (GetTickCount64() < deadline) {
            Sleep(100);
            const auto current = read(pid);
            if (!current.target || !current.available)
                throw std::runtime_error("Printer selection or readiness changed.");
            if (current.report != before.report && current.light == int(on)) return current;
        }
        throw std::runtime_error("No matching light report received.");
    }
};
}
#endif
