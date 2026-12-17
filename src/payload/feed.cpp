#include "feed.hpp"

#include <windows.h>

#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <MinHook.h>

#include "config.hpp"
#include "game_window.hpp"
#include "mouse_filter.hpp"
#include "sigscan.hpp"

namespace feed {
namespace {

// void MouseDevice::feed(this, buttonId, buttonData, x, y, dx, dy, forceMotionless) up to 1.26.65;
// 1.26.70 adds an int before forceMotionless. Passing 0 for both reproduces the same event on either.
using FeedFn = void (*)(void*, int, int, int, int, int, int, int, int);

FeedFn g_original = nullptr;

// buttonId the game's own wheel events use; buttonData then carries the signed delta
// (WHEEL_DELTA per notch, positive away from the user).
constexpr int kWheelButton = 4;
std::atomic<bool> g_hooked{false};
std::atomic<void*> g_self{nullptr};
std::atomic<int> g_x{0};
std::atomic<int> g_y{0};
std::vector<std::string> g_signatures;

std::mutex g_filter_mutex;
MouseFilter g_filter;

bool accepts(const MouseFilter::Event& event)
{
    std::lock_guard lock(g_filter_mutex);
    return g_filter.accepts(event, game_has_focus(), MouseFilter::Clock::now());
}

// Callers set only the low 8 bits of buttonId and buttonData and the low 16 bits of the coordinates.
void detour(void* self, int button, int data, int x, int y, int dx, int dy, int g, int h)
{
    void* unknown = nullptr;
    g_self.compare_exchange_strong(unknown, self);
    const MouseFilter::Event event{static_cast<std::uint8_t>(button), static_cast<std::uint8_t>(data),
                                   static_cast<std::int16_t>(x),      static_cast<std::int16_t>(y),
                                   static_cast<std::int16_t>(dx),     static_cast<std::int16_t>(dy)};
    if (accepts(event))
        g_original(self, button, data, x, y, dx, dy, g, h);
}

// The game passes a static MouseDevice to feed: callers load it with
// `lea rcx, [rip+disp]` shortly before `call feed`. Take the address most callers use.
void* find_static_instance(uint8_t* feed_addr)
{
    HMODULE mod = GetModuleHandleA("Minecraft.Windows.exe");
    MODULEINFO info{};
    if (!mod || !GetModuleInformation(GetCurrentProcess(), mod, &info, sizeof(info)))
        return nullptr;
    auto* base = static_cast<uint8_t*>(info.lpBaseOfDll);
    size_t size = info.SizeOfImage;
    std::map<uint8_t*, int> votes;
    for (size_t i = 0x40; i + 5 <= size; ++i)
    {
        if (base[i] != 0xE8)
            continue;
        int32_t rel;
        std::memcpy(&rel, base + i + 1, 4);
        if (base + i + 5 + rel != feed_addr)
            continue;
        for (size_t j = i - 7; j >= i - 0x40; --j)
        {
            if (base[j] == 0x48 && base[j + 1] == 0x8D && base[j + 2] == 0x0D)
            {
                int32_t disp;
                std::memcpy(&disp, base + j + 3, 4);
                uint8_t* target = base + j + 7 + disp;
                if (target >= base && target < base + size)
                    ++votes[target];
                break;
            }
        }
    }
    void* best = nullptr;
    int best_votes = 0;
    for (auto& [target, count] : votes)
    {
        if (count > best_votes)
        {
            best = target;
            best_votes = count;
        }
    }
    return best;
}

constexpr size_t kPatchedPrologue = 16;

// Another tool (spyglass) may already have replaced feed's first bytes with a jump.
uint8_t* find_patched_feed(const std::string& signature)
{
    size_t pos = 0;
    for (size_t token = 0; token < kPatchedPrologue && pos != std::string::npos; ++token)
        pos = signature.find_first_not_of(' ', signature.find(' ', pos));
    if (pos == std::string::npos)
        return nullptr;
    uint8_t* tail = find_pattern("Minecraft.Windows.exe", signature.c_str() + pos);
    if (!tail)
        return nullptr;
    uint8_t* start = tail - kPatchedPrologue;
    const bool jumps = start[0] == 0xE9 || (start[0] == 0xFF && start[1] == 0x25);
    return jumps ? start : nullptr;
}

bool install_filter(uint8_t* addr)
{
    const MH_STATUS init = MH_Initialize();
    return (init == MH_OK || init == MH_ERROR_ALREADY_INITIALIZED) &&
           MH_CreateHook(addr, reinterpret_cast<void*>(&detour), reinterpret_cast<void**>(&g_original)) == MH_OK &&
           MH_EnableHook(addr) == MH_OK;
}

bool try_hook()
{
    uint8_t* addr = nullptr;
    for (const auto& signature : g_signatures)
    {
        addr = find_pattern("Minecraft.Windows.exe", signature.c_str());
        if (!addr)
            addr = find_patched_feed(signature);
        if (addr)
            break;
    }
    if (!addr)
        return false;
    void* instance = find_static_instance(addr);
    void* expected = nullptr;
    if (instance)
        g_self.compare_exchange_strong(expected, instance);
    if (!install_filter(addr))
    {
        if (!instance)
            return false;
        config::log("feed: failed to hook MouseDevice::feed; the game takes the real mouse without focus");
        g_original = reinterpret_cast<FeedFn>(addr);
    }
    g_hooked.store(true);
    return true;
}

void* resolve_self()
{
    return g_self.load();
}

} // namespace

void init(const std::vector<std::string>& signatures)
{
    g_signatures.clear();
    for (const auto& signature : signatures)
        if (!signature.empty())
            g_signatures.push_back(signature);
    if (g_signatures.empty())
        return;
    // The game lazily decrypts MouseDevice::feed when it first runs, so the
    // signature is absent at startup. Retry in the background until it appears,
    // then resolve the static MouseDevice its callers pass in.
    std::thread([] {
        for (int i = 0; i < 1200 && !g_hooked.load(); ++i)
        {
            if (try_hook())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }).detach();
}

void expect_posted(int x, int y)
{
    std::lock_guard lock(g_filter_mutex);
    g_filter.expect_posted(x, y, MouseFilter::Clock::now());
}

bool ready()
{
    return g_hooked.load() && g_original != nullptr && resolve_self() != nullptr;
}

void move(int x, int y)
{
    void* self = resolve_self();
    if (!g_original || !self)
        return;
    g_x.store(x);
    g_y.store(y);
    g_original(self, 0, 0, x, y, 0, 0, 0, 0);
}

void look(int dx, int dy)
{
    void* self = resolve_self();
    if (!g_original || !self)
        return;
    g_original(self, 0, 0, g_x.load(), g_y.load(), dx, dy, 0, 0);
}

void wheel(int delta)
{
    void* self = resolve_self();
    if (!g_original || !self)
        return;
    g_original(self, kWheelButton, delta, g_x.load(), g_y.load(), 0, 0, 0, 0);
}

void button(int id, bool down)
{
    void* self = resolve_self();
    if (!g_original || !self)
        return;
    g_original(self, id, down ? 1 : 0, g_x.load(), g_y.load(), 0, 0, 0, 0);
}

} // namespace feed
