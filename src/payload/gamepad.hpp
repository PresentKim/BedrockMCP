#pragma once

#include <array>
#include <string>

// Gamepad input for controller 0, written into the game's own controller event queues from its
// GameInput poll, so no controller or virtual device is needed. Exact builds only (builds.hpp).
namespace gamepad {

// Button names in the order of the game's own button ids.
inline constexpr std::array<const char*, 14> kButtons{"a",  "b",  "x",  "y",  "dpad_up", "dpad_down", "dpad_left",
                                                      "dpad_right", "ls", "rs", "lb", "rb", "view", "menu"};

enum class Side { Left, Right };

// Hook the GameInput poll in the background.
void init();

bool ready();

// "installed" when ready, else why not (unsupported build, still installing, ...).
std::string status();

// Each call returns once the game has the event, and throws std::runtime_error when the game does
// not take it. Call them from the input thread.
void button(const std::string& name, bool down);
void stick(Side side, float x, float y); // 0, 0 releases it
void trigger(Side side, float value);    // 0 releases it

// Release every button, stick and trigger still held, without waiting; returns how many.
int release_all();

} // namespace gamepad
