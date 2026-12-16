#pragma once

// Direct injection into Minecraft's internal mouse pipeline by calling
// MouseDevice::feed below GameInput. Works without window focus.
#include <string>
#include <vector>

namespace feed {

// Start locating MouseDevice::feed using the given byte patterns, tried in order
// (retried in the background until the game decrypts it), and hook it to drop the
// user's mouse while the game has no focus. The calls below bypass the hook. The
// game lazily decrypts the function, so this returns immediately.
void init(const std::vector<std::string>& signatures);

// Let the events through that the game makes from a mouse message about to be posted
// at these client coordinates.
void expect_posted(int x, int y);

// True once the MouseDevice instance is known (captured from a real call or a
// validated fallback), so injection can proceed.
bool ready();

// Absolute cursor motion to client coordinates (menus).
void move(int x, int y);

// Relative motion for in-world camera look.
void look(int dx, int dy);

// Mouse button: id 1=left, 2=right, 3=middle; down true=press, false=release.
void button(int id, bool down);

// Mouse wheel (buttonId 4) at the last cursor position: delta in WHEEL_DELTA units,
// positive is wheel up. One call is one wheel event.
void wheel(int delta);

} // namespace feed
