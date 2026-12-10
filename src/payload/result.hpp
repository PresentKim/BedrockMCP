#pragma once

#include <string>

namespace bedrock {

// What a payload operation returns to its tool: whether it worked, and the text for the caller
// (the result, or what went wrong). Each module names it as its own Result.
struct Result {
    bool ok = false;
    std::string text;
};

} // namespace bedrock
