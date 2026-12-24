// Keyboard and mouse controls (kbm.cpp).
#pragma once
#include <cstdint>
#include <functional>

namespace sr {

// Mouse look speed (1.0 = default).
void SetMouseSensitivity(double sensitivity);
double GetMouseSensitivity();

// Mouse wheel input from the host window (positive = wheel up).
void AddMouseWheel(int delta);
// Windowed mode: Alt or losing focus lets the cursor go (to reach the title
// bar), a click in the game takes it back. The listener is told each change
// (from the game thread) so the host can show or hide the cursor.
bool CursorReleased();
void SetCursorReleaseListener(std::function<void(bool released)> listener);
// Game state for the Discord status: the player drives a vehicle / the pause
// menu is open.
bool PlayerDriving(uint8_t* base);
bool PauseMenuOpen();

}  // namespace sr
