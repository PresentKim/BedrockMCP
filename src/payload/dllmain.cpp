#include <windows.h>

#include <shellapi.h>
#include <wincrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "fastmcpp/mcp/handler.hpp"
#include "fastmcpp/server/streamable_http_server.hpp"
#include "fastmcpp/tools/manager.hpp"

#include "capture.hpp"
#include "config.hpp"
#include "game_window.hpp"
#include "input.hpp"
#include "chat.hpp"
#include "options.hpp"
#include "oreui.hpp"
#include "packets.hpp"
#include "ui.hpp"

#ifndef BEDROCK_MCP_VERSION
#define BEDROCK_MCP_VERSION "dev"
#endif

namespace {

using fastmcpp::Json;

Json text_result(const std::string& text)
{
    return Json{{"content", Json::array({Json{{"type", "text"}, {"text", text}}})}};
}

Json error_result(const std::string& text)
{
    return Json{{"content", Json::array({Json{{"type", "text"}, {"text", text}}})},
                {"isError", true}};
}

std::string base64(const std::string& bytes)
{
    DWORD len = 0;
    CryptBinaryToStringA(reinterpret_cast<const BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()),
                         CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &len);
    std::string out(len, '\0');
    CryptBinaryToStringA(reinterpret_cast<const BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()),
                         CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &len);
    out.resize(len);
    return out;
}

// Input runs on a dedicated FIFO thread so an input that triggers a heavy game
// transition (world load, screen change) cannot block the HTTP worker thread and
// reset the client connection. Handlers enqueue the action and return "ok" at once.
std::mutex g_input_mutex;
std::condition_variable g_input_cv;
std::deque<std::function<void()>> g_input_queue;
std::string g_input_error; // last exception an input task threw, under g_input_mutex

void input_worker()
{
    for (;;)
    {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(g_input_mutex);
            g_input_cv.wait(lock, [] { return !g_input_queue.empty(); });
            task = std::move(g_input_queue.front());
            g_input_queue.pop_front();
        }
        // An exception escaping this thread would end the game, so keep it here.
        std::string error;
        try
        {
            task();
        }
        catch (const std::exception& e)
        {
            error = std::string("input task failed: ") + e.what();
        }
        catch (...)
        {
            error = "input task failed with an unknown exception";
        }
        if (!error.empty())
        {
            config::log(error);
            std::lock_guard<std::mutex> lock(g_input_mutex);
            g_input_error = error;
        }
    }
}

Json enqueue_input(std::function<void()> task)
{
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        g_input_queue.push_back(std::move(task));
    }
    g_input_cv.notify_one();
    return text_result("ok");
}

input::KeyAction key_action(const Json& args)
{
    std::string a = args.value("action", "press");
    if (a == "down")
        return input::KeyAction::Down;
    if (a == "up")
        return input::KeyAction::Up;
    return input::KeyAction::Press;
}

input::Method method_of(const Json& args)
{
    std::string m = args.value("method", std::string());
    if (m == "post" || m == "postmessage")
        return input::Method::Post;
    if (m == "feed")
        return input::Method::Feed;
    return input::default_method();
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

Json open_minecraft_uri(std::string uri)
{
    if (uri.rfind("minecraft:", 0) != 0)
        return error_result("uri must start with minecraft:");
    uri = config::uri_scheme() + uri.substr(9);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, uri.c_str(), -1, nullptr, 0);
    std::wstring wide(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, uri.c_str(), -1, wide.data(), wlen);
    auto rc = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (rc <= 32)
        return error_result("ShellExecute failed with code " + std::to_string(rc) + " for " + uri);
    return text_result("opened " + uri);
}

bool read_server_args(const Json& args, std::string& host, int& port, std::string& error)
{
    host = args.value("host", std::string());
    port = args.value("port", 19132);
    if (host.empty())
        error = "host is required";
    else if (port < 1 || port > 65535)
        error = "port must be 1-65535";
    return error.empty();
}

std::string unknown_key(const std::string& requested)
{
    return "unknown key '" + requested +
           "'. Use a letter, digit or one punctuation character, f1-f24, a name (space, enter, escape, tab, "
           "backspace, shift, ctrl, alt, up, down, arrowup, arrowdown, arrowleft, arrowright, insert, delete, "
           "home, end, pageup, pagedown, numpad0-9, minus, equals, comma, period, slash, semicolon, quote, "
           "backquote, lbracket, rbracket, backslash), vk:<code>, or a configured action (forward, back, left, "
           "right, jump, sneak, sprint, chat, command, inventory, drop, pause)";
}

// Check one batch action before anything in the batch runs, so a field of the wrong type or
// range is reported to the caller instead of failing on the input thread. Returns "" when valid.
std::string check_action(const Json& a)
{
    if (!a.is_object())
        return "is not an object";
    auto it = a.find("tool");
    if (it == a.end() || !it->is_string())
        return "needs a string 'tool' (key, type, click, move, look, scroll or wait)";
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
    auto text = [&](const char* key, bool required, std::initializer_list<const char*> allowed) -> std::string {
        auto v = a.find(key);
        if (v == a.end() || v->is_null())
            return required ? std::string("needs a string '") + key + "'" : std::string();
        if (!v->is_string())
            return std::string("'") + key + "' must be a string";
        if (allowed.size() == 0)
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
        if (e.empty() && !input::valid_key(config::key_for(a["key"].get<std::string>())))
            e = unknown_key(a["key"].get<std::string>());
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
    return "has unknown tool '" + tool + "' (key, type, click, move, look, scroll or wait)";
}

Json object_schema(Json properties = Json::object(), Json required = Json::array())
{
    Json schema{{"type", "object"}, {"properties", std::move(properties)}};
    if (!required.empty())
        schema["required"] = std::move(required);
    return schema;
}

Json method_prop()
{
    return Json{{"type", "string"}, {"enum", Json::array({"post", "feed"})},
                {"description",
                 "Input delivery; neither needs or changes window focus. Mouse: use 'feed' (calls "
                 "MouseDevice::feed, the only method the game accepts for mouse buttons; 'post' mouse "
                 "clicks are ignored by GameInput). Keyboard: both use PostMessage. Omit to use the "
                 "configured default (feed)."}};
}

// Run one input action synchronously (used by the batch tool so several actions
// execute back to back with precise timing in a single queued task).
void run_action(const std::string& tool, const Json& a)
{
    if (tool == "wait")
    {
        int ms = a.value("ms", 0);
        if (ms > 0 && ms <= 10000)
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        return;
    }
    input::Method m = method_of(a);
    if (tool == "key")
        input::send_key(config::key_for(a.value("key", std::string())), key_action(a), m);
    else if (tool == "type")
        input::type_text(a.value("text", std::string()), m);
    else if (tool == "move")
        input::move_to(a.value("x", 0), a.value("y", 0), m);
    else if (tool == "look")
        input::move_relative(a.value("dx", 0), a.value("dy", 0));
    else if (tool == "scroll")
        input::scroll(a.value("amount", 0), m);
    else if (tool == "click")
    {
        std::string b = a.value("button", "left");
        input::MouseButton button = b == "right"    ? input::MouseButton::Right
                                    : b == "middle" ? input::MouseButton::Middle
                                                    : input::MouseButton::Left;
        std::string act = a.value("action", "click");
        if (act == "down")
            input::mouse_button(button, input::KeyAction::Down, m);
        else if (act == "up")
            input::mouse_button(button, input::KeyAction::Up, m);
        else
        {
            input::mouse_button(button, input::KeyAction::Down, m);
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            input::mouse_button(button, input::KeyAction::Up, m);
        }
    }
}

void register_tools(fastmcpp::tools::ToolManager& manager)
{
    using fastmcpp::tools::Tool;
    // Every tool goes through here. While config.json is unreadable, only the tools that report
    // the problem run (see config::error()).
    struct Registrar
    {
        fastmcpp::tools::ToolManager& manager;
        void register_tool(const Tool& tool) const
        {
            const std::string name = tool.name();
            if (name == "ping" || name == "state")
            {
                manager.register_tool(tool);
                return;
            }
            manager.register_tool(Tool{name, tool.input_schema(), tool.output_schema(), [tool](const Json& args) {
                                           if (!config::error().empty())
                                               return error_result(config::error());
                                           return tool.invoke(args, false);
                                       }});
        }
    } tm{manager};
    auto str = Json{{"type", "string"}};
    auto num = Json{{"type", "number"}};

    tm.register_tool(Tool{"ping", object_schema(), Json(), [](const Json&) {
                              return text_result("pong from pid " + std::to_string(GetCurrentProcessId()) +
                                                 ", bedrock-mcp " BEDROCK_MCP_VERSION);
                          }});

    tm.register_tool(Tool{"state", object_schema(), Json(), [](const Json&) -> Json {
                              HWND hwnd = find_game_window();
                              if (!hwnd)
                                  return error_result("game window not found");
                              RECT rc{};
                              GetClientRect(hwnd, &rc);
                              wchar_t title[256] = {};
                              GetWindowTextW(hwnd, title, 256);
                              char utf8[512] = {};
                              WideCharToMultiByte(CP_UTF8, 0, title, -1, utf8, sizeof(utf8), nullptr,
                                                  nullptr);
                              Json s{{"title", utf8},
                                     {"client_width", rc.right},
                                     {"client_height", rc.bottom},
                                     {"foreground", GetForegroundWindow() == hwnd},
                                     {"minimized", IsIconic(hwnd) != 0},
                                     {"feed_ready", input::feed_ready()}};
                              if (!config::error().empty())
                                  s["config_error"] = config::error();
                              if (!config::warnings().empty())
                                  s["config_warnings"] = config::warnings();
                              {
                                  std::lock_guard<std::mutex> lock(g_input_mutex);
                                  if (!g_input_error.empty())
                                      s["last_input_error"] = g_input_error;
                              }
                              return text_result(s.dump());
                          }});

    tm.register_tool(Tool{
        "screenshot", object_schema({{"width", num}, {"height", num}}), Json(),
        [](const Json& args) -> Json {
            int w = args.value("width", 1280);
            int h = args.value("height", 720);
            auto r = capture::screenshot(w, h);
            if (!r.ok)
                return error_result("screenshot: " + r.error);
            std::string map = "image " + std::to_string(r.width) + "x" + std::to_string(r.height) +
                              " of client " + std::to_string(r.client_width) + "x" +
                              std::to_string(r.client_height) + "; for move/click: client_x = round(image_x * " +
                              std::to_string(r.client_width) + " / " + std::to_string(r.width) +
                              "), client_y = round(image_y * " + std::to_string(r.client_height) + " / " +
                              std::to_string(r.height) + ")";
            return Json{{"content", Json::array({Json{{"type", "image"},
                                                      {"data", base64(r.png)},
                                                      {"mimeType", "image/png"}},
                                                 Json{{"type", "text"}, {"text", map}}})}};
        }});

    tm.register_tool(Tool{
        "key",
        object_schema({{"key", str},
                       {"action", Json{{"type", "string"},
                                       {"enum", Json::array({"press", "down", "up"})}}},
                       {"method", method_prop()}},
                      Json::array({"key"})),
        Json(),
        [](const Json& args) -> Json {
            std::string name = config::key_for(args.value("key", std::string()));
            if (!input::valid_key(name))
                return error_result(unknown_key(args.value("key", std::string())));
            input::KeyAction act = key_action(args);
            input::Method m = method_of(args);
            return enqueue_input([=] { input::send_key(name, act, m); });
        }});

    tm.register_tool(Tool{
        "hold_key",
        object_schema({{"key", str}, {"duration", num}, {"method", method_prop()}},
                      Json::array({"key", "duration"})),
        Json(),
        [](const Json& args) -> Json {
            std::string name = config::key_for(args.value("key", std::string()));
            if (!input::valid_key(name))
                return error_result(unknown_key(args.value("key", std::string())));
            input::Method m = method_of(args);
            int ms = args.value("duration", 0);
            if (ms < 1)
                ms = 1;
            if (ms > 10000)
                ms = 10000;
            return enqueue_input([=] {
                input::send_key(name, input::KeyAction::Down, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                input::send_key(name, input::KeyAction::Up, m);
            });
        }});

    tm.register_tool(Tool{"type", object_schema({{"text", str}, {"method", method_prop()}},
                                                Json::array({"text"})),
                          Json(),
                          [](const Json& args) -> Json {
                              std::string text = args.value("text", std::string());
                              input::Method m = method_of(args);
                              return enqueue_input([=] { input::type_text(text, m); });
                          }});

    tm.register_tool(Tool{
        "chat", object_schema({{"message", str}, {"method", method_prop()}},
                              Json::array({"message"})),
        Json(),
        [](const Json& args) -> Json {
            input::Method m = method_of(args);
            std::string msg = args.value("message", std::string());
            std::string chat_key = config::key_for("chat");
            return enqueue_input([=] {
                input::send_key(chat_key, input::KeyAction::Press, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                input::type_text(msg, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                input::send_key("enter", input::KeyAction::Press, m);
            });
        }});

    tm.register_tool(Tool{
        "click",
        object_schema({{"button", Json{{"type", "string"},
                                       {"enum", Json::array({"left", "right", "middle"})}}},
                       {"action", Json{{"type", "string"},
                                       {"enum", Json::array({"click", "down", "up"})}}},
                       {"method", method_prop()}}),
        Json(),
        [](const Json& args) -> Json {
            std::string b = args.value("button", "left");
            input::MouseButton button = b == "right"    ? input::MouseButton::Right
                                        : b == "middle" ? input::MouseButton::Middle
                                                        : input::MouseButton::Left;
            input::Method m = method_of(args);
            std::string a = args.value("action", "click");
            return enqueue_input([=] {
                if (a == "down")
                    input::mouse_button(button, input::KeyAction::Down, m);
                else if (a == "up")
                    input::mouse_button(button, input::KeyAction::Up, m);
                else
                {
                    // A button that goes down and up in the same instant is often
                    // missed by the game's UI; hold briefly so it registers.
                    input::mouse_button(button, input::KeyAction::Down, m);
                    std::this_thread::sleep_for(std::chrono::milliseconds(80));
                    input::mouse_button(button, input::KeyAction::Up, m);
                }
            });
        }});

    tm.register_tool(Tool{
        "move", object_schema({{"x", num}, {"y", num}, {"method", method_prop()}},
                              Json::array({"x", "y"})),
        Json(),
        [](const Json& args) -> Json {
            int x = args.value("x", 0), y = args.value("y", 0);
            input::Method m = method_of(args);
            return enqueue_input([=] { input::move_to(x, y, m); });
        }});

    tm.register_tool(Tool{
        "look",
        object_schema({{"dx", num}, {"dy", num}}, Json::array({"dx", "dy"})),
        Json(),
        [](const Json& args) -> Json {
            if (!input::feed_ready())
                return error_result("feed is not ready yet (see state); retry in a few seconds");
            int dx = args.value("dx", 0), dy = args.value("dy", 0);
            return enqueue_input([=] { input::move_relative(dx, dy); });
        }});

    tm.register_tool(Tool{"scroll", object_schema({{"amount", num}, {"method", method_prop()}},
                                                  Json::array({"amount"})),
                          Json(),
                          [](const Json& args) -> Json {
                              int amount = args.value("amount", 0);
                              input::Method m = method_of(args);
                              return enqueue_input([=] { input::scroll(amount, m); });
                          }});

    tm.register_tool(Tool{
        "batch",
        object_schema({{"actions", Json{{"type", "array"}, {"items", Json{{"type", "object"}}}}}},
                      Json::array({"actions"})),
        Json(),
        [](const Json& args) -> Json {
            Json actions = args.value("actions", Json::array());
            if (!actions.is_array() || actions.empty())
                return error_result("'actions' must be a non-empty array");
            for (std::size_t i = 0; i < actions.size(); ++i)
                if (std::string e = check_action(actions[i]); !e.empty())
                    return error_result("actions[" + std::to_string(i) + "] " + e + "; nothing in the batch ran");
            return enqueue_input([actions] {
                for (const auto& a : actions)
                    run_action(a.value("tool", std::string()), a);
            });
        }});

    tm.register_tool(Tool{"wait", object_schema({{"ms", num}}, Json::array({"ms"})), Json(),
                          [](const Json& args) -> Json {
                              int ms = args.value("ms", 0);
                              if (ms < 0 || ms > 10000)
                                  return error_result("ms must be between 0 and 10000");
                              if (ms > 0)
                                  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                              return text_result("ok");
                          }});

    tm.register_tool(Tool{
        "open_uri", object_schema({{"uri", str}}, Json::array({"uri"})), Json(),
        [](const Json& args) -> Json {
            return open_minecraft_uri(args.value("uri", std::string()));
        }});

    auto server_method = Json{{"type", "string"}, {"enum", Json::array({"oreui", "deeplink"})}};

    tm.register_tool(Tool{
        "add_server", object_schema({{"name", str}, {"host", str}, {"port", num}, {"method", server_method}},
                                    Json::array({"name", "host"})),
        Json(),
        [](const Json& args) -> Json {
            std::string host, error;
            int port = 0;
            if (!read_server_args(args, host, port, error))
                return error_result(error);
            std::string name = args.value("name", std::string());
            if (name.empty())
                return error_result("name is required");
            if (args.value("method", std::string("oreui")) == "deeplink")
                return open_minecraft_uri("minecraft://?addExternalServer=" + url_encode(name) + "|" +
                                          url_encode(host) + ":" + std::to_string(port));
            auto r = oreui::add_server(name, host, port);
            return r.ok ? text_result(r.text) : error_result(r.text);
        }});

    tm.register_tool(Tool{"server_list", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::servers();
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"join_server", object_schema({{"id", str}}, Json::array({"id"})), Json(),
                          [](const Json& args) -> Json {
                              const Json& id = args.value("id", Json(""));
                              auto r = oreui::join_server(id.is_string() ? id.get<std::string>() : id.dump());
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"screen_stack", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::screen_stack();
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"main_menu", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::main_menu();
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{
        "open_play_screen",
        object_schema({{"tab", Json{{"type", "string"}, {"enum", Json::array({"worlds", "servers", "realms", "friends"})}}}},
                      Json::array({"tab"})),
        Json(), [](const Json& args) -> Json {
            auto r = oreui::open_play(args.value("tab", std::string()));
            return r.ok ? text_result(r.text) : error_result(r.text);
        }});

    auto ui_json = [](const ui::Result& r) { return r.ok ? text_result(r.text) : error_result(r.text); };

    auto boolean = Json{{"type", "boolean"}};
    auto tristate = [](const Json& args, const char* key) {
        return args.contains(key) && args[key].is_boolean() ? (args[key].get<bool>() ? 1 : 0) : -1;
    };

    tm.register_tool(Tool{"ui_reload", object_schema({{"diff", boolean}}), Json(),
                          [ui_json](const Json& args) { return ui_json(ui::reload(args.value("diff", true))); }});

    tm.register_tool(Tool{"wait_for_screen",
                          object_schema({{"name", str}, {"leave", str}, {"timeout_ms", num}}), Json(),
                          [ui_json](const Json& args) {
                              return ui_json(ui::wait_for_screen(args.value("name", std::string()),
                                                                 args.value("leave", std::string()),
                                                                 args.value("timeout_ms", 10000)));
                          }});

    tm.register_tool(Tool{
        "ui_click",
        object_schema({{"name", str},
                       {"index", num},
                       {"button", Json{{"type", "string"}, {"enum", Json::array({"left", "right"})}}}},
                      Json::array({"name"})),
        Json(),
        [](const Json& args) -> Json {
            if (!input::feed_ready())
                return error_result("feed is not ready yet (see state); retry in a few seconds");
            ui::Target target = ui::find(args.value("name", std::string()), args.value("index", 0));
            if (!target.ok)
                return error_result(target.text);
            input::MouseButton button =
                args.value("button", std::string("left")) == "right" ? input::MouseButton::Right
                                                                      : input::MouseButton::Left;
            const int x = target.x, y = target.y;
            enqueue_input([=] {
                input::move_to(x, y, input::Method::Feed);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                input::mouse_button(button, input::KeyAction::Down, input::Method::Feed);
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                input::mouse_button(button, input::KeyAction::Up, input::Method::Feed);
            });
            return text_result(target.text);
        }});

    tm.register_tool(Tool{
        "ui_screenshot",
        object_schema({{"filter", str},
                       {"type", str},
                       {"max_depth", num},
                       {"limit", num},
                       {"width", num},
                       {"height", num}}),
        Json(),
        [](const Json& args) -> Json {
            ui::AnnotateOptions options;
            options.filter = args.value("filter", std::string());
            options.type = args.value("type", std::string());
            options.max_depth = args.value("max_depth", options.max_depth);
            options.limit = args.value("limit", options.limit);
            options.width = args.value("width", options.width);
            options.height = args.value("height", options.height);
            ui::Annotated a = ui::annotate(options);
            if (!a.shot.ok)
                return error_result("ui_screenshot: " + a.shot.error);
            std::string text = "image " + std::to_string(a.shot.width) + "x" + std::to_string(a.shot.height) +
                               " of client " + std::to_string(a.shot.client_width) + "x" +
                               std::to_string(a.shot.client_height) + "; legend rects are client pixels\n" +
                               a.legend;
            return Json{{"content", Json::array({Json{{"type", "image"},
                                                      {"data", base64(a.shot.png)},
                                                      {"mimeType", "image/png"}},
                                                 Json{{"type", "text"}, {"text", text}}})}};
        }});

    tm.register_tool(Tool{"ui_overlay", object_schema({{"panel", boolean}, {"inspector", boolean}}), Json(),
                          [ui_json, tristate](const Json& args) {
                              return ui_json(ui::overlay(tristate(args, "panel"), tristate(args, "inspector")));
                          }});

    tm.register_tool(Tool{"ui_auto_reload", object_schema({{"enabled", boolean}}), Json(),
                          [ui_json, tristate](const Json& args) {
                              return ui_json(ui::auto_reload(tristate(args, "enabled")));
                          }});

    auto packet_json = [](const packets::Result& r) { return r.ok ? text_result(r.text) : error_result(r.text); };

    auto flags_of = [](const Json& args, std::initializer_list<const char*> keys) {
        std::vector<std::pair<std::string, std::string>> flags;
        for (const char* key : keys)
        {
            if (!args.contains(key) || args[key].is_null())
                continue;
            std::string flag = key;
            for (char& c : flag)
                if (c == '_')
                    c = '-';
            const Json& value = args[key];
            flags.emplace_back(flag, value.is_string() ? value.get<std::string>() : value.dump());
        }
        return flags;
    };
    auto boolean_prop = Json{{"type", "boolean"}};
    auto dir_prop = Json{{"type", "string"}, {"enum", Json::array({"in", "out"})}};
    Json filter_props{{"name", str},   {"id", str},     {"dir", dir_prop}, {"failed", boolean_prop},
                      {"unread", boolean_prop}, {"from", num}, {"to", num}, {"reveal_secrets", boolean_prop}};

    tm.register_tool(Tool{"options_get",
                          object_schema({{"filter", str},
                                         {"limit", num},
                                         {"source", Json{{"type", "string"}, {"enum", Json::array({"live", "file"})}}}}),
                          Json(), [](const Json& args) -> Json {
                              const std::string filter = args.value("filter", std::string());
                              const int limit = args.value("limit", 300);
                              if (args.value("source", std::string("live")) == "live")
                              {
                                  auto live = options::live(filter, limit);
                                  if (live.ok)
                                      return text_result(live.text);
                                  auto file = options::get(filter, limit);
                                  return file.ok ? text_result("live options unavailable (" + live.text +
                                                               "); from the file instead:\n" + file.text)
                                                 : error_result(live.text + "; " + file.text);
                              }
                              auto r = options::get(filter, limit);
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"send_chat", object_schema({{"text", str}}, Json::array({"text"})), Json(),
                          [](const Json& args) -> Json {
                              auto r = chat::send(args.value("text", std::string()));
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"options_set", object_schema({{"key", str}, {"value", str}}, Json::array({"key", "value"})),
                          Json(), [](const Json& args) -> Json {
                              const Json& v = args.value("value", Json(""));
                              auto r = options::set(args.value("key", std::string()),
                                                    v.is_string() ? v.get<std::string>() : v.dump());
                              return r.ok ? text_result(r.text) : error_result(r.text);
                          }});

    tm.register_tool(Tool{"packet_capture",
                          object_schema({{"action", Json{{"type", "string"},
                                                         {"enum", Json::array({"status", "restart", "pause",
                                                                               "resume"})}}}}),
                          Json(), [packet_json](const Json& args) {
                              return packet_json(packets::capture(args.value("action", std::string("status"))));
                          }});

    tm.register_tool(Tool{"packet_info", object_schema(), Json(),
                          [packet_json](const Json&) { return packet_json(packets::run("info", {})); }});

    Json find_props = filter_props;
    find_props.update(Json{{"last", num}, {"limit", num}, {"fields", boolean_prop}, {"max_json", num}});
    tm.register_tool(Tool{"packet_find", object_schema(find_props), Json(), [packet_json, flags_of](const Json& args) {
                              return packet_json(packets::run(
                                  "find", flags_of(args, {"name", "id", "dir", "failed", "unread", "from", "to",
                                                          "last", "limit", "fields", "max_json", "reveal_secrets"})));
                          }});

    tm.register_tool(Tool{"packet_get",
                          object_schema({{"number", num}, {"max_hex", num}, {"client_fields", boolean_prop},
                                         {"reveal_secrets", boolean_prop}},
                                        Json::array({"number"})),
                          Json(), [packet_json, flags_of](const Json& args) {
                              auto flags = flags_of(args, {"max_hex", "reveal_secrets"});
                              const Json number = args.value("number", Json(0));
                              flags.emplace_back("n", number.dump());
                              packets::Result r = packets::run("get", flags);
                              if (r.ok && args.value("client_fields", true) && number.is_number_unsigned() &&
                                  r.text.find("fields_redacted") == std::string::npos)
                                  r.text += "\n" + packets::client_fields(number.get<unsigned long long>());
                              return packet_json(r);
                          }});

    Json wait_props = filter_props;
    wait_props.update(Json{{"after", num}, {"timeout_ms", num}, {"max_json", num}});
    tm.register_tool(Tool{"packet_wait", object_schema(wait_props), Json(), [packet_json, flags_of](const Json& args) {
                              auto flags = flags_of(args, {"name", "id", "dir", "failed", "unread", "after",
                                                           "max_json", "reveal_secrets"});
                              flags.emplace_back("timeout-ms",
                                                 std::to_string(std::clamp(args.value("timeout_ms", 10000), 0, 30000)));
                              return packet_json(packets::run("wait", flags));
                          }});

    Json session_props = filter_props;
    session_props.update(Json{{"action", Json{{"type", "string"}, {"enum", Json::array({"start", "stop"})}}},
                              {"session", str},
                              {"limit", num},
                              {"fields", boolean_prop},
                              {"max_json", num}});
    tm.register_tool(Tool{"packet_session", object_schema(session_props, Json::array({"action"})), Json(),
                          [packet_json, flags_of](const Json& args) {
                              const std::string session = args.value("session", std::string("default"));
                              if (args.value("action", std::string()) == "start")
                                  return packet_json(packets::session_start(session));
                              return packet_json(packets::session_stop(
                                  session, flags_of(args, {"name", "id", "dir", "failed", "unread", "limit",
                                                           "fields", "max_json", "reveal_secrets"})));
                          }});

    tm.register_tool(Tool{"packet_failures", object_schema(), Json(),
                          [packet_json](const Json&) { return packet_json(packets::run("failures", {})); }});

    tm.register_tool(Tool{"packet_packs",
                          object_schema({{"from", num}, {"to", num}, {"out", str}, {"download", boolean_prop}}), Json(),
                          [packet_json, flags_of](const Json& args) {
                              auto flags = flags_of(args, {"from", "to", "out", "download"});
                              if (!args.contains("out"))
                              {
                                  wchar_t base[MAX_PATH] = {};
                                  GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
                                  SYSTEMTIME t{};
                                  GetLocalTime(&t);
                                  char stamp[32];
                                  std::snprintf(stamp, sizeof(stamp), "%04u%02u%02u-%02u%02u%02u", t.wYear,
                                                t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
                                  char dir[MAX_PATH * 3] = {};
                                  WideCharToMultiByte(CP_UTF8, 0, base, -1, dir, sizeof(dir), nullptr, nullptr);
                                  flags.emplace_back("out", std::string(dir) + "\\BedrockMCP\\packs\\" + stamp);
                              }
                              return packet_json(packets::run("packs", flags));
                          }});

    tm.register_tool(Tool{"content_log", object_schema({{"lines", num}, {"filter", str}}), Json(),
                          [ui_json](const Json& args) {
                              return ui_json(ui::content_log(args.value("lines", 40),
                                                             args.value("filter", std::string())));
                          }});

    tm.register_tool(Tool{"ui_screen", object_schema(), Json(),
                          [ui_json](const Json&) { return ui_json(ui::screen()); }});

    tm.register_tool(Tool{
        "ui_tree",
        object_schema({{"filter", str},
                       {"max_depth", num},
                       {"limit", num},
                       {"include_hidden", Json{{"type", "boolean"}}}}),
        Json(),
        [ui_json](const Json& args) {
            ui::TreeOptions options;
            options.filter = args.value("filter", std::string());
            options.max_depth = args.value("max_depth", options.max_depth);
            options.limit = args.value("limit", options.limit);
            options.include_hidden = args.value("include_hidden", false);
            return ui_json(ui::tree(options));
        }});

    tm.register_tool(Tool{"ui_at", object_schema({{"x", num}, {"y", num}}, Json::array({"x", "y"})),
                          Json(), [ui_json](const Json& args) {
                              return ui_json(ui::at(args.value("x", 0), args.value("y", 0)));
                          }});

    auto ore_json = [](const oreui::Result& r) { return r.ok ? text_result(r.text) : error_result(r.text); };

    tm.register_tool(Tool{"ore_eval", object_schema({{"script", str}, {"view", str}}, Json::array({"script"})), Json(),
                          [ore_json](const Json& args) {
                              return ore_json(oreui::eval(args.value("script", std::string()),
                                                          args.value("view", std::string())));
                          }});

    tm.register_tool(Tool{"ore_tree", object_schema({{"filter", str}, {"limit", num}}), Json(),
                          [ore_json](const Json& args) -> Json {
                              RECT rc{};
                              if (HWND hwnd = find_game_window())
                                  GetClientRect(hwnd, &rc);
                              return ore_json(oreui::tree(args.value("filter", std::string()), args.value("limit", 150),
                                                          rc.right, rc.bottom));
                          }});

    tm.register_tool(Tool{
        "ore_click",
        object_schema({{"text", str},
                       {"selector", str},
                       {"index", num},
                       {"button", Json{{"type", "string"}, {"enum", Json::array({"left", "right"})}}}}),
        Json(),
        [](const Json& args) -> Json {
            if (!input::feed_ready())
                return error_result("feed is not ready yet (see state); retry in a few seconds");
            const std::string text = args.value("text", std::string());
            const std::string selector = args.value("selector", std::string());
            if (text.empty() && selector.empty())
                return error_result("text or selector is required");
            RECT rc{};
            if (HWND hwnd = find_game_window())
                GetClientRect(hwnd, &rc);
            oreui::Element target = oreui::find(text, selector, args.value("index", 0), rc.right, rc.bottom);
            if (!target.ok)
                return error_result(target.text);
            input::MouseButton button = args.value("button", std::string("left")) == "right" ? input::MouseButton::Right
                                                                                               : input::MouseButton::Left;
            const int x = target.x, y = target.y;
            enqueue_input([=] {
                input::move_to(x, y, input::Method::Feed);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                input::mouse_button(button, input::KeyAction::Down, input::Method::Feed);
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                input::mouse_button(button, input::KeyAction::Up, input::Method::Feed);
            });
            if (!target.field)
                return text_result("clicked " + target.text);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            oreui::Element focused = oreui::find(text, selector, args.value("index", 0), rc.right, rc.bottom, true);
            return text_result("clicked " + target.text +
                               (focused.ok ? "; the text field has focus, so 'type' writes into it"
                                           : "; could not focus the text field: " + focused.text));
        }});

    tm.register_tool(Tool{"ore_navigate", object_schema({{"route", str}, {"replace", boolean}}, Json::array({"route"})),
                          Json(), [ore_json](const Json& args) {
                              return ore_json(oreui::navigate(args.value("route", std::string()),
                                                              args.value("replace", false)));
                          }});

    tm.register_tool(Tool{"ore_command",
                          object_schema({{"group", str}, {"name", str}, {"args", Json{{"type", "array"}}}}), Json(),
                          [ore_json](const Json& args) {
                              return ore_json(oreui::command(args.value("group", std::string()),
                                                             args.value("name", std::string()),
                                                             args.value("args", Json::array()).dump()));
                          }});

    tm.register_tool(Tool{
        "connect_server", object_schema({{"host", str}, {"port", num}, {"method", server_method}}, Json::array({"host"})),
        Json(),
        [](const Json& args) -> Json {
            std::string host, error;
            int port = 0;
            if (!read_server_args(args, host, port, error))
                return error_result(error);
            if (args.value("method", std::string("oreui")) == "deeplink")
                return open_minecraft_uri("minecraft://connect/?serverUrl=" + url_encode(host) +
                                          "&serverPort=" + std::to_string(port));
            auto r = oreui::connect_server(host, port);
            return r.ok ? text_result(r.text) : error_result(r.text);
        }});
}

std::unordered_map<std::string, std::string> tool_descriptions()
{
    return {
        {"ping", "Check that the MCP server inside Minecraft is alive"},
        {"state", "Report window title, client size, focus state, and feed_ready. "
                  "feed_ready must be true before mouse (feed) works; it turns true a moment after "
                  "the game first runs MouseDevice::feed (the game decrypts it on first use)."},
        {"ui_reload", "Reload the legacy JSON UI definitions from the active resource packs, the same as "
                      "Ctrl+R in game (Conduit). Edit the pack's ui/*.json files first, then call this. "
                      "With 'diff' (default true) it lists visible controls that moved, resized, appeared "
                      "or disappeared, as client-pixel rects; content log lines written during the reload "
                      "(JSON UI errors) are appended. Ore UI screens are not affected. Saving a ui/*.json "
                      "file also reloads automatically, see ui_auto_reload."},
        {"wait_for_screen", "Wait until the active legacy JSON UI screen name contains 'name' (e.g. "
                            "'chest', 'inventory_screen') and/or no longer contains 'leave' (e.g. the screen "
                            "you just clicked away from). Ore UI screens and loading report the name 'none'. "
                            "'timeout_ms' defaults to 10000, max 30000. Returns the screen name."},
        {"ui_click", "Click a visible legacy JSON UI control by name: exact name first, then names "
                     "containing it; 'index' picks among several matches (default 0). Moves and clicks "
                     "with feed at the control's center, so it needs feed_ready, and returns the control, "
                     "its rect and path. Does not check whether another control covers that point."},
        {"ui_screenshot", "Screenshot with numbered colored boxes over visible legacy JSON UI controls and a "
                          "legend (number: path [type] rect in client pixels). Select with 'filter' (name "
                          "contains), 'type' (exact, e.g. button), 'max_depth' (default 64), 'limit' "
                          "(default 60, controls in tree order); 'width'/'height' as in screenshot."},
        {"ui_overlay", "Turn Conduit's in-game F3 diagnostics panel ('panel') and F5 hover inspector "
                       "('inspector') on or off; omit a field to keep it. A panel turned on here stays "
                       "visible without window focus, so it shows in screenshot. The inspector follows the "
                       "real mouse cursor and draws only while the game window has focus; use ui_at "
                       "instead when the game is in the background."},
        {"ui_auto_reload", "Report or set ('enabled') automatic JSON UI reload when a ui/*.json file under the "
                           "watched folders changes (default: the game's Users folder; config.json "
                           "ui_watch_dirs overrides it). Returns the last automatic reload result."},
        {"options_get", "Game options by save name (the keys of options.txt, e.g. gfx_viewdistance, "
                        "gfx_guiscale_offset, audio_main). 'source' live (default) reads the running game's option "
                        "registry: value, type, range, and 'shared' when the option follows another profile's value; "
                        "file reads options.txt, which also has keybinds (keyboard_type_0_key.*) that live does not "
                        "list. 'filter' keeps keys containing any comma-separated term; 'limit' lines (default 300)."},
        {"send_chat", "Send chat or run a command immediately, without opening the chat screen and without "
                      "focus: 'text' starting with '/' runs as a command (e.g. '/time set day'), anything else is "
                      "sent as a chat message. It calls the same functions the chat screen calls on Enter, from the "
                      "game's own tick, so it needs a world or server to be open. Exact builds 1.26.65.1, 1.26.70.3 and Preview "
                      "1.26.70.26; the keyboard-based 'chat' tool works on any build."},
        {"options_set", "Set a game option by save name in the running game and save options.txt. 'value' is "
                        "a string in the units options_get (source live) shows, which can differ from options.txt "
                        "(gfx_viewdistance is chunks live, blocks in the file): bool 0/1, an integer or number "
                        "inside the shown range (out-of-range values are refused), or text. Returns the value "
                        "before and after. Keybinds and per-input-mode options are not settable. Exact builds "
                        "1.26.65.1, 1.26.70.3 and Preview 1.26.70.26."},
        {"packet_capture", "The payload's own packet capture (ported from spyglass, no overlay): 'status' (default) "
                           "reports whether the hooks are installed, the capture file, packet and drop counts, "
                           "whether client reflection is available, and hook errors; 'restart' starts a new "
                           "capture and resets packet numbers to 1; 'pause' and 'resume' stop and continue "
                           "recording without losing the capture."},
        {"packet_info", "Summary of the live packet capture (the payload records every packet the game writes or "
                        "reads, including the in-process server's in a local world): packet count, packets the "
                        "client failed to decode, and counts per direction and packet type. Packet numbers in all "
                        "packet_* tools are capture order; 'in' means the game read it, 'out' means the game wrote "
                        "it. packet_capture with action 'restart' starts a new capture and resets the numbers."},
        {"packet_find", "List captured packets, oldest first: '#number +seconds dir Name id len' plus the "
                        "client's decode failure and reason, and fields decoded with gophertunnel as JSON. "
                        "Filters: 'name' (comma-separated substrings, e.g. 'Text,ResourcePack'), 'id' (e.g. "
                        "'9,0x0b'), 'dir' (in/out), 'failed' (client failed to decode), 'unread' (client left "
                        "bytes unread), 'from'/'to' packet numbers. 'last' N shows only the newest N matches; "
                        "'limit' (default 50); 'fields' (default true); 'max_json' chars per packet (default "
                        "800, 0 for all). Login, SubClientLogin and ServerToClientHandshake carry identity "
                        "tokens, so their fields are hidden unless 'reveal_secrets' is true."},
        {"packet_get", "One packet in full: gophertunnel fields as indented JSON, the client's error with call "
                       "stack when it failed to decode, a hex dump of the body without the varuint header "
                       "('max_hex' bytes, default 2048, 0 for all), and with 'client_fields' (default true) the "
                       "fields as the client itself decodes them through its reflection data (release 1.26.70 "
                       "only; registry-dependent packets need packet_eager_fields in config.json). Packets with "
                       "identity tokens (Login, SubClientLogin, ServerToClientHandshake) show only their header "
                       "unless 'reveal_secrets' is true; do not reveal them in a shared transcript."},
        {"packet_wait", "Wait until a packet matching the filters (as in packet_find) is captured after packet "
                        "'after' (default: the newest when the call starts) and return it. 'timeout_ms' default "
                        "10000, max 30000; on timeout the error says which number to pass as 'after' to keep "
                        "waiting without missing packets. Call it before the action that should trigger the "
                        "packet only if the action is queued first; otherwise pass 'after' from packet_info."},
        {"packet_session", "action 'start' marks the newest packet under 'session' (default 'default'); action "
                           "'stop' returns the packets captured since that mark, with the same filters and "
                           "options as packet_find, and forgets the mark. Use it around an action to see "
                           "exactly what it sent and received."},
        {"packet_failures", "Packets the client failed to decode, grouped by direction, packet and the client's "
                            "reason, with the first and last packet number of each group. Use packet_get on one "
                            "of them for the call stack and bytes."},
        {"packet_packs", "Rebuild the resource packs a server sent (ResourcePackDataInfo and ResourcePackChunkData "
                         "in the capture, optionally between 'from' and 'to') into zips and extracted folders "
                         "under 'out' (default %LOCALAPPDATA%\\BedrockMCP\\packs\\<time>). Uses the content key "
                         "from ResourcePacksInfo for encrypted packs (decryption is untested). Packs a server offers "
                         "by DownloadURL (CDN) never travel as packets; they are listed, and fetched from that URL "
                         "only with 'download' true (the URLs are signed and expire). The payload must be "
                         "injected before joining the server so the capture holds the transfer."},
        {"content_log", "Last 'lines' (default 40, max 500) lines of the game's newest content log "
                        "(%APPDATA%\\Minecraft Bedrock[ Preview]\\logs\\ContentLog*.txt), optionally only lines "
                        "containing 'filter' (e.g. '[UI]', 'error')."},
        {"ui_screen", "Name of the active legacy JSON UI screen with its control, binding and factory "
                      "counts (Conduit diagnostics). Fails on Ore UI screens; use ore_tree there."},
        {"ore_tree", "Visible elements of every open Ore UI view (index.html in menus, gameplay.html in a "
                     "world; the Play screen, server forms, settings and other HTML screens): tag, classes, text "
                     "or label, and rect in client pixels (x,y wxh, the same units as move/click), 'covered' when "
                     "another element is on top. 'filter' keeps elements whose text or classes contain it; 'limit' "
                     "lines per view (default 150). Legacy JSON UI screens (start_screen, hud_screen, pause "
                     "screen) are not here: use ui_tree for those."},
        {"ore_click", "Click a visible Ore UI element by 'text' (its own text, aria-label, placeholder or input "
                      "value; exact match first, then contains) or CSS 'selector', 'index' among matches (default "
                      "0). Clicks its center with feed, so it needs feed_ready. A mouse click does not focus Ore UI "
                      "text fields, so when the element is or holds an input the tool also focuses it; then 'type' "
                      "writes into it."},
        {"ore_eval", "Run JavaScript in every open Ore UI view whose URL contains 'view' (e.g. 'index.html', "
                     "'gameplay.html'; omit for all) and return each view's result as JSON. The script's completion "
                     "value is the result, so end it with an expression. 'engine' (Coherent) and "
                     "window.__commands__ (native command groups) are available. Runs synchronously on the game's "
                     "UI thread; promises are not awaited."},
        {"ore_navigate", "Push (or with 'replace', replace) an Ore UI route through the same router event the "
                         "UI uses, e.g. /play/all, /play/servers, /play/servers/add, /play/realms, "
                         "/oreui-settings. Prefer open_play_screen and main_menu for those flows."},
        {"ore_command", "Call a native Ore UI command: window.__commands__[group][name].callable(...args). Omit "
                        "'group' to list every group with its commands."},
        {"screen_stack", "Whether a world is loaded, the active legacy JSON UI screen, and the game's screen "
                         "stack from the Ore UI router (legacy screens appear as /__bedrock__/<name>). The router "
                         "answers only while an Ore UI route is showing."},
        {"main_menu", "Go back to the main menu without restarting: in a world it leaves the world (saving a "
                      "local world, like Save & Quit) and waits until it has unloaded, then shows the main menu; out "
                      "of a world it closes whatever screens are open. Returns when the main menu shows (the legacy "
                      "start_screen up to 1.26.65, the Ore UI /main-menu route from 1.26.70)."},
        {"open_play_screen", "Open a tab of the Play screen directly: 'worlds' (your worlds), 'servers' (saved and "
                             "featured servers), 'realms' or 'friends'. Works from any menu, not from inside a world "
                             "(call main_menu first)."},
        {"server_list", "Saved external servers (the Servers tab list) with id, name, message of the day and player "
                        "count. Use an id with join_server."},
        {"join_server", "Join a saved external server by its id from server_list, through the same function the "
                        "Servers tab's Join button calls. Not from inside a world (call main_menu first). "
                        "Asynchronous: wait, then check with screenshot or screen_stack."},
        {"ui_tree", "Control tree of the active legacy JSON UI screen: name [type], rect in client "
                    "pixels (x,y wxh, the same units as move/click), effective layer. 'filter' keeps "
                    "controls whose name contains it and prints their full path; 'max_depth' (default "
                    "64), 'limit' lines (default 400), 'include_hidden' (default false). Types are "
                    "known only for controls created after the payload was injected; call ui_reload "
                    "to rebuild them."},
        {"ui_at", "The topmost visible legacy JSON UI control at client point (x,y) (the same pixels "
                  "as move/click): name [type], rect, layer and the path from the screen root."},
        {"screenshot", "Capture the game's client area as a PNG, scaled to fit within width x height "
                       "(default 1280x720, keeps aspect, never upscales; use width:0,height:0 for full "
                       "size). Works without focus. The image is the client area (no title bar); the "
                       "result's text line gives the exact formula to map image coordinates to "
                       "move/click client coordinates."},
        {"key", "Press a key by name or configured action (e.g. 'forward','chat','w'; press/down/up). "
                "Keyboard uses PostMessage and works WITHOUT focus, in menus and in-world (movement). "
                "'left'/'right' are the strafe actions (a/d); use 'arrowleft'/'arrowright' for arrow keys. "
                "An unknown key name is an error, not a silent no-op. In menus, Escape and Backspace go back."},
        {"hold_key", "Hold a key down for 'duration' milliseconds (1-10000), then release it. 'key' is "
                     "a name or configured action (e.g. 'forward','sprint'). Runs as one queued task. "
                     "To hold several keys at once, use 'batch' instead."},
        {"type", "Type a Unicode string into the focused text field. Keyboard, works without window focus. "
                 "An Ore UI text field must be focused first: click it with ore_click, which focuses it."},
        {"chat", "Open chat, type a message and send it (keyboard, no focus needed)."},
        {"click", "Mouse button (left/right/middle; click/down/up). IMPORTANT: the game reads mouse "
                  "buttons via GameInput and IGNORES 'post' clicks - use method 'feed' for "
                  "clicks that register. The click lands at the last 'move' position. Needs feed_ready. "
                  "Input is applied asynchronously in FIFO order, so 'ok' means queued; after a click "
                  "that triggers a heavy transition, wait then re-check with screenshot/state, do not "
                  "retry."},
        {"move", "Move the mouse to client (x,y). Use method 'feed' to position without focus; the "
                 "next 'click' lands here. Needs feed_ready (see state)."},
        {"look", "Relative camera look for in-world (dx,dy) through feed. Works without focus. A local world "
                 "opens the pause menu when the window loses focus unless the option pause_menu_on_focus_lost "
                 "is 0. Needs feed_ready."},
        {"scroll", "Scroll the mouse wheel (positive up). Works for scrollable menus only; the "
                   "in-world hotbar does not respond, because the game reads the wheel via GameInput "
                   "which ignores injected scroll. Use number keys for hotbar slots."},
        {"wait", "Sleep for 'ms' milliseconds (0-10000; other values are an error)."},
        {"open_uri", "Open a raw minecraft: deep link through the shell. Deep links often fail to reach a "
                     "running game; prefer main_menu, open_play_screen, add_server and connect_server."},
        {"add_server", "Add an external server to the Servers tab list. 'port' defaults to 19132. The default "
                       "method 'oreui' calls the game's own add function in process and returns the refusal "
                       "reason (empty name, invalid address or port, already saved) or the new list; 'deeplink' "
                       "opens minecraft://?addExternalServer=name|host:port instead."},
        {"connect_server", "Join a server by address, skipping the menus. 'port' defaults to 19132. The default "
                           "method 'oreui' joins through the Servers tab's join function in process: it reuses a "
                           "saved entry named host:port, or adds one, joins and removes it again. Not from inside a "
                           "world (call main_menu first). 'deeplink' opens minecraft://connect/?serverUrl=host&"
                           "serverPort=port instead. The join is asynchronous: wait, then check with screenshot."},
        {"batch", "Run several input actions as one queued task, back to back with no HTTP round-trip "
                  "between them, for precise timing (double-tap to fly, holding two keys at once). "
                  "'actions' is an array of objects, each a 'tool' name plus that tool's args: "
                  "{\"tool\":\"key|type|click|move|look|scroll|wait\", ...}. Example (fly): [{\"tool\":"
                  "\"key\",\"key\":\"jump\",\"action\":\"down\"},{\"tool\":\"wait\",\"ms\":30},{\"tool\""
                  ":\"key\",\"key\":\"jump\",\"action\":\"up\"},{\"tool\":\"wait\",\"ms\":120},{\"tool\":"
                  "\"key\",\"key\":\"jump\",\"action\":\"down\"}]. Every action is checked before any runs "
                  "(unknown tool, missing or mistyped field, 'ms' outside 0-10000); the error names the action "
                  "index. Returns ok once queued."},
    };
}

DWORD WINAPI start_server(LPVOID)
{
    config::load();
    std::thread(input_worker).detach();
    input::init_feed(config::feed_signatures());
    ui::init();
    if (config::packet_capture())
        std::thread(packets::start, config::packet_eager_fields()).detach();
    options::init();
    chat::init();
    oreui::init();
    std::string mode = config::input_mode();
    input::set_default_method(mode == "postmessage" ? input::Method::Post : input::Method::Feed);

    auto* tools = new fastmcpp::tools::ToolManager();
    register_tools(*tools);

    auto handler = fastmcpp::mcp::make_mcp_handler("bedrock-mcp", BEDROCK_MCP_VERSION, *tools,
                                                   tool_descriptions());

    auto* server = new fastmcpp::server::StreamableHttpServerWrapper(
        handler, "127.0.0.1", config::port(), "/mcp", config::auth_token());
    // Refuse requests whose Host is not a loopback name and cross-site browser requests, so a web
    // page cannot reach the tools through DNS rebinding.
    fastmcpp::server::HostOriginGuardOptions guard;
    guard.mode = fastmcpp::server::HostOriginProtectionMode::Strict;
    server->set_host_origin_guard(guard);
    if (!server->start())
        config::log("failed to start the HTTP server on 127.0.0.1:" + std::to_string(config::port()));
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
        if (HANDLE thread = CreateThread(nullptr, 0, start_server, nullptr, 0, nullptr))
            CloseHandle(thread);
    }
    return TRUE;
}
