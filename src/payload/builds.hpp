#pragma once

// Everything in the payload that depends on one exact game build, in one place: per build, the
// direct chat functions, the OptionRegistry layout, and the cohtml build the Ore UI tools know.
// The Conduit (JSON UI) profiles live in third_party/conduit/src/minecraft/versions and the
// MouseDevice::feed patterns in config.cpp. docs/porting.md says how each value was found, and
// tools/verify_profiles.py checks every address and prologue here against the game executables.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace builds {

// Per Minecraft.Windows.exe build; docs/porting.md records how these were found.
// The chat screen's Enter handler (ChatScreenController::_sendChatMessage) sends text that starts
// with '/' to the command function with the client instance, and anything else to
// MinecraftScreenModel::sendChatMessage. The hooked tick runs on the UI thread every tick; its first
// argument is the screen model, or a screen controller holding the model at tick_model.
struct Code {
    std::uintptr_t rva;
    std::array<std::uint8_t, 16> prologue;
};
struct Chat {
    std::string_view version;
    Code tick;
    Code send_chat;
    Code run_command;
    std::size_t tick_model;
};
inline constexpr std::array kChat{
    Chat{"1.26.65.1",
         {0x4d5c2e0, {0x55, 0x56, 0x48, 0x83, 0xec, 0x78, 0x48, 0x8d, 0x6c, 0x24, 0x70, 0x0f, 0x29, 0x75, 0xf0, 0x48}},
         {0x2680900, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x18}},
         {0x683060, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x80, 0x01, 0x00}},
         0},
    // Release 1.26.70.3, like Preview 1.26.70.26, no longer calls the model tick from the controllers,
    // so it hooks the base ScreenController::tick and reads the model from controller+0xbf0.
    Chat{"1.26.70.3",
         {0x39d7e40, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x58}},
         {0x15ea060, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x28}},
         {0x77082b0, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x80, 0x01, 0x00}},
         0xbf0},
    Chat{"1.26.70.26",
         {0x409cbc0, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x58}},
         {0x17768d0, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x58}},
         {0x888d8b0, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0xc0, 0x01, 0x00}},
         0xbf0},
};

// The GameInput gamepad poll per Minecraft.Windows.exe build, and two instructions inside it: the
// check of the flag that says the controllers exist, and the load of the controller array. Both
// addresses are read from the instructions; docs/porting.md records the layouts behind them.
struct Gamepad {
    std::string_view version;
    Code poll;
    Code enabled_check;
    Code controllers_load;
};
inline constexpr std::array kGamepad{
    Gamepad{"1.26.70.3",
            {0x8bed40, {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0xd8}},
            {0x8bf05f, {0x80, 0x3d, 0xd2, 0xd0, 0x0e, 0x13, 0x01, 0x0f, 0x85, 0x51, 0x04, 0x00, 0x00, 0x4c, 0x8b, 0x0d}},
            {0x8bf06c, {0x4c, 0x8b, 0x0d, 0xa5, 0xd0, 0x0e, 0x13, 0x48, 0xc1, 0xe1, 0x04, 0x4d, 0x8b, 0x0c, 0x09, 0x49}}},
};

// OptionRegistry layout per Minecraft.Windows.exe build; docs/porting.md records how it was found.
struct Options {
    std::string_view version;
    std::uintptr_t get_rva;
    std::array<std::uint8_t, 16> get_prologue;
    std::size_t options;
    int option_count;
    std::size_t path;
    std::size_t vt_save_if_needed;
    std::size_t vt_elevate_save;
    std::size_t option_impl;
    std::size_t vt_load_string;
    std::size_t impl_tag;
    std::size_t impl_type;
    std::size_t impl_override;
    std::size_t impl_owner_registry;
};

inline constexpr std::array kOptions{
    Options{"1.26.65.1", 0x5af9150,
            {0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd6, 0x44, 0x89, 0xc2, 0xe8, 0xb0, 0xfd, 0xff, 0xff},
            0x10, 0x339, 0x1a08, 0xa8, 0x118, 0x8, 0x20, 0x188, 0x1d4, 0x238, 0x268},
    // Release 1.26.70.3 keeps the Preview 1.26.70.26 registry layout; only get moved.
    Options{"1.26.70.3", 0x2a65c70,
            {0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd6, 0x44, 0x89, 0xc2, 0xe8, 0xb0, 0xfd, 0xff, 0xff},
            0x20, 0x345, 0x1a70, 0xa8, 0x120, 0x8, 0x20, 0x188, 0x1d4, 0x238, 0x268},
    Options{"1.26.70.26", 0x2efdf00,
            {0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd6, 0x44, 0x89, 0xc2, 0xe8, 0xe0, 0xfc, 0xff, 0xff},
            0x20, 0x345, 0x1a70, 0xa8, 0x120, 0x8, 0x20, 0x188, 0x1d4, 0x238, 0x268},
};

// cohtml.WindowsDesktop.dll shipped with Minecraft 1.26.65.1; docs/porting.md records how these were
// found. A view (ViewImpl, vtable at view_vtable) keeps its V8 context's global handle at
// *(*(view + 0x108) + 0x10). The game does not call into an idle view at all, so views are found by
// their vtable pointer in heap memory. A destroyed view no longer has it, because the MSVC destructor
// chain rewrites the vtable pointer, and views are created and destroyed on the UI thread, where
// every script runs.
struct Cohtml {
    std::uint32_t timestamp;
    std::uint32_t image_size;
    std::uint32_t view_vtable;
    std::uint32_t advance;
    std::array<std::uint8_t, 16> advance_prologue;
};
inline constexpr Cohtml kCohtml{0x6a44068a, 0x737000, 0x604078, 0x4cf40,
                                {0x48, 0x8b, 0xc4, 0xf2, 0x0f, 0x11, 0x48, 0x10, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54,
                                 0x41, 0x56}};

// The running game's version: the Conduit profile's build, else the executable's file version.
std::string running_version();

// "1.26.65.1, 1.26.70.3 and 1.26.70.26" for a table's versions, for messages.
template <class Table>
std::string versions(const Table& table)
{
    std::string out;
    for (std::size_t i = 0; i < table.size(); ++i)
        out += std::string(i == 0 ? "" : i + 1 == table.size() ? " and " : ", ") + std::string(table[i].version);
    return out;
}

// The entry for `version`, else the first entry whose code all matches the running executable
// (`matches` checks it), so a build that differs only in its version number still works.
// `how` says which was used.
template <class Table, class Matches>
const typename Table::value_type* select(const Table& table, const std::string& version, Matches matches,
                                         std::string& how)
{
    for (const auto& entry : table)
        if (entry.version == version)
        {
            how = "profile " + std::string(entry.version);
            return &entry;
        }
    for (const auto& entry : table)
        if (matches(entry))
        {
            how = "profile " + std::string(entry.version) + " (code matches, game reports " + version + ")";
            return &entry;
        }
    return nullptr;
}

} // namespace builds
