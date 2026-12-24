// On-screen frame rate counter (F1) and the port's other text over the game.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace sr {

// Counts frames the game presents (incremented by the present hook).
extern std::atomic<uint64_t> g_game_frames;

class FpsOverlay {
 public:
  FpsOverlay();
  ~FpsOverlay();

  // Call on the UI thread once the window is open (App::OnInit).
  bool Initialize(rex::ui::IUISystem& ui);
  // Shows or hides the counter. UI thread only.
  void Toggle();
  // True while the counter is shown. UI thread only.
  bool IsVisible() const;
  // Briefly shows "FPS cap: N". UI thread only.
  void ShowNotice(int cap);
  // Shows or hides text from native mods (WML overlay_text). UI thread only.
  void SetModTextVisible(bool visible);
  // World Studio editor host: move gizmo / paused label. UI thread only.
  void SetStudioGizmoVisible(bool visible);
  // Shows or hides beams from native mods (WML overlay_beams). UI thread only.
  void SetBeamsVisible(bool visible);
  // Call on the UI thread before the UI system goes away.
  void Shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sr
