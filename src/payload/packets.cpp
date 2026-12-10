#include "packets.hpp"

#include <windows.h>

#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <string>

#include "config.hpp"
#include "tool_args.hpp"
#include "spyglass/capture.h"

namespace packets {
namespace {

namespace fs = std::filesystem;

std::mutex g_sessions_mutex;
std::map<std::string, unsigned long long> g_sessions;

fs::path decoder_path()
{
    std::error_code ec;
    for (const fs::path& candidate :
         {config::home_dir() / L"packetlog.exe",
          config::home_dir() / L".." / L".." / L"tools" / L"packetlog" / L"packetlog.exe"})
        if (fs::exists(candidate, ec))
            return fs::weakly_canonical(candidate, ec);
    return {};
}

std::wstring widen(const std::string& s)
{
    if (s.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), size);
    return out;
}

std::string narrow(const std::wstring& s)
{
    if (s.empty())
        return {};
    const int size =
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), size, nullptr, nullptr);
    return out;
}


std::string describe(const spyglass::Status& s)
{
    std::string out;
    if (s.installed)
        out = std::format("packet capture: {} ({} packet classes hooked, client {})\n",
                          s.running ? "recording" : "paused", s.packet_classes, s.client);
    else
        out = "packet capture: not installed\n";
    if (!s.path.empty())
        out += "file: " + narrow(s.path.wstring()) + "\n";
    out += std::format("packets: {} recorded, {} written, {} dropped, {} the client failed to decode, {} bytes\n",
                       s.total, s.written, s.dropped, s.failed, s.stored_bytes);
    out += std::string("client reflection: ") + (s.reflection ? "available" : "not available") + "\n";
    for (const auto& error : s.errors)
        out += "error: " + error + "\n";
    out.pop_back();
    return out;
}

} // namespace

void start(bool eager_fields)
{
    spyglass::install({.eager_fields = eager_fields});
}

Result capture(const std::string& action)
{
    if (action == "restart")
        spyglass::restart();
    else if (action == "pause")
        spyglass::set_running(false);
    else if (action == "resume")
        spyglass::set_running(true);
    else if (action != "status")
        return {false, "action must be status, restart, pause or resume"};
    {
        std::lock_guard lock(g_sessions_mutex);
        if (action == "restart")
            g_sessions.clear();
    }
    const spyglass::Status s = spyglass::status();
    return {s.installed, describe(s)};
}

std::string client_fields(unsigned long long number)
{
    const spyglass::ClientFields f = spyglass::client_fields(number);
    if (!f.ok)
        return "client fields (reflection): " + f.error;
    return "client fields (reflection):\n" + f.fields.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

Result run(const std::string& command, const std::vector<std::pair<std::string, std::string>>& flags)
{
    const fs::path exe = decoder_path();
    if (exe.empty())
        return {false, "packetlog.exe not found next to the DLL or in tools\\packetlog; build it with "
                       "'go build' in tools\\packetlog"};
    const spyglass::Status status = spyglass::status();
    if (status.path.empty())
        return {false, "no packet capture: " +
                           (status.errors.empty() ? std::string("set packet_capture to true in config.json and "
                                                                "restart the game")
                                                  : status.errors.back())};
    std::wstring line = tool_args::quote_arg(exe.wstring()) + L" " + widen(command) + L" " +
                        tool_args::quote_arg(L"-capture=" + status.path.wstring());
    for (const auto& [flag, value] : flags)
        line += L" " + tool_args::quote_arg(L"-" + widen(flag) + L"=" + widen(value));
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &sa, 0))
        return {false, "CreatePipe failed"};
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write;
    si.hStdError = write;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(read);
        CloseHandle(write);
        return {false, "could not start " + narrow(exe.wstring())};
    }
    CloseHandle(write);
    std::string output;
    char chunk[4096];
    DWORD got = 0;
    constexpr std::size_t kMaxOutput = 400 * 1024;
    while (ReadFile(read, chunk, sizeof(chunk), &got, nullptr) && got)
        if (output.size() < kMaxOutput)
            output.append(chunk, got);
    CloseHandle(read);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (output.size() >= kMaxOutput)
        output += "\n... output truncated; narrow it with a filter, from/to or limit";
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r'))
        output.pop_back();
    return {code == 0, output.empty() ? "(no output)" : output};
}

Result session_start(const std::string& name)
{
    // The capture counts its own packets; no need to start packetlog for the number.
    const spyglass::Status status = spyglass::status();
    if (status.path.empty())
        return {false, "no packet capture: " +
                           (status.errors.empty() ? std::string("set packet_capture to true in config.json and "
                                                                "restart the game")
                                                  : status.errors.back())};
    const unsigned long long mark = status.written; // packet numbers count written packets
    std::lock_guard lock(g_sessions_mutex);
    g_sessions[name] = mark;
    return {true, "session '" + name + "' started after packet #" + std::to_string(mark)};
}

Result session_stop(const std::string& name, std::vector<std::pair<std::string, std::string>> flags)
{
    unsigned long long mark = 0;
    {
        std::lock_guard lock(g_sessions_mutex);
        auto it = g_sessions.find(name);
        if (it == g_sessions.end())
            return {false, "no session named '" + name + "'; call packet_session with action start first"};
        mark = it->second;
        g_sessions.erase(it);
    }
    const std::string last = std::to_string(spyglass::status().written);
    flags.emplace_back("from", std::to_string(mark + 1));
    flags.emplace_back("to", last);
    Result found = run("find", flags);
    found.text = "session '" + name + "' covered packets #" + std::to_string(mark + 1) + " to #" + last + "\n" +
                 found.text;
    return found;
}

} // namespace packets
