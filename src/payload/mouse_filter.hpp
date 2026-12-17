#pragma once

#include <chrono>
#include <cstdint>
#include <set>

// Decides which mouse events the game produced itself reach MouseDevice::feed. Without focus only
// two kinds do: events from a mouse message the payload posted, and the release of a button that
// was pressed with focus, so that it does not stay held.
class MouseFilter {
  public:
    using Clock = std::chrono::steady_clock;

    struct Event {
        std::uint8_t button;
        std::uint8_t data;
        std::int16_t x;
        std::int16_t y;
        std::int16_t dx;
        std::int16_t dy;
    };

    void expect_posted(int x, int y, Clock::time_point now)
    {
        posted_x_ = static_cast<std::int16_t>(x);
        posted_y_ = static_cast<std::int16_t>(y);
        posted_until_ = now + kPostedLifetime;
    }

    bool accepts(const Event& event, bool focused, Clock::time_point now)
    {
        const bool is_button = event.button != kMotion && event.button != kWheel;
        if (is_button && event.data == 0 && pressed_.erase(event.button) > 0)
            return true;
        if (focused)
        {
            if (is_button && event.data != 0)
                pressed_.insert(event.button);
            return true;
        }
        return now < posted_until_ && event.x == posted_x_ && event.y == posted_y_ && event.dx == 0 && event.dy == 0;
    }

  private:
    static constexpr std::uint8_t kMotion = 0;
    static constexpr std::uint8_t kWheel = 4;
    static constexpr std::chrono::seconds kPostedLifetime{1};

    std::set<std::uint8_t> pressed_;
    std::int16_t posted_x_ = 0;
    std::int16_t posted_y_ = 0;
    Clock::time_point posted_until_{};
};
