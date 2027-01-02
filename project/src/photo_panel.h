// Photo mode's panel, drawn with the game's own menu pictures and letters: the boxes, ornaments, sliders,
// gold selection bar and controller buttons of the HUD sheets, and the fonts px_giantvar / px_thin. They are
// read from the player's own packfiles the first time photo mode is picked; none of them are in this repository.
#pragma once
#include <imgui.h>

#include "photo_mode.h"

namespace sr::photo {

// Reads the pictures on a worker thread (once). Called when Photo Mode is picked in the pause menu.
void LoadPanelArt();
enum class ArtState { kNone, kLoading, kReady, kFailed };
ArtState PanelArt();
// UI thread. False: the pictures could not be read, the caller draws a plain panel.
bool DrawPanel(ImDrawList* dl, ImVec2 display, const Panel& panel);
// UI thread, before the overlay goes away.
void ReleasePanelArt();

}  // namespace sr::photo
