#pragma once

#include <windows.h>

// Resolve the main top-level window owned by the current (game) process.
// Returns nullptr if none is visible yet.
HWND find_game_window();

// True while a window of the current (game) process is in the foreground.
bool game_has_focus();
