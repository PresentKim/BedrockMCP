#include "tool_args.hpp"

#include <cctype>
#include <initializer_list>
#include <set>
#include <vector>

#include "gamepad.hpp"

namespace tool_args {

// Check one batch action before anything in the batch runs, so a field of the wrong type or
// range is reported to the caller instead of failing on the input thread. Returns "" when valid.
std::string check_action(const Json& a, const KeyCheck& key_error)
{
    if (!a.is_object())
        return "is not an object";
    auto it = a.find("tool");
    if (it == a.end() || !it->is_string())
        return "needs a string 'tool' (key, type, click, move, look, scroll, gamepad or wait)";
    const std::string tool = it->get<std::string>();
    auto number = [&](const char* key, bool required, double lo, double hi) -> std::string {
        auto v = a.find(key);
        if (v == a.end() || v->is_null())
            return required ? std::string("needs a number '") + key + "'" : std::string();
        if (!v->is_number())
            return std::string("'") + key + "' must be a number";
        const double d = v->get<double>();
        if (d < lo || d > hi)
            return std::string("'") + key + "' must be between " + std::to_string(static_cast<long long>(lo)) +
                   " and " + std::to_string(static_cast<long long>(hi));
        return {};
    };
    auto text = [&](const char* key, bool required, const std::vector<const char*>& allowed) -> std::string {
        auto v = a.find(key);
        if (v == a.end() || v->is_null())
            return required ? std::string("needs a string '") + key + "'" : std::string();
        if (!v->is_string())
            return std::string("'") + key + "' must be a string";
        if (allowed.empty())
            return {};
        const std::string value = v->get<std::string>();
        std::string names;
        for (const char* option : allowed)
        {
            if (value == option)
                return {};
            names += (names.empty() ? "" : ", ") + std::string(option);
        }
        return std::string("'") + key + "' must be one of " + names;
    };
    auto first = [](std::initializer_list<std::string> errors) {
        for (const auto& e : errors)
            if (!e.empty())
                return e;
        return std::string();
    };
    const auto method = [&] { return text("method", false, {"post", "postmessage", "feed"}); };
    constexpr double kCoord = 32767;
    if (tool == "wait")
        return number("ms", true, 0, 10000);
    if (tool == "key")
    {
        std::string e = first({text("key", true, {}), text("action", false, {"press", "down", "up"}), method()});
        if (e.empty())
            e = key_error(a["key"].get<std::string>());
        return e;
    }
    if (tool == "type")
        return first({text("text", true, {}), method()});
    if (tool == "move")
        return first({number("x", true, -kCoord, kCoord), number("y", true, -kCoord, kCoord), method()});
    if (tool == "look")
        return first({number("dx", true, -kCoord, kCoord), number("dy", true, -kCoord, kCoord)});
    if (tool == "scroll")
        return first({number("amount", true, -kCoord, kCoord), method()});
    if (tool == "click")
        return first({text("button", false, {"left", "right", "middle"}), text("action", false, {"click", "down", "up"}),
                      method()});
    if (tool == "gamepad")
    {
        if (a.contains("button") + a.contains("stick") + a.contains("trigger") != 1)
            return "needs exactly one of 'button', 'stick' and 'trigger'";
        if (a.contains("button"))
            return first({text("button", true, {gamepad::kButtons.begin(), gamepad::kButtons.end()}),
                          text("action", false, {"press", "down", "up"})});
        if (a.contains("stick"))
            return first({text("stick", true, {"left", "right"}), number("x", true, -1, 1), number("y", true, -1, 1)});
        return first({text("trigger", true, {"left", "right"}), number("value", true, 0, 1)});
    }
    return "has unknown tool '" + tool + "' (key, type, click, move, look, scroll, gamepad or wait)";
}


namespace {

// Argument documentation merged into every tool's schema at registration: a description, and
// for whole numbers "integer" with a range. Tool-specific entries win over the common ones.
Json common_arg_docs()
{
    auto integer = [](const char* description, long long lo, long long hi) {
        return Json{{"type", "integer"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
    };
    constexpr long long kCoord = 32767;
    return Json{
        {"x", integer("Client-area x in pixels (state gives the client size; screenshot's note converts image "
                      "pixels)", -kCoord, kCoord)},
        {"y", integer("Client-area y in pixels", -kCoord, kCoord)},
        {"dx", integer("Horizontal mouselook in mouse counts", -kCoord, kCoord)},
        {"dy", integer("Vertical mouselook in mouse counts", -kCoord, kCoord)},
        {"amount", integer("Mouse wheel notches; positive is wheel up", -1000, 1000)},
        {"ms", integer("Milliseconds", 0, 10000)},
        {"duration", integer("How long to hold the key, in milliseconds", 1, 10000)},
        {"index", integer("Which match to use when several match (0 = the first)", 0, 10000)},
        {"limit", integer("Maximum number of lines or items to return (0 = all, where the tool allows it)", 0,
                          100000)},
        {"max_depth", integer("Deepest control level to include", 1, 256)},
        {"width", integer("Scale the image to fit within this width, keeping the aspect ratio (0 and height 0 = "
                          "full size)", 0, 7680)},
        {"height", integer("Scale the image to fit within this height, keeping the aspect ratio", 0, 4320)},
        {"quality", integer("JPEG quality (with format jpeg)", 1, 100)},
        {"timeout_ms", integer("How long to wait, in milliseconds", 0, 30000)},
        {"lines", integer("Number of newest lines", 1, 10000)},
        {"port", integer("Server port (default 19132)", 1, 65535)},
        {"number", integer("Packet number, as packet_find lists it", 1, 9007199254740991LL)},
        {"from", integer("First packet number", 1, 9007199254740991LL)},
        {"to", integer("Last packet number", 1, 9007199254740991LL)},
        {"after", integer("Packet number to continue after (the 'next' or error message gives it)", 0,
                          9007199254740991LL)},
        {"last", integer("Only the newest N matches", 1, 100000)},
        {"max_json", integer("Truncate each packet's JSON to this many characters, 0 for no limit", 0, 10000000)},
        {"max_hex", integer("Bytes of the body to dump, 0 for all", 0, 10000000)},
        {"key", Json{{"description", "Key name (a, 1, space, enter, escape, tab, f1, arrowup, numpad0, vk:0x41) or a "
                                     "configured action (forward, back, left, right, jump, sneak, sprint, chat, "
                                     "command, inventory, drop, pause)"}}},
        {"text", Json{{"description", "Text to match or type, as the tool's description says"}}},
        {"message", Json{{"description", "Chat message, or a /command"}}},
        {"filter", Json{{"description", "Keep only entries whose name or text contains this"}}},
        {"format", Json{{"description", "png (default, lossless) or jpeg (several times smaller)"}}},
        {"region", Json{{"description", "Only this rect of the client area, in client pixels"}}},
        {"wait", Json{{"type", "boolean"},
                      {"description", "Return after the action has run instead of when it is queued (default false)"}}},
        {"screenshot_after_ms",
         integer("Wait for the action, then this many more milliseconds, and attach a JPEG screenshot of the "
                 "result", 0, 5000)},
    };
}

} // namespace

// Tools whose action runs on the input queue; they take 'wait' and 'screenshot_after_ms'.
bool is_input_tool(const std::string& name)
{
    static const std::set<std::string> names{"key",   "hold_key", "type",  "chat",     "click",    "move",
                                             "look",  "scroll",   "batch", "ui_click", "ore_click", "click_text",
                                             "gamepad"};
    return names.count(name) != 0;
}

Json document_schema(const std::string& tool, Json schema)
{
    static const Json docs = common_arg_docs();
    if (!schema.contains("properties") || !schema["properties"].is_object())
        schema["properties"] = Json::object();
    Json& props = schema["properties"];
    if (is_input_tool(tool))
    {
        props["wait"] = Json::object();
        props["screenshot_after_ms"] = Json::object();
    }
    for (auto& [name, prop] : props.items())
    {
        auto doc = docs.find(name);
        if (doc == docs.end())
            continue;
        // Type and range apply only to untyped or number-typed arguments, so a string 'key' or
        // 'id' keeps its type, as does an argument with its own range; a description is added where
        // the tool has none.
        const bool numeric = !prop.contains("minimum") &&
                             (!prop.contains("type") || prop["type"] == "number" || prop["type"] == "integer");
        for (auto& [field, value] : doc->items())
        {
            if (field == "type" || field == "minimum" || field == "maximum")
            {
                if (numeric)
                    prop[field] = value;
            }
            else if (!prop.contains(field))
                prop[field] = value;
        }
    }
    return schema;
}

std::string url_encode(const std::string& s)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s)
    {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += static_cast<char>(c);
        else
        {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0xF];
        }
    }
    return out;
}

// Quote one argument the way CommandLineToArgvW and the Go runtime split a command line:
// backslashes are literal unless they precede a quote, so those (and a trailing run, which
// precedes the closing quote) are doubled.
std::wstring quote_arg(const std::wstring& arg)
{
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg)
    {
        if (c == L'\\')
        {
            ++backslashes;
            continue;
        }
        out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, L'\\');
    return out + L"\"";
}

} // namespace tool_args
