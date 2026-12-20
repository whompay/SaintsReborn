// Co-op in the game's own menus (coop_menu.cpp): Options > Host / Join / End
// Co-op in the story pause menu and Join Co-op on the main menu. The rows only
// appear when the Whompays Co-op mod is loaded; they call its exported
// WhompaysCoop* functions. The main menu's Quit Game row is here too (it is
// always there).
#pragma once
#include <cstdint>

struct PPCContext;

namespace sr {

// Called often from the input hook: joins once the save picked after
// Join Co-op (main menu) is loaded.
void CoopMenuPoll(uint8_t* base);

// Main menu update (sub_822861F0, wrapped in kbm.cpp): before and after the
// game's own update. Pre returns true when it handled the frame itself.
bool CoopMainMenuPre(PPCContext& ctx, uint8_t* base);
void CoopMainMenuPost(PPCContext& ctx, uint8_t* base);

// True while the Join Co-op code box (the game's message dialog) has the
// keyboard: kbm.cpp sends the game no keys then.
bool CoopDialogOpen();

// The controller's buttons while CoopDialogOpen() (kbm.cpp gives the game
// none then): the main menu's Quit Game box answers to A / B.
void CoopDialogPad(uint16_t buttons);

// True for a moment after HOST / JOIN CO-OP in the pause menu: kbm.cpp sends
// a Start press then, which closes the pause menu.
bool CoopResumePulse();

// Every row the game adds to a menu list (options_menu.cpp's hook of the row
// adder sub_8228BAB0): `row` is the list row it got. Finds the lobby's Mode
// row, which gets a "Zombies" entry.
void LobbyRowAdded(uint8_t* base, uint32_t label, uint32_t item, int row);

// The matchmaking screen (sub_823647A8) / a multiplayer lobby (sub_823963D0)
// ran its update in the last 1.5 s. The game's own matchmaking bytes
// (0x8370EB4F +1606 / +1608) stay set after leaving, so they can't tell.
bool MatchmakingScreenActive();
bool LobbyScreenActive();

}  // namespace sr
