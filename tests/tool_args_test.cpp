// Tests for src/payload/tool_args.cpp. No framework: each CHECK prints the failing expression and
// the run exits 1. Built as bedrock_mcp_tests and run by ctest.

#include <cstdio>
#include <string>

#include "tool_args.hpp"

using tool_args::Json;

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                    \
    do                                                                                                 \
    {                                                                                                  \
        if (!(expr))                                                                                   \
        {                                                                                              \
            std::printf("%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr);                      \
            ++g_failures;                                                                              \
        }                                                                                              \
    } while (0)

std::string keys(const std::string& key)
{
    return key == "jump" || key == "w" ? "" : "unknown key '" + key + "'";
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

void batch_actions()
{
    using tool_args::check_action;
    CHECK(check_action(Json{{"tool", "move"}, {"x", 10}, {"y", 20}}, keys).empty());
    CHECK(check_action(Json{{"tool", "key"}, {"key", "jump"}, {"action", "down"}}, keys).empty());
    CHECK(check_action(Json{{"tool", "wait"}, {"ms", 0}}, keys).empty());
    CHECK(check_action(Json{{"tool", "click"}}, keys).empty());
    // The inputs that used to throw on the input thread and end the game.
    CHECK(contains(check_action(Json{{"tool", "move"}, {"x", "10"}, {"y", 20}}, keys), "'x' must be a number"));
    CHECK(contains(check_action(Json{{"tool", "wait"}, {"ms", "100"}}, keys), "'ms' must be a number"));
    CHECK(contains(check_action(Json{{"tool", "wait"}, {"ms", 20000}}, keys), "between 0 and 10000"));
    CHECK(contains(check_action(Json{{"tool", "key"}, {"key", 5}}, keys), "'key' must be a string"));
    CHECK(contains(check_action(Json{{"tool", "key"}, {"key", "nope"}}, keys), "unknown key 'nope'"));
    CHECK(contains(check_action(Json{{"tool", "click"}, {"button", "side"}}, keys), "must be one of left"));
    CHECK(contains(check_action(Json{{"tool", "fly"}}, keys), "unknown tool 'fly'"));
    CHECK(contains(check_action(Json("move"), keys), "not an object"));
    CHECK(contains(check_action(Json{{"x", 1}}, keys), "needs a string 'tool'"));
    CHECK(contains(check_action(Json{{"tool", "look"}, {"dx", 1}}, keys), "needs a number 'dy'"));
}

void gamepad_actions()
{
    const auto check = [](Json action) {
        action["tool"] = "gamepad";
        return tool_args::check_action(action, keys);
    };
    CHECK(check(Json{{"button", "dpad_up"}}).empty());
    CHECK(check(Json{{"button", "rb"}, {"action", "down"}}).empty());
    CHECK(check(Json{{"stick", "left"}, {"x", -0.5}, {"y", 1}}).empty());
    CHECK(check(Json{{"trigger", "right"}, {"value", 0.25}}).empty());
    CHECK(contains(check(Json::object()), "exactly one of"));
    CHECK(contains(check(Json{{"button", "a"}, {"trigger", "left"}, {"value", 1}}), "exactly one of"));
    CHECK(contains(check(Json{{"button", "start"}}), "must be one of a, b, x, y"));
    CHECK(contains(check(Json{{"button", "a"}, {"action", "hold"}}), "must be one of press"));
    CHECK(contains(check(Json{{"stick", "left"}, {"x", 1.5}, {"y", 0}}), "'x' must be between -1 and 1"));
    CHECK(contains(check(Json{{"stick", "right"}, {"x", 0}}), "needs a number 'y'"));
    CHECK(contains(check(Json{{"trigger", "left"}, {"value", -0.1}}), "'value' must be between 0 and 1"));
    CHECK(contains(check(Json{{"trigger", "left"}}), "needs a number 'value'"));
}

void schemas()
{
    using tool_args::document_schema;
    Json move = document_schema("move", Json{{"type", "object"},
                                             {"properties", {{"x", {{"type", "number"}}}, {"y", {{"type", "number"}}}}}});
    CHECK(move["properties"]["x"]["type"] == "integer");
    CHECK(move["properties"]["x"].contains("description"));
    CHECK(move["properties"]["x"].contains("minimum"));
    CHECK(move["properties"].contains("wait"));
    CHECK(move["properties"]["screenshot_after_ms"]["type"] == "integer");

    Json gamepad = document_schema(
        "gamepad", Json{{"type", "object"},
                        {"properties", {{"x", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}}}}});
    CHECK(gamepad["properties"]["x"]["type"] == "number");
    CHECK(gamepad["properties"]["x"]["maximum"] == 1);
    CHECK(gamepad["properties"].contains("wait"));

    // A string argument keeps its type and gets only a description.
    Json key = document_schema("key", Json{{"type", "object"}, {"properties", {{"key", {{"type", "string"}}}}}});
    CHECK(key["properties"]["key"]["type"] == "string");
    CHECK(!key["properties"]["key"].contains("minimum"));
    CHECK(key["properties"]["key"].contains("description"));

    // Not an input tool: no wait; an existing description is kept.
    Json tree = document_schema(
        "ui_tree", Json{{"type", "object"}, {"properties", {{"limit", {{"type", "number"}, {"description", "mine"}}}}}});
    CHECK(!tree["properties"].contains("wait"));
    CHECK(tree["properties"]["limit"]["description"] == "mine");
    CHECK(tree["properties"]["limit"]["type"] == "integer");

    // A schema with no properties still gets the input options.
    CHECK(document_schema("click", Json{{"type", "object"}})["properties"].contains("wait"));
}

void quoting()
{
    using tool_args::quote_arg;
    CHECK(quote_arg(L"plain") == L"\"plain\"");
    CHECK(quote_arg(L"a b") == L"\"a b\"");
    CHECK(quote_arg(L"say \"hi\"") == L"\"say \\\"hi\\\"\"");
    // A trailing backslash must be doubled, or it would escape the closing quote.
    CHECK(quote_arg(L"-out=C:\\dir\\") == L"\"-out=C:\\dir\\\\\"");
    CHECK(quote_arg(L"C:\\a\\b") == L"\"C:\\a\\b\"");
    CHECK(quote_arg(L"x\\\"y") == L"\"x\\\\\\\"y\"");
}

void encoding()
{
    CHECK(tool_args::url_encode("My Server|a.b:19132") == "My%20Server%7Ca.b%3A19132");
    CHECK(tool_args::url_encode("-_.~") == "-_.~");
}

} // namespace

int main()
{
    batch_actions();
    gamepad_actions();
    schemas();
    quoting();
    encoding();
    if (g_failures)
        std::printf("%d check(s) failed\n", g_failures);
    else
        std::printf("all tool_args checks passed\n");
    return g_failures ? 1 : 0;
}
