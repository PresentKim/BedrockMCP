#pragma once

#include <cstdint>
#include <string_view>

#include <nlohmann/json.hpp>

class Packet;

namespace spyglass {

enum class DecodeMode : std::int8_t {
    Lazy = 1,
    Eager = 2,
};

DecodeMode decode_mode(int id);

bool has_fields(int id);

nlohmann::ordered_json decode_fields(Packet &packet, int id);
nlohmann::ordered_json decode_body(int id, std::string_view body);

// The same, behind a structured exception handler: an access violation while walking the
// client's reflection data (a layout this build does not match) returns null, writes the fault
// to *fault when given, and turns reflection off for the rest of the session.
nlohmann::ordered_json decode_fields_guarded(Packet &packet, int id, std::string *fault = nullptr);
nlohmann::ordered_json decode_body_guarded(int id, std::string_view body, std::string *fault = nullptr);

// Reflection is used only on clients whose layout this build was checked against, and until a
// guarded decode faults.
bool reflection_enabled();

}  // namespace spyglass
