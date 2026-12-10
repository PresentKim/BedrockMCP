#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// MinecraftPackets::createPacket is the single function capture depends on: the network hook
// creates one packet per id with it and swaps the read and write slots of every vtable it finds.
//
// How to find it again after a client update (upstream recipe in spyglass src/spyglass/signature.h):
//
// 1. find the string "readNoHeader failed! packetId: {}" in .rdata. It has one lea xref, inside
//    the outlined addFrameToError that a failed read builds its error frame with
// 2. that helper has exactly one caller, the NetworkSystem::runEvents packet lambda, which takes
//    each packet off the peer, creates it and reads it
// 3. createPacket is the callee whose head bounds-checks the packet id and dispatches through a
//    rip-relative jump table: cmp <id32>, <max> / ja / lea <r>, [rip+table] / movsxd rax,
//    [<r>+rax*4] / add rax, <r> / jmp rax. <max> is the highest MinecraftPacketIds value and
//    moves with the protocol, so every pattern wildcards it
// 4. confirm createPacket on its cases: each one is a three-instruction tail that calls a single
//    make_packet helper and rejoins the epilogue
//
// Patterns are tried in order and each must match exactly once in .text. Do not widen a pattern
// to make it match.

namespace spyglass {

struct Signature {
    std::string_view clients;
    std::string_view create_packet;
};

// Release 1.26.40.5 to 1.26.70.3 open with a 0x20 frame and a short ja.
// Preview 1.26.50.27 to 1.26.70.21 open with a 0x30 frame (near ja; 1.26.60.30 a short ja).
inline constexpr std::array kSignatures{
    Signature{"release 1.26.40 to 1.26.70",
              "56 48 83 EC 20 48 89 CE 81 FA ? 01 00 00 77 ? 89 D0 48 8D 0D ? ? ? ? 48 63 04 81 48 01 C8 FF E0 "
              "0F 57 C0 0F 11 06 48 89 F0 48 83 C4 20 5E"},
    Signature{"preview 1.26.50.27 to 1.26.70.21",
              "56 48 83 EC 30 48 89 CE 81 FA ? 01 00 00 0F 87 ? ? ? ? 89 D0 48 8D 0D ? ? ? ? 48 63 04 81 48 01 "
              "C8 FF E0 0F 57 C0 0F 11 06 48 89 F0 48 83 C4 30 5E"},
    Signature{"preview 1.26.60.30",
              "56 48 83 EC 30 48 89 CE 81 FA ? 01 00 00 77 ? 89 D0 48 8D 0D ? ? ? ? 48 63 04 81 48 01 C8 FF E0 "
              "0F 57 C0 0F 11 06 48 89 F0 48 83 C4 30 5E"},
};

// The executable sections of Minecraft.Windows.exe.
std::span<const std::byte> client_text();

// The unique match of an IDA-style pattern ("48 8D ? ?") in client_text(); throws with the reason
// when it matches nowhere or more than once.
void *find(std::string_view pattern);

// File version of the running Minecraft.Windows.exe, e.g. {1, 26, 70, 3}.
std::optional<std::array<unsigned, 4>> client_version();

// "Windows 1.26.70.3" (with " preview" for Minecraft Preview), written into the capture header.
std::string client_name();

}  // namespace spyglass
