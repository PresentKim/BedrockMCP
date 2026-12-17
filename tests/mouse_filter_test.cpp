#include <cstdio>

#include "mouse_filter.hpp"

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

using namespace std::chrono_literals;

constexpr MouseFilter::Event kMove{0, 0, 100, 50, 0, 0};
constexpr MouseFilter::Event kLook{0, 0, 100, 50, 7, -3};
constexpr MouseFilter::Event kLeftDown{1, 1, 100, 50, 0, 0};
constexpr MouseFilter::Event kLeftUp{1, 0, 100, 50, 0, 0};
constexpr MouseFilter::Event kRightUp{2, 0, 100, 50, 0, 0};
constexpr MouseFilter::Event kWheelUp{4, 120, 0, 0, 0, 0};
const MouseFilter::Clock::time_point kNow = MouseFilter::Clock::time_point{} + 1h;

void accepts_everything_with_focus()
{
    MouseFilter filter;
    for (const auto& event : {kMove, kLook, kLeftDown, kLeftUp, kRightUp, kWheelUp})
        CHECK(filter.accepts(event, true, kNow));
}

void drops_everything_without_focus()
{
    MouseFilter filter;
    for (const auto& event : {kMove, kLook, kLeftDown, kLeftUp, kRightUp, kWheelUp})
        CHECK(!filter.accepts(event, false, kNow));
}

void releases_a_button_pressed_with_focus_once()
{
    MouseFilter filter;
    filter.accepts(kLeftDown, true, kNow);
    CHECK(!filter.accepts(kRightUp, false, kNow));
    CHECK(filter.accepts(kLeftUp, false, kNow));
    CHECK(!filter.accepts(kLeftUp, false, kNow));
}

void accepts_posted_messages_without_focus()
{
    MouseFilter filter;
    filter.expect_posted(100, 50, kNow);
    CHECK(filter.accepts(kMove, false, kNow));
    CHECK(filter.accepts(kLeftDown, false, kNow));
    CHECK(!filter.accepts(kLook, false, kNow));
    CHECK(!filter.accepts(MouseFilter::Event{0, 0, 101, 50, 0, 0}, false, kNow));
    CHECK(!filter.accepts(kMove, false, kNow + 2s));
}

} // namespace

int main()
{
    accepts_everything_with_focus();
    drops_everything_without_focus();
    releases_a_button_pressed_with_focus_once();
    accepts_posted_messages_without_focus();
    if (g_failures == 0)
        std::printf("all mouse filter checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
