#pragma once

// The game locks the mouse by clipping the cursor to one point when play starts or resumes, even
// while another application has focus. These hooks hold that clip back until the game has focus.
namespace cursor {

void init();

} // namespace cursor
