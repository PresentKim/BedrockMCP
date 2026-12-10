#include "builds.hpp"

#include <exception>

#include "minecraft/compatibility.hpp"
#include "minecraft/version.hpp"

namespace builds {

std::string running_version()
{
    if (const auto* profile = conduit::minecraft::runningCompatibility())
        return std::string(profile->build);
    try
    {
        const auto identity = conduit::minecraft::detectRunningExecutable();
        if (const auto* profile = conduit::minecraft::selectCompatibility(identity))
            return std::string(profile->build);
        if (identity.hasFileVersion)
        {
            const auto& v = identity.fileVersion;
            return std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2]) + "." +
                   std::to_string(v[3]);
        }
    }
    catch (const std::exception&)
    {
    }
    return "unknown";
}

} // namespace builds
