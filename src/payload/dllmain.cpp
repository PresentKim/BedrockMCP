#include <windows.h>

#include <shellapi.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <vector>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "fastmcpp/mcp/handler.hpp"
#include "fastmcpp/server/streamable_http_server.hpp"
#include "fastmcpp/tools/manager.hpp"

#include "capture.hpp"
#include "config.hpp"
#include "cursor.hpp"
#include "game_window.hpp"
#include "gamepad.hpp"
#include "input.hpp"
#include "chat.hpp"
#include "options.hpp"
#include "oreui.hpp"
#include "packets.hpp"
#include "tool_args.hpp"
#include "tool_descriptions.hpp"
#include "ui.hpp"

#include "builds.hpp"
#include "minecraft/compatibility.hpp"

#ifndef BEDROCK_MCP_VERSION
#define BEDROCK_MCP_VERSION "dev"
#endif

namespace {

using fastmcpp::Json;
using tool_args::check_action;
using tool_args::document_schema;
using tool_args::is_input_tool;
using tool_args::url_encode;

Json text_result(const std::string& text)
{
    return Json{{"content", Json::array({Json{{"type", "text"}, {"text", text}}})}};
}

Json error_result(const std::string& text)
{
    return Json{{"content", Json::array({Json{{"type", "text"}, {"text", text}}})},
                {"isError", true}};
}

Json as_json(const bedrock::Result& r)
{
    return r.ok ? text_result(r.text) : error_result(r.text);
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

constexpr std::size_t kMaxQueuedInput = 64;

// The image content and coordinate note of a screenshot, or an error result.
Json screenshot_content(const capture::Options& options, std::string& note)
{
    auto r = capture::screenshot(options);
    if (!r.ok)
    {
        note = "screenshot: " + r.error;
        return Json();
    }
    const auto n = [](int v) { return std::to_string(v); };
    note = "image " + n(r.width) + "x" + n(r.height) + " (" + r.mime_type + ") of client " + n(r.client_width) +
           "x" + n(r.client_height);
    if (r.region_width != r.client_width || r.region_height != r.client_height)
        note += ", region " + n(r.region_x) + "," + n(r.region_y) + " " + n(r.region_width) + "x" +
                n(r.region_height);
    note += "; for move/click: client_x = " + (r.region_x ? n(r.region_x) + " + " : std::string()) +
            "round(image_x * " + n(r.region_width) + " / " + n(r.width) + "), client_y = " +
            (r.region_y ? n(r.region_y) + " + " : std::string()) + "round(image_y * " + n(r.region_height) + " / " +
            n(r.height) + ")";
    return Json{{"type", "image"}, {"data", base64(r.png)}, {"mimeType", r.mime_type}};
}

capture::Options screenshot_options(const Json& args)
{
    capture::Options o;
    o.max_width = args.value("width", o.max_width);
    o.max_height = args.value("height", o.max_height);
    o.jpeg = args.value("format", std::string("png")) == "jpeg";
    o.quality = args.value("quality", o.quality);
    if (const Json& region = args.value("region", Json()); region.is_object())
    {
        o.region_x = region.value("x", 0);
        o.region_y = region.value("y", 0);
        o.region_width = region.value("width", 0);
        o.region_height = region.value("height", 0);
    }
    return o;
}

// Queue an input task. By default the call returns at once with `text`. With 'wait' true it
// returns once the task has run; with 'screenshot_after_ms' it also waits that long after the
// task and attaches a screenshot (JPEG, 1280x720), so one call acts and shows the result.
Json enqueue_input(std::function<void()> task, const Json& args, const std::string& text = "ok")
{
    const int shot_ms = args.value("screenshot_after_ms", -1);
    const bool wait = args.value("wait", false) || shot_ms >= 0;
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> finished = done->get_future();
    std::size_t queued = 0;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        queued = g_input_queue.size();
        if (queued >= kMaxQueuedInput)
            return error_result("the input queue is full (" + std::to_string(queued) +
                                " tasks waiting); wait for them or call input_reset");
        g_input_queue.push_back([task = std::move(task), done] {
            struct Signal
            {
                std::shared_ptr<std::promise<void>> done;
                ~Signal() { done->set_value(); }
            } signal{done};
            task();
        });
    }
    g_input_cv.notify_one();
    if (!wait)
        return text_result(text + (queued ? " (queued behind " + std::to_string(queued) + " tasks)" : ""));
    if (finished.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
        return error_result("the input task did not finish within 30 seconds (" + std::to_string(queued) +
                            " tasks were ahead of it); it is still queued");
    std::string result = text;
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        if (!g_input_error.empty())
            result += " (last input error: " + g_input_error + ")";
    }
    if (shot_ms < 0)
        return text_result(result + " (done)");
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(shot_ms, 0, 5000)));
    capture::Options options;
    options.jpeg = true;
    std::string note;
    Json image = screenshot_content(options, note);
    Json content = Json::array({Json{{"type", "text"}, {"text", result + " (done)"}}});
    if (!image.is_null())
        content.push_back(std::move(image));
    content.push_back(Json{{"type", "text"}, {"text", note}});
    return Json{{"content", std::move(content)}};
}

// Replace the first text of a result, keeping any image enqueue_input attached.
Json with_text(Json result, const std::string& text)
{
    if (result.contains("content") && !result["content"].empty() && result["content"][0].value("type", "") == "text")
        result["content"][0]["text"] = text;
    return result;
}

void click_button(input::MouseButton button, input::Method method)
{
    // A button that goes down and up in the same instant is often missed by the game's UI;
    // hold briefly so it registers.
    input::mouse_button(button, input::KeyAction::Down, method);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    input::mouse_button(button, input::KeyAction::Up, method);
}

void click_at(int x, int y, input::MouseButton button)
{
    input::move_to(x, y, input::Method::Feed);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    click_button(button, input::Method::Feed);
}

input::MouseButton button_of(const Json& args)
{
    const std::string b = args.value("button", std::string("left"));
    return b == "right" ? input::MouseButton::Right : b == "middle" ? input::MouseButton::Middle : input::MouseButton::Left;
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

// "" when `key` (a name or configured action) is a key the input module can send.
std::string batch_key_error(const std::string& key)
{
    return input::valid_key(config::key_for(key)) ? std::string() : unknown_key(key);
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

gamepad::Side side_of(const Json& args, const char* key)
{
    return args.value(key, std::string()) == "right" ? gamepad::Side::Right : gamepad::Side::Left;
}

void gamepad_action(const Json& args)
{
    if (args.contains("stick"))
        gamepad::stick(side_of(args, "stick"), args.value("x", 0.0f), args.value("y", 0.0f));
    else if (args.contains("trigger"))
        gamepad::trigger(side_of(args, "trigger"), args.value("value", 0.0f));
    else
    {
        const std::string button = args.value("button", std::string());
        const input::KeyAction action = key_action(args);
        if (action != input::KeyAction::Up)
            gamepad::button(button, true);
        if (action == input::KeyAction::Press)
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
        if (action != input::KeyAction::Down)
            gamepad::button(button, false);
    }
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
    else if (tool == "gamepad")
        gamepad_action(a);
    else if (tool == "click")
    {
        const input::MouseButton button = button_of(a);
        const std::string act = a.value("action", "click");
        if (act == "down")
            input::mouse_button(button, input::KeyAction::Down, m);
        else if (act == "up")
            input::mouse_button(button, input::KeyAction::Up, m);
        else
            click_button(button, m);
    }
}

std::string game_build()
{
    const std::string version = builds::running_version();
    return conduit::minecraft::runningCompatibility() ? version : version + " (no Conduit profile)";
}

// One place that says which parts work on this build and why the others do not.
Json health()
{
    Json h{{"version", BEDROCK_MCP_VERSION},
           {"pid", GetCurrentProcessId()},
           {"edition", config::preview() ? "preview" : "release"},
           {"game_build", game_build()},
           {"window", find_game_window() != nullptr}};
    auto part = [](bool ready, const std::string& detail) {
        return Json{{"ready", ready}, {"detail", detail}};
    };
    const ui::Result json_ui = ui::status();
    const packets::Result capture_status = packets::capture("status");
    const std::string packets_line = capture_status.text.substr(0, capture_status.text.find('\n'));
    h["parts"] = Json{
        {"mouse_feed", part(input::feed_ready(), input::feed_ready() ? "MouseDevice::feed found"
                                                                      : "waiting for the game to run MouseDevice::feed; "
                                                                        "mouse tools need it")},
        {"gamepad", part(gamepad::ready(), gamepad::status())},
        {"json_ui", part(json_ui.ok, json_ui.text)},
        {"live_options", part(options::status() == "installed", options::status())},
        {"direct_chat", part(chat::status() == "installed", chat::status())},
        {"ore_ui", part(oreui::status() == "installed", oreui::status())},
        {"packet_capture", part(capture_status.ok, packets_line)},
    };
    if (!config::error().empty())
        h["config_error"] = config::error();
    if (!config::warnings().empty())
        h["config_warnings"] = config::warnings();
    {
        std::lock_guard<std::mutex> lock(g_input_mutex);
        h["input_queue"] = g_input_queue.size();
        if (!g_input_error.empty())
            h["last_input_error"] = g_input_error;
    }
    std::string text = "bedrock-mcp " BEDROCK_MCP_VERSION ", " + h["edition"].get<std::string>() + " " +
                       h["game_build"].get<std::string>() + ", pid " + std::to_string(GetCurrentProcessId()) + "\n";
    for (const auto& [name, p] : h["parts"].items())
        text += (p["ready"].get<bool>() ? "ready     " : "NOT READY ") + name + ": " + p["detail"].get<std::string>() + "\n";
    if (h.contains("config_error"))
        text += "config error: " + config::error() + "\n";
    for (const auto& w : config::warnings())
        text += "config warning: " + w + "\n";
    if (h.contains("last_input_error"))
        text += "last input error: " + h["last_input_error"].get<std::string>() + "\n";
    text.pop_back();
    Json result = text_result(text);
    result["structuredContent"] = h;
    return result;
}

// Calls that can block an HTTP worker for seconds. The server has at least 8 workers; keeping a
// few free means a burst of waits cannot make ping, health or input_reset time out.
constexpr int kMaxBlockingCalls = 5;
std::atomic<int> g_blocking_calls{0};

bool blocks(const std::string& tool, const Json& args)
{
    if (tool == "wait" || tool == "wait_for_screen" || tool == "packet_wait")
        return true;
    return is_input_tool(tool) && args.is_object() &&
           (args.value("wait", false) || args.contains("screenshot_after_ms"));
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
            Json schema = document_schema(name, tool.input_schema());
            if (name == "ping" || name == "state" || name == "health")
            {
                manager.register_tool(Tool{name, schema, tool.output_schema(),
                                           [tool](const Json& args) { return tool.invoke(args, false); }});
                return;
            }
            manager.register_tool(Tool{name, schema, tool.output_schema(), [tool, name](const Json& args) {
                                           if (!config::error().empty())
                                               return error_result(config::error());
                                           if (!blocks(name, args))
                                               return tool.invoke(args, false);
                                           if (g_blocking_calls.fetch_add(1) >= kMaxBlockingCalls)
                                           {
                                               g_blocking_calls.fetch_sub(1);
                                               return error_result(
                                                   "too many calls are already waiting (" +
                                                   std::to_string(kMaxBlockingCalls) +
                                                   "); retry when one returns, or call without wait");
                                           }
                                           struct Release
                                           {
                                               ~Release() { g_blocking_calls.fetch_sub(1); }
                                           } release;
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
                                     {"feed_ready", input::feed_ready()},
                                     {"gamepad_ready", gamepad::ready()}};
                              if (!config::error().empty())
                                  s["config_error"] = config::error();
                              if (!config::warnings().empty())
                                  s["config_warnings"] = config::warnings();
                              {
                                  std::lock_guard<std::mutex> lock(g_input_mutex);
                                  if (!g_input_error.empty())
                                      s["last_input_error"] = g_input_error;
                              }
                              Json result = text_result(s.dump());
                              result["structuredContent"] = s;
                              return result;
                          }});

    tm.register_tool(Tool{"health", object_schema(), Json(), [](const Json&) { return health(); }});

    tm.register_tool(Tool{"input_reset", object_schema(), Json(), [](const Json&) -> Json {
                              std::size_t dropped = 0;
                              {
                                  std::lock_guard<std::mutex> lock(g_input_mutex);
                                  dropped = g_input_queue.size();
                                  g_input_queue.clear();
                                  g_input_error.clear();
                              }
                              // Release on the input thread, after whatever task is running now.
                              auto released = std::make_shared<std::promise<int>>();
                              std::future<int> count = released->get_future();
                              {
                                  std::lock_guard<std::mutex> lock(g_input_mutex);
                                  g_input_queue.push_back([released] {
                                      released->set_value(input::release_all() + gamepad::release_all());
                                  });
                              }
                              g_input_cv.notify_one();
                              if (count.wait_for(std::chrono::seconds(15)) != std::future_status::ready)
                                  return error_result("dropped " + std::to_string(dropped) +
                                                      " queued tasks, but the running task did not finish within 15 "
                                                      "seconds; call input_reset again");
                              return text_result("dropped " + std::to_string(dropped) + " queued tasks and released " +
                                                 std::to_string(count.get()) + " held keys, buttons, sticks or triggers");
                          }});

    tm.register_tool(Tool{
        "screenshot",
        object_schema({{"width", num},
                       {"height", num},
                       {"format", Json{{"type", "string"}, {"enum", Json::array({"png", "jpeg"})}}},
                       {"quality", num},
                       {"region", Json{{"type", "object"},
                                       {"properties", {{"x", num}, {"y", num}, {"width", num}, {"height", num}}},
                                       {"required", Json::array({"x", "y", "width", "height"})}}}}),
        Json(),
        [](const Json& args) -> Json {
            std::string note;
            Json image = screenshot_content(screenshot_options(args), note);
            if (image.is_null())
                return error_result(note);
            return Json{{"content", Json::array({std::move(image), Json{{"type", "text"}, {"text", note}}})}};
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
            return enqueue_input([=] { input::send_key(name, act, m); }, args);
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
            if (ms < 1 || ms > 10000)
                return error_result("duration must be between 1 and 10000 ms");
            return enqueue_input([=] {
                input::send_key(name, input::KeyAction::Down, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                input::send_key(name, input::KeyAction::Up, m);
            }, args);
        }});

    tm.register_tool(Tool{"type", object_schema({{"text", str}, {"method", method_prop()}},
                                                Json::array({"text"})),
                          Json(),
                          [](const Json& args) -> Json {
                              std::string text = args.value("text", std::string());
                              input::Method m = method_of(args);
                              return enqueue_input([=] { input::type_text(text, m); }, args);
                          }});

    tm.register_tool(Tool{
        "chat",
        object_schema({{"message", str},
                       {"via", Json{{"type", "string"}, {"enum", Json::array({"auto", "direct", "keyboard"})}}},
                       {"method", method_prop()}},
                      Json::array({"message"})),
        Json(),
        [](const Json& args) -> Json {
            input::Method m = method_of(args);
            std::string msg = args.value("message", std::string());
            const std::string via = args.value("via", std::string("auto"));
            std::string direct_error;
            if (via != "keyboard")
            {
                chat::Result r = chat::send(msg);
                if (r.ok || via == "direct")
                    return r.ok ? text_result(r.text + " (direct)") : error_result(r.text);
                direct_error = r.text;
            }
            std::string chat_key = config::key_for("chat");
            Json queued = enqueue_input([=] {
                input::send_key(chat_key, input::KeyAction::Press, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                input::type_text(msg, m);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                input::send_key("enter", input::KeyAction::Press, m);
            }, args, "typed into the chat screen");
            return direct_error.empty() || queued.value("isError", false)
                       ? queued
                       : with_text(queued, "typed into the chat screen (direct chat unavailable: " + direct_error + ")");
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
            const input::MouseButton button = button_of(args);
            input::Method m = method_of(args);
            std::string a = args.value("action", "click");
            return enqueue_input([=] {
                if (a == "down")
                    input::mouse_button(button, input::KeyAction::Down, m);
                else if (a == "up")
                    input::mouse_button(button, input::KeyAction::Up, m);
                else
                    click_button(button, m);
            }, args);
        }});

    tm.register_tool(Tool{
        "move", object_schema({{"x", num}, {"y", num}, {"method", method_prop()}},
                              Json::array({"x", "y"})),
        Json(),
        [](const Json& args) -> Json {
            int x = args.value("x", 0), y = args.value("y", 0);
            input::Method m = method_of(args);
            return enqueue_input([=] { input::move_to(x, y, m); }, args);
        }});

    tm.register_tool(Tool{
        "look",
        object_schema({{"dx", num}, {"dy", num}}, Json::array({"dx", "dy"})),
        Json(),
        [](const Json& args) -> Json {
            if (!input::feed_ready())
                return error_result("feed is not ready yet (see state); retry in a few seconds");
            int dx = args.value("dx", 0), dy = args.value("dy", 0);
            return enqueue_input([=] { input::move_relative(dx, dy); }, args);
        }});

    tm.register_tool(Tool{"scroll", object_schema({{"amount", num}, {"method", method_prop()}},
                                                  Json::array({"amount"})),
                          Json(),
                          [](const Json& args) -> Json {
                              int amount = args.value("amount", 0);
                              input::Method m = method_of(args);
                              return enqueue_input([=] { input::scroll(amount, m); }, args);
                          }});

    const Json side{{"type", "string"}, {"enum", Json::array({"left", "right"})}};
    const Json axis{{"type", "number"}, {"minimum", -1}, {"maximum", 1}};
    Json stick = side, trigger = side, stick_x = axis, stick_y = axis;
    stick["description"] = "Stick to move to 'x','y'; it stays there until set again, and 0,0 releases it";
    trigger["description"] = "Trigger to set to 'value'; it stays there until set again, and 0 releases it";
    stick_x["description"] = "Stick position, -1 left to 1 right";
    stick_y["description"] = "Stick position, -1 down to 1 up";
    tm.register_tool(Tool{
        "gamepad",
        object_schema({{"button", Json{{"type", "string"}, {"enum", gamepad::kButtons}}},
                       {"action", Json{{"type", "string"},
                                       {"enum", Json::array({"press", "down", "up"})},
                                       {"description", "For 'button': press (default, held 80 ms), down or up"}}},
                       {"stick", stick},
                       {"x", stick_x},
                       {"y", stick_y},
                       {"trigger", trigger},
                       {"value", Json{{"type", "number"},
                                      {"minimum", 0},
                                      {"maximum", 1},
                                      {"description", "Trigger position, 0 released to 1 fully pulled"}}}}),
        Json(),
        [](const Json& args) -> Json {
            Json action = args;
            action["tool"] = "gamepad";
            if (std::string e = check_action(action, batch_key_error); !e.empty())
                return error_result("gamepad " + e);
            if (!gamepad::ready())
                return error_result("gamepad input is not available: " + gamepad::status());
            return enqueue_input([action] { gamepad_action(action); }, args);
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
            {
                std::string e = check_action(actions[i], batch_key_error);
                if (e.empty() && actions[i]["tool"] == "gamepad" && !gamepad::ready())
                    e = "cannot run, gamepad input is not available: " + gamepad::status();
                if (!e.empty())
                    return error_result("actions[" + std::to_string(i) + "] " + e + "; nothing in the batch ran");
            }
            return enqueue_input([actions] {
                try
                {
                    for (const auto& a : actions)
                        run_action(a.value("tool", std::string()), a);
                }
                catch (...)
                {
                    gamepad::release_all();
                    throw;
                }
            }, args);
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
            return as_json(r);
        }});

    tm.register_tool(Tool{"server_list", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::servers();
                              return as_json(r);
                          }});

    tm.register_tool(Tool{"join_server", object_schema({{"id", str}}, Json::array({"id"})), Json(),
                          [](const Json& args) -> Json {
                              const Json& id = args.value("id", Json(""));
                              auto r = oreui::join_server(id.is_string() ? id.get<std::string>() : id.dump());
                              return as_json(r);
                          }});

    tm.register_tool(Tool{"screen_stack", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::screen_stack();
                              return as_json(r);
                          }});

    tm.register_tool(Tool{"main_menu", object_schema(), Json(), [](const Json&) -> Json {
                              auto r = oreui::main_menu();
                              return as_json(r);
                          }});

    tm.register_tool(Tool{
        "open_play_screen",
        object_schema({{"tab", Json{{"type", "string"}, {"enum", Json::array({"worlds", "servers", "realms", "friends"})}}}},
                      Json::array({"tab"})),
        Json(), [](const Json& args) -> Json {
            auto r = oreui::open_play(args.value("tab", std::string()));
            return as_json(r);
        }});

    auto ui_json = [](const ui::Result& r) { return as_json(r); };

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
            const input::MouseButton button = button_of(args);
            const int x = target.x, y = target.y;
            return enqueue_input([=] { click_at(x, y, button); }, args, target.text);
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

    auto packet_json = [](const packets::Result& r) { return as_json(r); };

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
                              return as_json(r);
                          }});

    tm.register_tool(Tool{"send_chat", object_schema({{"text", str}}, Json::array({"text"})), Json(),
                          [](const Json& args) -> Json {
                              auto r = chat::send(args.value("text", std::string()));
                              return as_json(r);
                          }});

    tm.register_tool(Tool{"options_set", object_schema({{"key", str}, {"value", str}}, Json::array({"key", "value"})),
                          Json(), [](const Json& args) -> Json {
                              const Json& v = args.value("value", Json(""));
                              auto r = options::set(args.value("key", std::string()),
                                                    v.is_string() ? v.get<std::string>() : v.dump());
                              return as_json(r);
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

    tm.register_tool(Tool{"chat_log", object_schema({{"after", num}, {"last", num}}), Json(),
                          [packet_json, flags_of](const Json& args) {
                              auto flags = flags_of(args, {"after"});
                              flags.emplace_back("last", std::to_string(args.value("last", 30)));
                              return packet_json(packets::run("chat", flags));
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

    auto ore_json = [](const oreui::Result& r) { return as_json(r); };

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
            const input::MouseButton button = button_of(args);
            const int x = target.x, y = target.y;
            Json queued = enqueue_input([=] { click_at(x, y, button); }, args, "clicked " + target.text);
            if (!target.field || queued.value("isError", false))
                return queued;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            oreui::Element focused = oreui::find(text, selector, args.value("index", 0), rc.right, rc.bottom, true);
            return with_text(queued, "clicked " + target.text +
                                         (focused.ok ? "; the text field has focus, so 'type' writes into it"
                                                     : "; could not focus the text field: " + focused.text));
        }});

    tm.register_tool(Tool{
        "click_text",
        object_schema({{"text", str},
                       {"index", num},
                       {"button", Json{{"type", "string"}, {"enum", Json::array({"left", "right"})}}}},
                      Json::array({"text"})),
        Json(),
        [](const Json& args) -> Json {
            if (!input::feed_ready())
                return error_result("feed is not ready yet (see state); retry in a few seconds");
            const std::string text = args.value("text", std::string());
            if (text.empty())
                return error_result("text is required");
            const int index = args.value("index", 0);
            RECT rc{};
            if (HWND hwnd = find_game_window())
                GetClientRect(hwnd, &rc);
            const input::MouseButton button = button_of(args);
            oreui::Element element = oreui::find(text, "", index, rc.right, rc.bottom);
            if (element.ok)
            {
                const int x = element.x, y = element.y;
                return enqueue_input([=] { click_at(x, y, button); }, args, "clicked Ore UI " + element.text);
            }
            ui::Target control = ui::find(text, index);
            if (control.ok)
            {
                const int x = control.x, y = control.y;
                return enqueue_input([=] { click_at(x, y, button); }, args, "clicked JSON UI " + control.text);
            }
            return error_result("nothing to click: Ore UI: " + element.text + "; JSON UI: " + control.text);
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
            return as_json(r);
        }});
}

DWORD WINAPI start_server(LPVOID)
{
    config::load();
    std::thread(input_worker).detach();
    input::init_feed(config::feed_signatures());
    cursor::init();
    gamepad::init();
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
