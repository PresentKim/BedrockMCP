#include "gamepad.hpp"

#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

#include "builds.hpp"
#include "config.hpp"
#include "minecraft/compatibility.hpp"

namespace gamepad {
namespace {

using builds::Gamepad;
using builds::kGamepad;

// Controller object, its queues and their events; docs/porting.md records how they were found.
constexpr std::size_t kControllerQueuesBegin = 0x08;
constexpr std::size_t kControllerQueuesEnd = 0x10;
constexpr std::size_t kControllerConnected = 0x20;
constexpr std::size_t kControllerId = 0x24;
constexpr std::size_t kQueueEvents = 0x08;
constexpr std::size_t kQueueHead = 0x79e8;
constexpr std::size_t kQueueTail = 0x79f0;
constexpr std::size_t kQueueSize = 0x79f8;
constexpr std::uint64_t kQueueCapacity = 600;
constexpr std::uint64_t kQueueEmpty = kQueueCapacity;
constexpr std::size_t kMaxQueues = 16;

enum class EventType : std::int32_t { Button = 0, Stick = 1, Trigger = 2, Connection = 5 };

constexpr std::int32_t kStickMoved = 1;
constexpr std::int32_t kStickReleased = 2;

struct Event {
    EventType type;
    std::int32_t id;
    union {
        std::uint8_t raw[0x28];
        struct {
            std::int32_t down;
            std::int32_t from_gamepad;
        } button;
        struct {
            std::int32_t state;
            float x;
            float y;
        } stick;
        struct {
            float value;
        } trigger;
    };
    std::int32_t controller;
};
static_assert(sizeof(Event) == 0x34);
static_assert(offsetof(Event, controller) == 0x30);
static_assert(kQueueEvents + kQueueCapacity * sizeof(Event) == kQueueHead);

struct Request {
    Event event;
    bool release = false;
    bool done = false;
    std::string error;
};

using PollFn = void (*)(void*);

PollFn g_poll = nullptr;
const std::uint8_t* g_enabled = nullptr;
std::uint8_t* const* const* g_controllers = nullptr;

std::mutex g_mutex;
std::condition_variable g_cv;
std::deque<std::shared_ptr<Request>> g_queue;
std::string g_status = "installing";
bool g_ready = false;

// Touched only by the input thread.
std::set<std::int32_t> g_held_buttons;
std::set<Side> g_held_sticks;
std::set<Side> g_held_triggers;

template <class T>
T& at(std::uint8_t* base, std::size_t offset)
{
    return *reinterpret_cast<T*>(base + offset);
}

void append(std::uint8_t* queue, const Event& event)
{
    auto& head = at<std::uint64_t>(queue, kQueueHead);
    auto& tail = at<std::uint64_t>(queue, kQueueTail);
    if (tail == kQueueEmpty)
    {
        head = tail = 0;
    }
    else
    {
        tail = (tail + 1) % kQueueCapacity;
        if (tail == head)
            head = (head + 1) % kQueueCapacity;
    }
    std::memcpy(queue + kQueueEvents + tail * sizeof(Event), &event, sizeof(event));
}

// The same writes the game makes when a device arrives on a controller that is not connected.
void connect(std::uint8_t* controller, std::uint8_t* queues_begin, std::uint8_t* queues_end)
{
    Event connected{};
    connected.type = EventType::Connection;
    connected.id = 1;
    connected.controller = at<std::int32_t>(controller, kControllerId);
    for (std::uint8_t* queue = queues_begin; queue != queues_end; queue += kQueueSize)
    {
        at<std::uint64_t>(queue, kQueueHead) = at<std::uint64_t>(queue, kQueueTail) = kQueueEmpty;
        append(queue, connected);
    }
    at<std::uint8_t>(controller, kControllerConnected) = 1;
}

std::string deliver(Event event, bool release)
{
    std::uint8_t* const* controllers = *g_controllers;
    std::uint8_t* controller = *g_enabled == 1 && controllers ? *controllers : nullptr;
    if (!controller)
        return "the game has not created its controllers yet";
    auto* const begin = at<std::uint8_t*>(controller, kControllerQueuesBegin);
    auto* const end = at<std::uint8_t*>(controller, kControllerQueuesEnd);
    const std::size_t bytes = static_cast<std::size_t>(end - begin);
    if (!begin || end <= begin || bytes % kQueueSize != 0 || bytes / kQueueSize > kMaxQueues)
        return "the controller event queues do not have the expected layout";
    event.controller = at<std::int32_t>(controller, kControllerId);
    for (std::uint8_t* queue = begin; queue != end; queue += kQueueSize)
        if (at<std::uint64_t>(queue, kQueueHead) > kQueueCapacity || at<std::uint64_t>(queue, kQueueTail) > kQueueCapacity)
            return "the controller event queues do not have the expected layout";
    if (!at<std::uint8_t>(controller, kControllerConnected))
    {
        if (release)
            return {};
        connect(controller, begin, end);
    }
    for (std::uint8_t* queue = begin; queue != end; queue += kQueueSize)
        append(queue, event);
    return {};
}

void on_poll(void* self)
{
    g_poll(self);
    std::lock_guard lock(g_mutex);
    if (g_queue.empty())
        return;
    for (const auto& request : g_queue)
    {
        request->error = deliver(request->event, request->release);
        request->done = true;
    }
    g_queue.clear();
    g_cv.notify_all();
}

std::shared_ptr<Request> enqueue(const Event& event, bool release)
{
    auto request = std::make_shared<Request>();
    request->event = event;
    request->release = release;
    std::lock_guard lock(g_mutex);
    if (!g_ready)
        throw std::runtime_error("gamepad input is not available: " + g_status);
    g_queue.push_back(request);
    return request;
}

void send(const Event& event, bool release)
{
    const auto request = enqueue(event, release);
    std::unique_lock lock(g_mutex);
    if (!g_cv.wait_for(lock, std::chrono::seconds(2), [&] { return request->done; }))
    {
        // A late release is still wanted; a late press would surprise the user.
        if (!request->release)
            std::erase(g_queue, request);
        throw std::runtime_error("the game did not poll for input within 2 seconds (it is loading or minimized)");
    }
    if (!request->error.empty())
        throw std::runtime_error(request->error);
}

Event button_event(std::int32_t id, bool down)
{
    Event event{};
    event.type = EventType::Button;
    event.id = id;
    event.button = {down ? 1 : 0, 1};
    return event;
}

Event stick_event(Side side, float x, float y)
{
    Event event{};
    event.type = EventType::Stick;
    event.id = static_cast<std::int32_t>(side);
    event.stick = {x == 0 && y == 0 ? kStickReleased : kStickMoved, x, y};
    return event;
}

Event trigger_event(Side side, float value)
{
    Event event{};
    event.type = EventType::Trigger;
    event.id = static_cast<std::int32_t>(side);
    event.trigger = {value};
    return event;
}

template <class T>
void track(std::set<T>& held, T control, bool down)
{
    if (down)
        held.insert(control);
    else
        held.erase(control);
}

void set_status(const std::string& status, bool ready = false)
{
    std::lock_guard lock(g_mutex);
    g_status = status;
    g_ready = ready;
}

bool matches(const Gamepad& build)
{
    using conduit::minecraft::matchesMainExecutableCode;
    return matchesMainExecutableCode(build.poll.rva, build.poll.prologue) &&
           matchesMainExecutableCode(build.enabled_check.rva, build.enabled_check.prologue) &&
           matchesMainExecutableCode(build.controllers_load.rva, build.controllers_load.prologue);
}

// The address a RIP-relative instruction refers to.
std::uintptr_t rip_target(std::uintptr_t base, const builds::Code& code, std::size_t displacement, std::size_t length)
{
    std::int32_t relative;
    std::memcpy(&relative, code.prologue.data() + displacement, sizeof(relative));
    return base + code.rva + length + relative;
}

void install_loop()
{
    const std::string version = builds::running_version();
    std::string how;
    const Gamepad* build = builds::select(kGamepad, version, matches, how);
    if (!build)
    {
        set_status("unsupported game build " + version + "; gamepad input exists only for " + builds::versions(kGamepad));
        return;
    }
    config::log("gamepad: " + how);
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    for (int attempt = 0; attempt < 600; ++attempt)
    {
        if (matches(*build))
        {
            g_enabled = reinterpret_cast<const std::uint8_t*>(rip_target(base, build->enabled_check, 2, 7));
            g_controllers =
                reinterpret_cast<std::uint8_t* const* const*>(rip_target(base, build->controllers_load, 3, 7));
            const MH_STATUS init = MH_Initialize();
            void* target = reinterpret_cast<void*>(base + build->poll.rva);
            if ((init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) ||
                MH_CreateHook(target, reinterpret_cast<void*>(&on_poll), reinterpret_cast<void**>(&g_poll)) != MH_OK ||
                MH_EnableHook(target) != MH_OK)
            {
                set_status("failed to hook the GameInput poll");
                return;
            }
            set_status("installed", true);
            return;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    set_status("the GameInput poll never matched its expected bytes");
}

} // namespace

void init()
{
    std::thread(install_loop).detach();
}

bool ready()
{
    std::lock_guard lock(g_mutex);
    return g_ready;
}

std::string status()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

void button(const std::string& name, bool down)
{
    const auto it = std::find(kButtons.begin(), kButtons.end(), name);
    if (it == kButtons.end())
        throw std::runtime_error("unknown gamepad button '" + name + "'");
    const auto id = static_cast<std::int32_t>(it - kButtons.begin());
    send(button_event(id, down), !down);
    track(g_held_buttons, id, down);
}

void stick(Side side, float x, float y)
{
    const bool held = x != 0 || y != 0;
    send(stick_event(side, x, y), !held);
    track(g_held_sticks, side, held);
}

void trigger(Side side, float value)
{
    send(trigger_event(side, value), value == 0);
    track(g_held_triggers, side, value != 0);
}

int release_all()
{
    const auto count = g_held_buttons.size() + g_held_sticks.size() + g_held_triggers.size();
    for (const std::int32_t id : g_held_buttons)
        enqueue(button_event(id, false), true);
    for (const Side side : g_held_sticks)
        enqueue(stick_event(side, 0, 0), true);
    for (const Side side : g_held_triggers)
        enqueue(trigger_event(side, 0), true);
    g_held_buttons.clear();
    g_held_sticks.clear();
    g_held_triggers.clear();
    return static_cast<int>(count);
}

} // namespace gamepad
