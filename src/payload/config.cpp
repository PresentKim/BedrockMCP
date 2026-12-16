#include "config.hpp"

#include <windows.h>

#include <appmodel.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace config {
namespace {

using Json = nlohmann::json;

std::unordered_map<std::string, int> g_options_keys;    // Minecraft action -> Windows VK
std::mutex g_options_keys_mutex;                         // guards g_options_keys and the two below
fs::file_time_type g_options_time{};                     // options.txt write time when last parsed
std::chrono::steady_clock::time_point g_options_checked{}; // when that time was last compared
std::unordered_map<std::string, std::string> g_overrides; // action -> key name (manual)
int g_port = 18080;
std::string g_auth_token;
std::string g_input_mode = "feed";

// MouseDevice::feed prologue signature from 1.26.70 (release 1.26.70.3 and 1.26.71.1,
// Preview 1.26.70.26), which reads one more stack argument than the builds before it.
const char* kFeedSig12670 =
    "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 48 44 89 CF 44 89 C3 89 D5 "
    "48 89 CE 44 8B B4 24 C8 00 00 00 44 0F B7 A4 24 C0 00 00 00 44 0F B7 AC "
    "24 B8 00 00 00 44 0F B7 84 24 B0 00 00 00 0F B6 84 24 D0 00 00 00";
// MouseDevice::feed prologue signature of 1.26.40 to 1.26.65.
const char* kFeedSig12640 =
    "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 48 44 89 CF 44 89 C3 89 D5 "
    "48 89 CE 44 0F B7 A4 24 C0 00 00 00 44 0F B7 AC 24 B8 00 00 00 44 0F B7 "
    "BC 24 B0 00 00 00 0F B6 84 24 C8 00 00 00";
const char* kDefaultFeedSig = kFeedSig12670;
const char* kDefaultPreviewFeedSig = kFeedSig12670;
std::string g_feed_signature = kDefaultFeedSig;
bool g_ui_auto_reload = true;
bool g_packet_capture = true;
bool g_packet_eager_fields = false;
std::string g_options_path;
std::vector<std::wstring> g_ui_watch_dirs;
std::vector<std::string> g_warnings;
std::string g_error;

// Vanilla Bedrock defaults, used only when options.txt cannot be read.
const std::unordered_map<std::string, std::string>& fallback()
{
    static const std::unordered_map<std::string, std::string> f = {
        {"chat", "t"},       {"command", "/"},  {"inventory", "e"}, {"forward", "w"},
        {"back", "s"},       {"left", "a"},     {"right", "d"},     {"jump", "space"},
        {"sneak", "shift"},  {"sprint", "ctrl"}, {"drop", "q"},     {"pause", "escape"},
    };
    return f;
}

fs::path appdata()
{
    PWSTR p = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p)))
        base = p;
    CoTaskMemFree(p);
    return base;
}

bool detect_preview()
{
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {};
    UINT32 length = PACKAGE_FAMILY_NAME_MAX_LENGTH + 1;
    if (GetCurrentPackageFamilyName(&length, family) != ERROR_SUCCESS)
        return false;
    return std::wstring(family).rfind(L"Microsoft.MinecraftWindowsBeta_", 0) == 0;
}

fs::path config_path()
{
    return home_dir() / L"config.json";
}

// Pick the most recently modified options.txt across all Bedrock user profiles.
fs::path auto_options_path()
{
    fs::path users = game_data_dir() / L"Users";
    std::error_code ec;
    fs::path best;
    fs::file_time_type best_time{};
    if (!fs::is_directory(users, ec))
        return {};
    for (const auto& user : fs::directory_iterator(users, ec))
    {
        fs::path opt = user.path() / L"games" / L"com.mojang" / L"minecraftpe" / L"options.txt";
        if (!fs::exists(opt, ec))
            continue;
        auto t = fs::last_write_time(opt, ec);
        if (best.empty() || t > best_time)
        {
            best = opt;
            best_time = t;
        }
    }
    return best;
}

void parse_options(const fs::path& path)
{
    std::error_code ec;
    g_options_time = fs::last_write_time(path, ec);
    g_options_keys.clear();
    std::ifstream in(path);
    if (!in)
        return;
    const std::string prefix = "keyboard_type_0_key.";
    std::string line;
    while (std::getline(in, line))
    {
        if (line.rfind(prefix, 0) != 0)
            continue;
        auto colon = line.find(':', prefix.size());
        if (colon == std::string::npos)
            continue;
        std::string action = line.substr(prefix.size(), colon - prefix.size());
        std::string value = line.substr(colon + 1);
        // A binding can list several codes ("84,13"); the first is the primary key.
        int vk = std::atoi(value.c_str());
        if (vk > 0)
            g_options_keys[action] = vk;
    }
}

// Read one key with the default's type. A value of another type (e.g. "port": "18080") keeps
// the default and records a warning instead of throwing, which would end the game.
template <class T>
T read(const Json& j, const char* key, T fallback)
{
    auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return fallback;
    try
    {
        return it->get<T>();
    }
    catch (const std::exception&)
    {
        g_warnings.push_back(std::string("config.json '") + key + "' has the wrong type (" + it->type_name() +
                             "); using the default");
        return fallback;
    }
}

} // namespace

void log(const std::string& line)
{
    OutputDebugStringA(("bedrock-mcp: " + line + "\n").c_str());
    PWSTR p = nullptr;
    fs::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)))
        dir = fs::path(p) / L"BedrockMCP";
    CoTaskMemFree(p);
    if (dir.empty())
        return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u:%02u:%02u ", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond);
    std::ofstream out(dir / L"payload.log", std::ios::app);
    out << stamp << line << "\n";
}

void load()
{
    Json j{{"port", 18080},
           {"preview_port", 18082},
           {"auth_token", ""},
           {"input_mode", "feed"},
           {"feed_signature", kDefaultFeedSig},
           {"preview_feed_signature", kDefaultPreviewFeedSig},
           {"options_path", ""},
           {"keybind_overrides", Json::object()},
           {"ui_auto_reload", true},
           {"ui_watch_dirs", Json::array()},
           {"packet_capture", true},
           {"packet_eager_fields", false}};
    g_warnings.clear();
    g_error.clear();
    fs::path path = config_path();
    std::error_code ec;
    if (fs::exists(path, ec))
    {
        try
        {
            std::ifstream in(path);
            Json user = Json::parse(in, nullptr, true, true);
            if (!user.is_object())
                throw std::runtime_error("the top level is not an object");
            j.merge_patch(user);
        }
        catch (const std::exception& e)
        {
            // Running with the defaults would silently drop auth_token, so the tools refuse to
            // run until the file is fixed (see error()).
            const std::u8string where = path.u8string();
            g_error = "config.json at " + std::string(where.begin(), where.end()) + " could not be read (" + e.what() +
                      "). Fix it and restart the game; until then every tool except ping and state refuses.";
        }
    }
    else
    {
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path);
        out << j.dump(2);
    }
    g_port = preview() ? read(j, "preview_port", 18082) : read(j, "port", 18080);
    if (g_port < 1 || g_port > 65535)
    {
        g_warnings.push_back("config.json port " + std::to_string(g_port) + " is out of range; using the default");
        g_port = preview() ? 18082 : 18080;
    }
    g_auth_token = read(j, "auth_token", std::string());
    g_input_mode = read(j, "input_mode", std::string("feed"));
    if (g_input_mode != "feed" && g_input_mode != "postmessage")
    {
        g_warnings.push_back("config.json input_mode '" + g_input_mode + "' is not feed or postmessage; using feed");
        g_input_mode = "feed";
    }
    g_feed_signature = preview() ? read(j, "preview_feed_signature", std::string(kDefaultPreviewFeedSig))
                                 : read(j, "feed_signature", std::string(kDefaultFeedSig));
    if (g_feed_signature.empty())
        g_feed_signature = preview() ? kDefaultPreviewFeedSig : kDefaultFeedSig;
    g_overrides.clear();
    if (j["keybind_overrides"].is_object())
    {
        for (auto& [action, key] : j["keybind_overrides"].items())
            if (key.is_string())
                g_overrides[action] = key.get<std::string>();
            else
                g_warnings.push_back("config.json keybind_overrides." + action + " is not a string; ignored");
    }
    else
        g_warnings.push_back("config.json keybind_overrides is not an object; ignored");
    g_ui_auto_reload = read(j, "ui_auto_reload", true);
    g_packet_capture = read(j, "packet_capture", true);
    g_packet_eager_fields = read(j, "packet_eager_fields", false);
    g_ui_watch_dirs.clear();
    if (j["ui_watch_dirs"].is_array())
    {
        for (const auto& dir : j["ui_watch_dirs"])
            if (dir.is_string())
                g_ui_watch_dirs.push_back(fs::u8path(dir.get<std::string>()).wstring());
            else
                g_warnings.push_back("config.json ui_watch_dirs has an entry that is not a string; ignored");
    }
    else
        g_warnings.push_back("config.json ui_watch_dirs is not an array; ignored");
    g_options_path = read(j, "options_path", std::string());
    fs::path options = game_options_path();
    if (!options.empty())
    {
        std::lock_guard lock(g_options_keys_mutex);
        parse_options(options);
    }
    if (!g_error.empty())
        log(g_error);
    for (const auto& warning : g_warnings)
        log(warning);
}

const std::string& error()
{
    return g_error;
}

const std::vector<std::string>& warnings()
{
    return g_warnings;
}

fs::path game_options_path()
{
    return g_options_path.empty() ? auto_options_path() : fs::u8path(g_options_path);
}

std::string key_for(const std::string& action)
{
    auto ov = g_overrides.find(action);
    if (ov != g_overrides.end())
        return ov->second;

    {
        // Follow keybind changes made in the game: re-read options.txt when it was written since
        // the last look (checked at most once a second).
        std::lock_guard lock(g_options_keys_mutex);
        const auto now = std::chrono::steady_clock::now();
        if (now - g_options_checked > std::chrono::seconds(1))
        {
            g_options_checked = now;
            const fs::path options = game_options_path();
            std::error_code ec;
            if (!options.empty() && fs::last_write_time(options, ec) != g_options_time && !ec)
                parse_options(options);
        }
        auto opt = g_options_keys.find(action);
        if (opt != g_options_keys.end())
            return "vk:" + std::to_string(opt->second);
    }

    auto fb = fallback().find(action);
    if (fb != fallback().end())
        return fb->second;

    return action;
}

int port()
{
    return g_port;
}

std::string auth_token()
{
    return g_auth_token;
}

std::string input_mode()
{
    return g_input_mode;
}

std::vector<std::string> feed_signatures()
{
    // A config.json written by an older build keeps the old default, so the built-in
    // patterns follow the configured one and a game update needs no config edit.
    std::vector<std::string> signatures{g_feed_signature};
    for (const char* builtin : {kFeedSig12670, kFeedSig12640})
        if (std::find(signatures.begin(), signatures.end(), builtin) == signatures.end())
            signatures.push_back(builtin);
    return signatures;
}

bool ui_auto_reload()
{
    return g_ui_auto_reload;
}

bool packet_capture()
{
    return g_packet_capture;
}

bool packet_eager_fields()
{
    return g_packet_eager_fields;
}

std::vector<std::wstring> ui_watch_dirs()
{
    if (!g_ui_watch_dirs.empty())
        return g_ui_watch_dirs;
    return {(game_data_dir() / L"Users").wstring()};
}

bool preview()
{
    static const bool value = detect_preview();
    return value;
}

fs::path game_data_dir()
{
    return appdata() / (preview() ? L"Minecraft Bedrock Preview" : L"Minecraft Bedrock");
}

fs::path home_dir()
{
    static const fs::path home = [] {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&home_dir), &self);
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(self, path, MAX_PATH);
        // The injector loads a copy of the DLL so the build output stays unlocked, and records
        // the folder it copied from in "<copy>.home" (UTF-8).
        std::ifstream in(fs::path(std::wstring(path) + L".home"));
        std::string line;
        if (in && std::getline(in, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            if (!line.empty())
                return fs::u8path(line);
        }
        return fs::path(path).parent_path();
    }();
    return home;
}

std::string uri_scheme()
{
    return preview() ? "minecraft-preview" : "minecraft";
}

} // namespace config
