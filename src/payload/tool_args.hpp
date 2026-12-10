#pragma once

// Argument checks and schema documentation for the MCP tools. Nothing here touches the game or
// Windows, so tests/tool_args_test.cpp runs it on any platform.

#include <functional>
#include <string>

#include <nlohmann/json.hpp>

namespace tool_args {

using Json = nlohmann::json;

// Returns "" when a key name is valid, else the error to show.
using KeyCheck = std::function<std::string(const std::string&)>;

// Check one batch action (tool name, field types and ranges) before anything in the batch runs.
// Returns "" when it is valid, else what is wrong with it.
std::string check_action(const Json& action, const KeyCheck& key_error);

// Tools whose action runs on the input queue; they take 'wait' and 'screenshot_after_ms'.
bool is_input_tool(const std::string& name);

// The tool's input schema with argument descriptions added, and whole-number arguments made
// integers with ranges; input tools also get 'wait' and 'screenshot_after_ms'.
Json document_schema(const std::string& tool, Json schema);

// Quote one command-line argument so CommandLineToArgvW (and Go's os.Args) read it back as is.
std::wstring quote_arg(const std::wstring& arg);

// Percent-encode everything but unreserved characters (RFC 3986).
std::string url_encode(const std::string& s);

} // namespace tool_args
