#pragma once

#include <string>
#include <unordered_map>

// The description of every MCP tool, by name, as tools/list shows it. Argument descriptions and
// ranges are added to the schemas in dllmain.cpp (common_arg_docs).
std::unordered_map<std::string, std::string> tool_descriptions();
