#include "process_probe.h"

#include <iterator>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <vector>
#endif
#endif

namespace jpt {

#ifdef _WIN32
std::filesystem::path CurrentExecutablePath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path);
}

namespace {

std::wstring SessionMarkerName(DWORD pid, ULONGLONG created) {
    return L"Local\\JPT.GameSession." + std::to_wstring(pid) + L"." + std::to_wstring(created);
}

bool ProcessTimes(HANDLE process, ULONGLONG& created, bool& exited) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process, &creation, &exit, &kernel, &user)) return false;
    created = (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
    exited = exit.dwLowDateTime != 0 || exit.dwHighDateTime != 0;
    return true;
}

} // namespace

void MarkGameSession() {
    static HANDLE marker = nullptr;
    ULONGLONG created = 0;
    bool exited = false;
    if (marker || !ProcessTimes(GetCurrentProcess(), created, exited)) return;
    marker = CreateMutexW(nullptr, FALSE, SessionMarkerName(GetCurrentProcessId(), created).c_str());
}

OtherInstances FindOtherInstances(const std::filesystem::path& executable) {
    OtherInstances result;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        result.enumeration_failed = true;
        return result;
    }
    const std::wstring name = executable.filename().wstring();
    const DWORD self = GetCurrentProcessId();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == self || _wcsicmp(entry.szExeFile, name.c_str()) != 0) continue;
        // SYNCHRONIZE can be denied where reading the image is allowed: the exit time then decides liveness.
        bool waitable = true;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID);
        if (!process) {
            waitable = false;
            process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        }
        if (!process) {
            ++result.unverified;
            continue;
        }
        ULONGLONG created = 0;
        bool exited = false;
        const bool timed = ProcessTimes(process, created, exited);
        // A process that exited stays in the snapshot while anything holds a handle to it.
        const bool gone = timed && (exited || (waitable && WaitForSingleObject(process, 0) != WAIT_TIMEOUT));
        wchar_t image[32768];
        DWORD length = static_cast<DWORD>(std::size(image));
        if (gone) {
            CloseHandle(process);
            continue;
        }
        if (!timed || !QueryFullProcessImageNameW(process, 0, image, &length)) {
            ++result.unverified;
        } else {
            std::error_code ec;
            if (std::filesystem::equivalent(std::filesystem::path(std::wstring(image, length)), executable, ec)) {
                const HANDLE marker = OpenMutexW(SYNCHRONIZE, FALSE, SessionMarkerName(entry.th32ProcessID, created).c_str());
                if (marker) {
                    CloseHandle(marker);
                    ++result.games;
                } else {
                    ++result.launchers;
                }
            }
        }
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return result;
}
#else
std::filesystem::path CurrentExecutablePath() {
#ifdef __APPLE__
    uint32_t size = 1024;
    std::vector<char> buf(size);
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        buf.resize(size);
        if (_NSGetExecutablePath(buf.data(), &size) != 0) return std::filesystem::path();
    }
    return std::filesystem::path(buf.data());
#else
    std::error_code ec;
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : path;
#endif
}

OtherInstances FindOtherInstances(const std::filesystem::path&) { return {}; }

void MarkGameSession() {}
#endif

} // namespace jpt
