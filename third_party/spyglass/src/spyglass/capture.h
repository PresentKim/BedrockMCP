#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "spyglass/store.h"

// In-process packet capture, ported from spyglass v0.4.0 without its overlay.
// Every packet the game reads (inbound) or writes (outbound) is appended to a capture file in
// %TEMP% (see store.h); tools/packetlog reads it.

namespace spyglass {

struct Settings {
    // Decode the fields of the packets whose reading needs live registries (decode_mode Eager)
    // with the client's reflection data as they arrive. Other packets decode on request.
    bool eager_fields{false};
};

struct Incoming {
    int id{-1};
    std::string_view name;
    bool decoded{true};
    std::uint32_t unread{0};
    std::uint8_t sub_id{0};
    nlohmann::ordered_json error;
    nlohmann::ordered_json fields;
    std::string_view body;
};

struct Status {
    bool installed{false};
    bool running{false};
    bool reflection{false};
    std::string client;
    std::filesystem::path path;
    std::size_t packet_classes{0};
    std::uint64_t total{0};
    std::uint64_t failed{0};
    std::uint64_t written{0};
    std::uint64_t dropped{0};
    std::uint64_t stored_bytes{0};
    std::vector<std::string> errors;
};

struct ClientFields {
    bool ok{false};
    nlohmann::ordered_json fields;
    std::string error;
};

// Installs the hooks and starts a capture. Blocks while it walks the packet classes, so call
// it off the loader thread. Errors are kept and reported by status().
void install(const Settings &settings);

[[nodiscard]] Status status();

// Starts a new capture file; packet numbers start again at 1.
void restart();

// Pauses or resumes recording without closing the capture.
void set_running(bool running);

[[nodiscard]] bool wants_fields(int id, Direction direction);
void record(Incoming incoming, Direction direction);

// Decodes a captured packet's body again with the client's reflection data.
[[nodiscard]] ClientFields client_fields(std::uint64_t number);

}  // namespace spyglass
