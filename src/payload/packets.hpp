#pragma once

#include <string>
#include <vector>

// AI tools over the payload's packet capture (third_party/spyglass, ported from
// github.com/EndstoneMC/spyglass). They read its live capture files through
// tools/packetlog/packetlog.exe, which also decodes fields with gophertunnel.
namespace packets {

struct Result {
    bool ok = false;
    std::string text;
};

// Installs the packet hooks and opens a capture in %TEMP%. Blocks briefly; run it on its own thread.
void start(bool eager_fields);

// action: status, restart, pause or resume.
Result capture(const std::string& action);

// "client fields (reflection):" and the packet's fields as the client decodes them, or the reason
// they are not available.
std::string client_fields(unsigned long long number);

// Arguments are passed through to packetlog.exe as -flag value pairs.
Result run(const std::string& command, const std::vector<std::pair<std::string, std::string>>& flags);

// Named marks: start records the newest packet number, stop returns the packets after it.
Result session_start(const std::string& name);
Result session_stop(const std::string& name, std::vector<std::pair<std::string, std::string>> flags);

} // namespace packets
