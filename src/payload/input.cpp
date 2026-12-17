#include "input.hpp"

#include <windows.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "feed.hpp"
#include "game_window.hpp"

namespace input {
namespace {

struct Key {
    WORD vk;
    bool extended;
};

std::optional<Key> resolve_key(std::string name)
{
    for (char& c : name)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (name.rfind("vk:", 0) == 0)
    {
        WORD vk = static_cast<WORD>(std::strtol(name.c_str() + 3, nullptr, 0));
        if (vk == 0)
            return std::nullopt;
        return Key{vk, false};
    }

    if (name.size() == 1)
    {
        char c = name[0];
        if (c >= 'a' && c <= 'z')
            return Key{static_cast<WORD>('A' + (c - 'a')), false};
        if (c >= '0' && c <= '9')
            return Key{static_cast<WORD>(c), false};
        const SHORT scan = VkKeyScanW(static_cast<wchar_t>(static_cast<unsigned char>(c)));
        if (scan != -1 && (scan & 0xff) != 0xff)
            return Key{static_cast<WORD>(scan & 0xff), false};
    }

    if (name.size() >= 2 && name[0] == 'f')
    {
        bool digits = true;
        for (size_t i = 1; i < name.size(); ++i)
            digits = digits && std::isdigit(static_cast<unsigned char>(name[i]));
        if (digits)
        {
            int n = std::atoi(name.c_str() + 1);
            if (n >= 1 && n <= 24)
                return Key{static_cast<WORD>(VK_F1 + (n - 1)), false};
        }
    }

    static const std::unordered_map<std::string, Key> table = {
        {"space", {VK_SPACE, false}},     {"enter", {VK_RETURN, false}},
        {"return", {VK_RETURN, false}},   {"escape", {VK_ESCAPE, false}},
        {"esc", {VK_ESCAPE, false}},      {"tab", {VK_TAB, false}},
        {"backspace", {VK_BACK, false}},  {"shift", {VK_LSHIFT, false}},
        {"ctrl", {VK_LCONTROL, false}},   {"control", {VK_LCONTROL, false}},
        {"alt", {VK_LMENU, false}},       {"lshift", {VK_LSHIFT, false}},
        {"rshift", {VK_RSHIFT, false}},   {"lctrl", {VK_LCONTROL, false}},
        {"rctrl", {VK_RCONTROL, true}},   {"lalt", {VK_LMENU, false}},
        {"ralt", {VK_RMENU, true}},       {"capslock", {VK_CAPITAL, false}},
        {"up", {VK_UP, true}},            {"down", {VK_DOWN, true}},
        {"left", {VK_LEFT, true}},        {"right", {VK_RIGHT, true}},
        {"arrowup", {VK_UP, true}},       {"arrowdown", {VK_DOWN, true}},
        {"arrowleft", {VK_LEFT, true}},   {"arrowright", {VK_RIGHT, true}},
        {"pgup", {VK_PRIOR, true}},       {"pgdn", {VK_NEXT, true}},
        {"minus", {VK_OEM_MINUS, false}}, {"equals", {VK_OEM_PLUS, false}},
        {"comma", {VK_OEM_COMMA, false}}, {"period", {VK_OEM_PERIOD, false}},
        {"slash", {VK_OEM_2, false}},     {"backquote", {VK_OEM_3, false}},
        {"semicolon", {VK_OEM_1, false}}, {"quote", {VK_OEM_7, false}},
        {"lbracket", {VK_OEM_4, false}},  {"rbracket", {VK_OEM_6, false}},
        {"backslash", {VK_OEM_5, false}},
        {"insert", {VK_INSERT, true}},    {"delete", {VK_DELETE, true}},
        {"del", {VK_DELETE, true}},       {"home", {VK_HOME, true}},
        {"end", {VK_END, true}},          {"pageup", {VK_PRIOR, true}},
        {"pagedown", {VK_NEXT, true}},    {"numpad0", {VK_NUMPAD0, false}},
        {"numpad1", {VK_NUMPAD1, false}}, {"numpad2", {VK_NUMPAD2, false}},
        {"numpad3", {VK_NUMPAD3, false}}, {"numpad4", {VK_NUMPAD4, false}},
        {"numpad5", {VK_NUMPAD5, false}}, {"numpad6", {VK_NUMPAD6, false}},
        {"numpad7", {VK_NUMPAD7, false}}, {"numpad8", {VK_NUMPAD8, false}},
        {"numpad9", {VK_NUMPAD9, false}},
    };
    auto it = table.find(name);
    if (it == table.end())
        return std::nullopt;
    return it->second;
}

// A delivery backend for synthesized input. PostMessageMethod posts straight to
// the game window (no focus needed, but Raw Input paths may ignore it).
class InputMethod {
  public:
    virtual ~InputMethod() = default;
    virtual void key(const Key& key, bool down) = 0;
    virtual void character(wchar_t ch) = 0;
    virtual void button(MouseButton button, bool down) = 0;
    virtual bool move_to(int x, int y) = 0; // client coordinates
    virtual void scroll(int amount) = 0;
};

class PostMessageMethod : public InputMethod {
  public:
    void key(const Key& key, bool down) override
    {
        HWND hwnd = find_game_window();
        if (!hwnd)
            return;
        PostMessageW(hwnd, down ? WM_KEYDOWN : WM_KEYUP, key.vk, key_lparam(key, down));
    }

    void character(wchar_t ch) override
    {
        HWND hwnd = find_game_window();
        if (hwnd)
            PostMessageW(hwnd, WM_CHAR, ch, 1);
    }

    void button(MouseButton b, bool down) override
    {
        HWND hwnd = find_game_window();
        if (!hwnd)
            return;
        UINT msg = 0;
        switch (b)
        {
        case MouseButton::Left:
            msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
            break;
        case MouseButton::Right:
            msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP;
            break;
        case MouseButton::Middle:
            msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP;
            break;
        }
        WPARAM mk = down ? button_mk(b) : 0;
        LPARAM pos = MAKELPARAM(pos_.x, pos_.y);
        feed::expect_posted(pos_.x, pos_.y);
        PostMessageW(hwnd, WM_MOUSEMOVE, mk, pos);
        PostMessageW(hwnd, msg, mk, pos);
    }

    bool move_to(int x, int y) override
    {
        HWND hwnd = find_game_window();
        if (!hwnd)
            return false;
        pos_ = POINT{x, y};
        feed::expect_posted(x, y);
        PostMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        return true;
    }

    void scroll(int amount) override
    {
        HWND hwnd = find_game_window();
        if (!hwnd)
            return;
        POINT screen = pos_;
        ClientToScreen(hwnd, &screen);
        PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, amount * WHEEL_DELTA),
                     MAKELPARAM(screen.x, screen.y));
    }

  private:
    static LPARAM key_lparam(const Key& key, bool down)
    {
        WORD scan = static_cast<WORD>(MapVirtualKeyW(key.vk, MAPVK_VK_TO_VSC));
        LPARAM lp = 1 | (static_cast<LPARAM>(scan) << 16);
        if (key.extended)
            lp |= (1 << 24);
        if (!down)
            lp |= (1 << 30) | (1 << 31);
        return lp;
    }

    static WPARAM button_mk(MouseButton b)
    {
        switch (b)
        {
        case MouseButton::Left:
            return MK_LBUTTON;
        case MouseButton::Right:
            return MK_RBUTTON;
        case MouseButton::Middle:
            return MK_MBUTTON;
        }
        return 0;
    }

    POINT pos_{0, 0};
};

PostMessageMethod g_post;

// Calls MouseDevice::feed below GameInput. Mouse buttons, motion and the wheel; keyboard
// delegates to PostMessage. When feed is not available (e.g. a game update changed the
// signature, or it is not decrypted yet), mouse falls back to PostMessage.
class FeedMethod : public InputMethod {
  public:
    void key(const Key& key, bool down) override { g_post.key(key, down); }
    void character(wchar_t ch) override { g_post.character(ch); }
    void button(MouseButton b, bool down) override
    {
        if (!feed::ready())
        {
            g_post.button(b, down);
            return;
        }
        int id = b == MouseButton::Left ? 1 : b == MouseButton::Right ? 2 : 3;
        feed::button(id, down);
    }
    bool move_to(int x, int y) override
    {
        if (!feed::ready())
            return g_post.move_to(x, y);
        feed::move(x, y);
        return true;
    }
    // The game reads the wheel through GameInput, which never sees a posted
    // WM_MOUSEWHEEL, so menus and the hotbar both ignore Post. feed takes one event
    // per notch, as a real wheel sends them.
    void scroll(int amount) override
    {
        if (!feed::ready())
        {
            g_post.scroll(amount);
            return;
        }
        const int delta = amount > 0 ? WHEEL_DELTA : -WHEEL_DELTA;
        for (int i = 0; i < std::abs(amount); ++i)
        {
            if (i > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(kNotchGapMs));
            feed::wheel(delta);
        }
    }

  private:
    // A short gap so each notch lands on its own frame, like a physical wheel.
    static constexpr int kNotchGapMs = 16;
};

FeedMethod g_feed;
std::atomic<Method> g_default_method{Method::Feed};

InputMethod& backend(Method m)
{
    if (m == Method::Post)
        return g_post;
    return g_feed;
}

// Keys and buttons a call left down, so release_all can let them go.
std::mutex g_held_mutex;
std::map<std::pair<WORD, bool>, Method> g_held_keys;
std::map<MouseButton, Method> g_held_buttons;

} // namespace

void set_default_method(Method m)
{
    g_default_method.store(m);
}

Method default_method()
{
    return g_default_method.load();
}

void init_feed(const std::vector<std::string>& signatures)
{
    feed::init(signatures);
}

bool valid_key(const std::string& name)
{
    return resolve_key(name).has_value();
}

bool send_key(const std::string& name, KeyAction action, Method method)
{
    auto key = resolve_key(name);
    if (!key)
        return false;
    InputMethod& b = backend(method);
    if (action == KeyAction::Press || action == KeyAction::Down)
        b.key(*key, true);
    if (action == KeyAction::Press || action == KeyAction::Up)
        b.key(*key, false);
    std::lock_guard lock(g_held_mutex);
    if (action == KeyAction::Down)
        g_held_keys[{key->vk, key->extended}] = method;
    else
        g_held_keys.erase({key->vk, key->extended});
    return true;
}

void type_text(const std::string& utf8, Method method)
{
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (wlen <= 1)
        return;
    std::wstring wide(wlen - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), wlen);

    InputMethod& b = backend(method);
    for (wchar_t ch : wide)
        b.character(ch);
}

void mouse_button(MouseButton button, KeyAction action, Method method)
{
    InputMethod& b = backend(method);
    if (action == KeyAction::Press || action == KeyAction::Down)
        b.button(button, true);
    if (action == KeyAction::Press || action == KeyAction::Up)
        b.button(button, false);
    std::lock_guard lock(g_held_mutex);
    if (action == KeyAction::Down)
        g_held_buttons[button] = method;
    else
        g_held_buttons.erase(button);
}

int release_all()
{
    std::map<std::pair<WORD, bool>, Method> keys;
    std::map<MouseButton, Method> buttons;
    {
        std::lock_guard lock(g_held_mutex);
        keys.swap(g_held_keys);
        buttons.swap(g_held_buttons);
    }
    for (const auto& [key, method] : keys)
        backend(method).key(Key{key.first, key.second}, false);
    for (const auto& [button, method] : buttons)
        backend(method).button(button, false);
    return static_cast<int>(keys.size() + buttons.size());
}

bool move_to(int x, int y, Method method)
{
    return backend(method).move_to(x, y);
}

void move_relative(int dx, int dy)
{
    if (feed::ready())
        feed::look(dx, dy);
}

bool feed_ready()
{
    return feed::ready();
}

void scroll(int amount, Method method)
{
    backend(method).scroll(amount);
}

} // namespace input
