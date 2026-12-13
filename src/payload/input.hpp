#pragma once

#include <optional>
#include <string>
#include <vector>

namespace input {

enum class KeyAction { Press, Down, Up };
enum class MouseButton { Left, Right, Middle };

// Post uses PostMessage to the game window directly; Feed calls the game's
// MouseDevice::feed below GameInput (mouse buttons, motion and wheel; keyboard falls
// back to Post).
// Neither needs or changes window focus.
enum class Method { Post, Feed };

// Set the default delivery method (from config at startup).
void set_default_method(Method m);
Method default_method();

// Start the Feed backend: locate and hook MouseDevice::feed using the given
// signature (retried in the background).
void init_feed(const std::vector<std::string>& signatures);

// True when `name` is a key name send_key understands.
bool valid_key(const std::string& name);

// Each input call takes the method to use for that call.
bool send_key(const std::string& name, KeyAction action, Method method);
void type_text(const std::string& utf8, Method method);
void mouse_button(MouseButton button, KeyAction action, Method method);
bool move_to(int x, int y, Method method);

// Relative mouselook through feed; does nothing until feed is ready.
void move_relative(int dx, int dy);

// True once the Feed backend has located MouseDevice::feed and a device instance.
bool feed_ready();

void scroll(int amount, Method method);

// Release every key and mouse button a 'down' action left pressed; returns how many.
int release_all();

} // namespace input
