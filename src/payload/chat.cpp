#include "chat.hpp"

#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>

#include "minecraft/compatibility.hpp"
#include "builds.hpp"
#include "config.hpp"

namespace chat {
namespace {

using builds::Chat;
using builds::kChat;

constexpr std::size_t kModelClientInstance = 0x48;

using TickFn = std::uintptr_t (*)(void*, void*, void*, void*);
using SendChatFn = bool (*)(void*, const std::string*);
using RunCommandFn = bool (*)(const std::string*, void*);
using LocalPlayerFn = void* (*)(void*);

struct NonOwnerClientInstance {
    void* handle;
    void* control;
    void* instance;
};

struct Request {
    std::string text;
    bool done = false;
};

TickFn g_tick = nullptr;
std::size_t g_tick_model = 0;
std::uintptr_t g_model_vtable = 0;
std::size_t g_local_player_slot = 0;
SendChatFn g_send_chat = nullptr;
RunCommandFn g_run_command = nullptr;
std::string g_status = "installing";

std::mutex g_mutex;
std::condition_variable g_cv;
std::deque<std::shared_ptr<Request>> g_queue;

NonOwnerClientInstance client_of(void* model)
{
    NonOwnerClientInstance client{};
    std::memcpy(&client, static_cast<std::uint8_t*>(model) + kModelClientInstance, sizeof(client));
    return client;
}

bool can_send_from(void* model)
{
    if (g_model_vtable && *static_cast<std::uintptr_t*>(model) != g_model_vtable)
        return false;
    const NonOwnerClientInstance client = client_of(model);
    if (!client.handle || !*static_cast<const bool*>(client.handle) || !client.control || !client.instance)
        return false;
    const auto vtable = *static_cast<std::uint8_t**>(client.instance);
    return (*reinterpret_cast<LocalPlayerFn*>(vtable + g_local_player_slot))(client.instance) != nullptr;
}

void deliver(void* model, Request& request)
{
    if (request.text.rfind('/', 0) == 0)
    {
        NonOwnerClientInstance client = client_of(model);
        _InterlockedIncrement(reinterpret_cast<volatile long*>(static_cast<std::uint8_t*>(client.control) + 8));
        g_run_command(&request.text, &client);
    }
    else
    {
        g_send_chat(model, &request.text);
    }
}

std::uintptr_t on_tick(void* self, void* a, void* b, void* c)
{
    const std::uintptr_t result = g_tick(self, a, b, c);
    void* model = g_tick_model ? *reinterpret_cast<void**>(static_cast<std::uint8_t*>(self) + g_tick_model) : self;
    if (!model)
        return result;
    std::shared_ptr<Request> request;
    {
        std::lock_guard lock(g_mutex);
        if (g_queue.empty() || !can_send_from(model))
            return result;
        request = g_queue.front();
        g_queue.pop_front();
    }
    deliver(model, *request);
    {
        std::lock_guard lock(g_mutex);
        request->done = true;
    }
    g_cv.notify_all();
    return result;
}

void install_loop()
{
    const std::string version = builds::running_version();
    std::string how;
    const Chat* build = builds::select(kChat, version, [](const Chat& c) {
        return conduit::minecraft::matchesMainExecutableCode(c.tick.rva, c.tick.prologue) &&
               conduit::minecraft::matchesMainExecutableCode(c.send_chat.rva, c.send_chat.prologue) &&
               conduit::minecraft::matchesMainExecutableCode(c.run_command.rva, c.run_command.prologue);
    }, how);
    if (!build)
    {
        g_status = "unsupported game build " + version + "; direct chat exists only for " + builds::versions(kChat);
        return;
    }
    config::log("direct chat: " + how);
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    for (int attempt = 0; attempt < 600; ++attempt)
    {
        const bool ready = conduit::minecraft::matchesMainExecutableCode(build->tick.rva, build->tick.prologue) &&
                           conduit::minecraft::matchesMainExecutableCode(build->send_chat.rva, build->send_chat.prologue) &&
                           conduit::minecraft::matchesMainExecutableCode(build->run_command.rva, build->run_command.prologue);
        if (ready)
        {
            g_send_chat = reinterpret_cast<SendChatFn>(base + build->send_chat.rva);
            g_run_command = reinterpret_cast<RunCommandFn>(base + build->run_command.rva);
            g_tick_model = build->tick_model;
            g_model_vtable = build->model_vtable ? base + build->model_vtable : 0;
            g_local_player_slot = build->local_player_slot;
            MH_STATUS init = MH_Initialize();
            void* target = reinterpret_cast<void*>(base + build->tick.rva);
            if ((init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) ||
                MH_CreateHook(target, reinterpret_cast<void*>(&on_tick), reinterpret_cast<void**>(&g_tick)) != MH_OK ||
                MH_EnableHook(target) != MH_OK)
            {
                g_status = "failed to hook the screen model tick";
                return;
            }
            g_status = "installed";
            return;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    g_status = "the chat functions never matched their expected bytes";
}

} // namespace

void init()
{
    std::thread(install_loop).detach();
}

Result send(const std::string& text)
{
    if (!g_tick)
        return {false, "direct chat is not available: " + g_status};
    if (text.empty() || text.size() > 512)
        return {false, "text must be 1 to 512 bytes"};
    auto request = std::make_shared<Request>();
    request->text = text;
    std::unique_lock lock(g_mutex);
    g_queue.push_back(request);
    if (!g_cv.wait_for(lock, std::chrono::seconds(5), [&] { return request->done; }))
    {
        auto it = std::find(g_queue.begin(), g_queue.end(), request);
        if (it == g_queue.end())
            return {false, "the game took the text but did not finish within 5 seconds; it may have been sent"};
        g_queue.erase(it);
        return {false, "no screen ticked with a player in a world within 5 seconds (the game is loading, minimized, "
                       "or not in a world); nothing was sent"};
    }
    const bool command = text.rfind('/', 0) == 0;
    return {true, std::string(command ? "command submitted" : "chat submitted") +
                      "; the reply shows in chat (screenshot) and as CommandOutput or Text packets (packet_find)"};
}

std::string status()
{
    return g_status;
}

} // namespace chat
