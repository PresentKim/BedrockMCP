#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace config {

// Load config.json from home_dir(), writing defaults if it is absent.
void load();

// Non-empty when config.json exists but could not be parsed. The server then refuses every
// tool except ping and state, because running on defaults would drop auth_token.
const std::string& error();

// Keys load() ignored or replaced with their default (wrong type, out of range).
const std::vector<std::string>& warnings();

// Append a line to %LOCALAPPDATA%\BedrockMCP\payload.log (and the debugger output).
void log(const std::string& line);

// The folder the DLL was injected from (config.json, the injector, packetlog.exe). The injector
// loads a copy of the DLL from %LOCALAPPDATA%\BedrockMCP\bin and names this folder in
// "<copy>.home"; without that file it is the DLL's own folder.
std::filesystem::path home_dir();

// Resolve an action name (e.g. "chat", "inventory") to the configured key name.
// Unknown names are returned unchanged, so raw key names pass through.
std::string key_for(const std::string& action);

// HTTP server bind port: port (default 18080), or preview_port (default 18082) in Preview.
int port();

// True inside Minecraft Preview (package Microsoft.MinecraftWindowsBeta).
bool preview();

// The running game's data folder: %APPDATA%\Minecraft Bedrock, or Minecraft Bedrock Preview.
std::filesystem::path game_data_dir();

// The running game's deep link scheme: "minecraft" or "minecraft-preview".
std::string uri_scheme();

// Optional bearer token required on MCP requests ("" = no auth).
std::string auth_token();

// Default input delivery: "postmessage" or "feed".
std::string input_mode();

// Byte-pattern signatures for MouseDevice::feed, tried in order: the configured one
// (version-specific; editable so a game update can be handled without recompiling),
// then the built-in 1.26.70 and pre-1.26.70 patterns.
std::vector<std::string> feed_signatures();

// Reload JSON UI automatically when a .json file under a watched directory changes.
bool ui_auto_reload();

// Directories to watch; empty means the game's Users folder, limited to resource packs.
std::vector<std::wstring> ui_watch_dirs();

// Capture every packet the game reads or writes (default true); read at startup.
bool packet_capture();

// Decode the fields of registry-dependent packets (inventory, crafting, items) with the client's
// reflection data as they arrive (default false). Other packets decode on request.
bool packet_eager_fields();

// The game's options.txt: config options_path, else the most recently written one.
std::filesystem::path game_options_path();

} // namespace config
