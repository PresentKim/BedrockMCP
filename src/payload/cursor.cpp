#include "cursor.hpp"

#include <windows.h>

#include <MinHook.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

#include "config.hpp"

namespace cursor {
namespace {

using ClipCursorFn = BOOL(WINAPI*)(const RECT*);

ClipCursorFn g_clip_cursor = nullptr;
std::mutex g_mutex;
std::condition_variable g_cv;
std::optional<RECT> g_held_clip;

bool game_has_focus()
{
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process == GetCurrentProcessId();
}

BOOL WINAPI on_clip_cursor(const RECT* rect)
{
    std::lock_guard lock(g_mutex);
    if (rect && !game_has_focus())
    {
        g_held_clip = *rect;
        g_cv.notify_one();
        return TRUE;
    }
    if (g_held_clip)
    {
        g_held_clip.reset();
        if (!rect)
            return TRUE;
    }
    return g_clip_cursor(rect);
}

void apply_held_clip_on_focus()
{
    std::unique_lock lock(g_mutex);
    for (;;)
    {
        g_cv.wait(lock, [] { return g_held_clip.has_value(); });
        if (game_has_focus())
        {
            g_clip_cursor(&*g_held_clip);
            g_held_clip.reset();
            continue;
        }
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        lock.lock();
    }
}

} // namespace

void init()
{
    const MH_STATUS status = MH_Initialize();
    void* target = nullptr;
    if ((status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) ||
        MH_CreateHookApiEx(L"user32", "ClipCursor", reinterpret_cast<void*>(&on_clip_cursor),
                           reinterpret_cast<void**>(&g_clip_cursor), &target) != MH_OK ||
        MH_EnableHook(target) != MH_OK)
    {
        config::log("cursor: failed to hook ClipCursor; the game can lock the mouse without focus");
        return;
    }
    std::thread(apply_held_clip_on_focus).detach();
}

} // namespace cursor
