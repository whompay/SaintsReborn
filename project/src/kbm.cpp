// Keyboard and mouse controls, laid out like Saints Row 2 on PC.
//
// The game only knows the Xbox 360 controller, so keys are turned into
// controller input on top of whatever a real controller reports (a real
// controller works exactly as before). Some keys mean different things on
// foot and in a vehicle, the way SR2 does it (W walks forward on foot and
// accelerates in a car); the game's own "is the player in a vehicle" check is
// read from memory to tell which. The mouse turns the camera directly (see
// the camera hook at the end), and picks items in the radial menu.
//
// On foot                          In a vehicle
//   WASD      move                   W / S     accelerate / brake, reverse
//   Mouse     camera                 A / D     steer
//   LMB       primary attack         LMB       drive-by attack
//   RMB       secondary attack       Space     handbrake
//   Space     jump                   Shift     nitrous
//   Shift     sprint                 Ctrl      hydraulics
//   E         action / enter car     E         exit car
//   R         reload / grab weapon   Z / C     look left / right
//   F         kick                   X         look back
//   1-7       pick a weapon: 1 melee (again: fists), 2 pistol, 3 SMG,
//             4 shotgun, 5 rifle, 6 launcher, 7 thrown (also in a vehicle)
//   C         crouch
//   MMB / V   right stick click
// Everywhere
//   Q (hold)  radial menu (point at an item with the mouse; the game keeps
//             running, so WASD still walks / drives meanwhile)
//   Esc / M   pause / map            Tab       back
//   Arrows    D-pad (recruit, cancel activity, radio / audio track, taunt)
//   Enter     A (menus)              Backspace B (menus)
// In-game pause menu only
//   WASD / Mouse  pan map             LMB        set/remove waypoint
//   Wheel          zoom map            Q / E      LT / RT tabs
//   Y / X          Y / X (resume, ...)
// Player creation only
//   Mouse           rotate / zoom       LMB        A / select
//   Wheel           zoom                Q / E      LT / RT tabs
// Front end (main menu and its screens)
//   Q / E           LT / RT tabs        X / Y      X / Y
// Multiplayer (System Link lobby / match) with a menu open: as the pause menu
//   (Enter / LMB select, Esc / Backspace back, W/S + arrows, Q / E tabs, X / Y)

#include "chat.h"
#include "saintsrow_config.h"
#include "saintsrow_init.h"

#include "kbm.h"
#include "glyphs.h"
#include "options_menu.h"
#include "coop_menu.h"
#include "world_studio_bridge.h"
#include "photo_mode.h"
#include "hw_profile.h"
#include "wml/mod_loader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>

#include <rex/logging/log_category.h>
#include <rex/xam/input.h>

#include "exports.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif


namespace sr {
// Character creator or pause menu open (read by the World Studio bridge,
// which then leaves the camera and HUD to the game).
std::atomic<bool> g_studio_menu_active{false};
}  // namespace sr

namespace {

using rex::xam::X_INPUT_STATE;
// Controller buttons (X_INPUT_GAMEPAD_BUTTON).
constexpr uint16_t X_INPUT_GAMEPAD_DPAD_UP = rex::xam::kXInputGamepadDPadUp;
constexpr uint16_t X_INPUT_GAMEPAD_DPAD_DOWN = rex::xam::kXInputGamepadDPadDown;
constexpr uint16_t X_INPUT_GAMEPAD_DPAD_LEFT = rex::xam::kXInputGamepadDPadLeft;
constexpr uint16_t X_INPUT_GAMEPAD_DPAD_RIGHT = rex::xam::kXInputGamepadDPadRight;
constexpr uint16_t X_INPUT_GAMEPAD_START = rex::xam::kXInputGamepadStart;
constexpr uint16_t X_INPUT_GAMEPAD_BACK = rex::xam::kXInputGamepadBack;
constexpr uint16_t X_INPUT_GAMEPAD_LEFT_THUMB = rex::xam::kXInputGamepadLeftThumb;
constexpr uint16_t X_INPUT_GAMEPAD_RIGHT_THUMB = rex::xam::kXInputGamepadRightThumb;
constexpr uint16_t X_INPUT_GAMEPAD_LEFT_SHOULDER = rex::xam::kXInputGamepadLeftShoulder;
constexpr uint16_t X_INPUT_GAMEPAD_RIGHT_SHOULDER = rex::xam::kXInputGamepadRightShoulder;
constexpr uint16_t X_INPUT_GAMEPAD_A = rex::xam::kXInputGamepadA;
constexpr uint16_t X_INPUT_GAMEPAD_B = rex::xam::kXInputGamepadB;
constexpr uint16_t X_INPUT_GAMEPAD_X = rex::xam::kXInputGamepadX;
constexpr uint16_t X_INPUT_GAMEPAD_Y = rex::xam::kXInputGamepadY;

#ifdef _WIN32
bool GameHasFocus() {
  HWND foreground = GetForegroundWindow();
  if (!foreground) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(foreground, &pid);
  if (pid == GetCurrentProcessId()) return true;
  // World Studio editor host: the game window lives inside the Studio window,
  // which is the foreground window. Keys count while the mouse is over the
  // game view (so typing in Studio fields does not reach the game).
  if (!sr::world_studio::EditorHostEnabled()) return false;
  POINT cursor{};
  GetCursorPos(&cursor);
  HWND under = WindowFromPoint(cursor);
  if (!under) return false;
  DWORD under_pid = 0;
  GetWindowThreadProcessId(under, &under_pid);
  if (under_pid != GetCurrentProcessId()) return false;
  const HWND root = GetAncestor(under, GA_ROOT);
  return root == foreground || GetWindow(root, GW_OWNER) == foreground;
}

// Windowed mode: the cursor is let go (see UpdateCursorReleaseLocked) and the click
// that takes it back is not passed to the game.
std::atomic<bool> g_cursor_released{false};
std::atomic<bool> g_hold_mouse_buttons{false};

// GetAsyncKeyState is a system call and the game polls the controller many
// times per frame, so the keys are read at most every 2 ms.
bool g_key_down[256];
std::chrono::steady_clock::time_point g_keys_read{};

void RefreshKeys() {
  auto now = std::chrono::steady_clock::now();
  if (now - g_keys_read < std::chrono::milliseconds(2)) return;
  g_keys_read = now;
  static const int kKeys[] = {'1', '2', '3', '4', '5', '6', '7', 'Q', 'E', 'R', 'F', 'C', 'V', 'M', 'W', 'A', 'S', 'D', 'Y', 'Z', 'X',
                              VK_ESCAPE, VK_TAB, VK_RETURN, VK_BACK, VK_UP, VK_DOWN, VK_LEFT,
                              VK_RIGHT, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_SPACE, VK_SHIFT,
                              VK_CONTROL};
  for (int vk : kKeys) g_key_down[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
  if (g_hold_mouse_buttons.load(std::memory_order_relaxed)) {
    if (!g_cursor_released.load(std::memory_order_relaxed) && !g_key_down[VK_LBUTTON] &&
        !g_key_down[VK_RBUTTON] && !g_key_down[VK_MBUTTON])
      g_hold_mouse_buttons.store(false, std::memory_order_relaxed);
    g_key_down[VK_LBUTTON] = g_key_down[VK_RBUTTON] = g_key_down[VK_MBUTTON] = false;
  }
}

bool Down(int vk) { return (g_key_down[vk & 0xFF] && !wml::KeyTaken(vk)) || wml::KeyForced(vk); }
#endif

std::atomic<double> g_sensitivity{1.0};

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------
//
// While the game has focus the cursor is held in the middle of the window and
// its movement is collected here. The camera takes it directly (see the
// sub_8210D518 hook below); only if that camera isn't running (other camera
// modes) is the movement turned into right stick input instead.

struct MouseState {
  bool captured = false;
  bool windowed = false;  // the game window has a title bar (not fullscreen)
  bool alt_down = false;
  double dx = 0, dy = 0;  // movement not yet used by the camera
  std::chrono::steady_clock::time_point last_poll{};
  std::chrono::steady_clock::time_point last_camera{};
  double vx = 0, vy = 0;  // smoothed speed for the stick fallback
  int wheel_y = 0;
  std::chrono::steady_clock::time_point wheel_until{};
  // Radial menu: where the mouse points, relative to where it was opened.
  bool radial_open = false;
  double radial_x = 0, radial_y = 0;
};
MouseState g_mouse;
std::mutex g_mouse_mutex;
bool g_pause_menu_active = false;
bool g_pause_toggle_down = false;
// Radial menu opened with Q (see the radial hooks at the end): the game isn't
// paused and the radial reads the right stick, which carries the mouse.
bool g_radial_kbm = false;
bool g_in_radial_update = false;
// 1-7 pressed (1..7), picked up by the player controls hook on the game thread.
std::atomic<int> g_weapon_key{0};
std::chrono::steady_clock::time_point g_pause_toggled{};

#ifdef _WIN32
void ReleaseMouseLocked() {
  if (g_mouse.captured) {
    ClipCursor(nullptr);
    g_mouse.captured = false;
  }
  g_mouse.dx = g_mouse.dy = 0;
  g_mouse.vx = g_mouse.vy = 0;
  g_mouse.wheel_y = 0;
  g_mouse.wheel_until = {};
}

// Raw mouse movement (WM_INPUT), collected on its own thread. Under Wine on
// macOS every SetCursorPos warp makes the system drop mouse movement for a
// moment and shows the cursor, so the cursor is pinned with a 1x1 ClipCursor
// instead and movement comes from here. File "mouse_warp" next to the exe =
// the old way (read the cursor position, warp it back to the middle). On
// Windows itself nothing changes: the raw path is only taken under Wine on a
// Mac (sr::WineOnMac); Proton and Wine on Linux don't drop movement on a warp.
std::atomic<long> g_raw_dx{0}, g_raw_dy{0};
std::atomic<bool> g_raw_ready{false};

LRESULT CALLBACK RawMouseProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_INPUT) {
    RAWINPUT in{};
    UINT size = sizeof(in);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &in, &size, sizeof(RAWINPUTHEADER)) !=
            UINT(-1) &&
        in.header.dwType == RIM_TYPEMOUSE && !(in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
      g_raw_dx.fetch_add(in.data.mouse.lLastX, std::memory_order_relaxed);
      g_raw_dy.fetch_add(in.data.mouse.lLastY, std::memory_order_relaxed);
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void StartRawMouse() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      WNDCLASSW wc{};
      wc.lpfnWndProc = RawMouseProc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"SaintsRebornRawMouse";
      RegisterClassW(&wc);
      HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                  wc.hInstance, nullptr);
      RAWINPUTDEVICE dev{1, 2, RIDEV_INPUTSINK, hwnd};
      if (!hwnd || !RegisterRawInputDevices(&dev, 1, sizeof(dev))) {
        REXLOG_INFO("KBM: raw mouse input not available, using cursor warping");
        return;
      }
      g_raw_ready = true;
      REXLOG_INFO("KBM: raw mouse input on");
      MSG msg;
      while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    }).detach();
  });
}

bool MouseWarpForced() {
  static const bool forced = [] {
    FILE* f = std::fopen("mouse_warp", "rb");
    if (f) std::fclose(f);
    return f != nullptr;
  }();
  return forced;
}

// Collects mouse movement since the last call and keeps the cursor in the
// middle of the game window. Returns the movement in pixels.
void PollMouseLocked(double& dx, double& dy) {
  dx = dy = 0;
  // The Studio owns the mouse (Unity-style camera in world_studio_bridge),
  // except while playing as the player (hold V).
  if (sr::world_studio::EditorHostEnabled() && !sr::world_studio::PlayMode()) {
    ReleaseMouseLocked();
    return;
  }
  if (g_cursor_released.load(std::memory_order_relaxed)) {
    ReleaseMouseLocked();
    return;
  }
  HWND window = GetForegroundWindow();
  RECT client;
  if (!window || !GetClientRect(window, &client)) {
    ReleaseMouseLocked();
    return;
  }
  POINT top_left{client.left, client.top}, bottom_right{client.right, client.bottom};
  ClientToScreen(window, &top_left);
  ClientToScreen(window, &bottom_right);
  RECT screen{top_left.x, top_left.y, bottom_right.x, bottom_right.y};
  POINT center{(screen.left + screen.right) / 2, (screen.top + screen.bottom) / 2};
  if (sr::WineOnMac() && !MouseWarpForced()) StartRawMouse();
  if (g_raw_ready.load(std::memory_order_relaxed) && !MouseWarpForced()) {
    static POINT pinned{-1, -1};
    if (!g_mouse.captured || pinned.x != center.x || pinned.y != center.y) {
      const bool first = !g_mouse.captured;
      g_mouse.captured = true;
      pinned = center;
      SetCursorPos(center.x, center.y);
      RECT pin{center.x, center.y, center.x + 1, center.y + 1};
      ClipCursor(&pin);
      g_raw_dx.store(0, std::memory_order_relaxed);
      g_raw_dy.store(0, std::memory_order_relaxed);
      if (first) return;
    }
    dx = double(g_raw_dx.exchange(0, std::memory_order_relaxed));
    dy = double(g_raw_dy.exchange(0, std::memory_order_relaxed));
    return;
  }
  POINT cursor;
  GetCursorPos(&cursor);
  // Follows window moves and resizes. Windows drops the clip by itself now and
  // then, so it is also set again every 100 ms; at every poll of the controller
  // it cost the game's main thread 1 % of its time.
  static RECT clipped{};
  static std::chrono::steady_clock::time_point clipped_at{};
  const auto now = std::chrono::steady_clock::now();
  if (!g_mouse.captured || !EqualRect(&clipped, &screen) || now - clipped_at > std::chrono::milliseconds(100)) {
    ClipCursor(&screen);
    clipped = screen;
    clipped_at = now;
  }
  if (!g_mouse.captured) {
    g_mouse.captured = true;
    SetCursorPos(center.x, center.y);
    return;
  }
  dx = double(cursor.x - center.x);
  dy = double(cursor.y - center.y);
  if (dx != 0 || dy != 0) SetCursorPos(center.x, center.y);
}

std::function<void(bool)> g_cursor_release_listener;

void SetCursorReleasedLocked(bool released, const char* why) {
  if (g_cursor_released.load(std::memory_order_relaxed) == released) return;
  g_cursor_released.store(released, std::memory_order_relaxed);
  g_hold_mouse_buttons.store(true, std::memory_order_relaxed);
  if (released) ReleaseMouseLocked();
  REXLOG_INFO("KBM: windowed cursor {} ({})", released ? "released" : "taken back", why);
  if (g_cursor_release_listener) g_cursor_release_listener(released);
}

// Windowed mode (issue #77): the cursor was held in the middle of the window
// whenever the game had focus, so the title bar and its buttons could not be
// reached. Now Alt, or the window losing focus, lets the cursor go (shown and
// free), and a click inside the game takes it back for mouse look; that click
// is not passed to the game. Fullscreen is unchanged. Called with the game
// focused.
void UpdateCursorReleaseLocked() {
  if (sr::world_studio::EditorHostEnabled()) return;
  HWND window = GetForegroundWindow();
  // SDL gives a fullscreen window the popup style, without a caption.
  g_mouse.windowed = window && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
  const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
  const bool alt_pressed = alt && !g_mouse.alt_down;
  g_mouse.alt_down = alt;
  if (!g_cursor_released.load(std::memory_order_relaxed)) {
    if (g_mouse.windowed && alt_pressed) SetCursorReleasedLocked(true, "Alt");
    return;
  }
  if (!g_mouse.windowed) {
    SetCursorReleasedLocked(false, "fullscreen");
    return;
  }
  if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && !(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) return;
  RECT client;
  POINT cursor;
  if (!GetClientRect(window, &client) || !GetCursorPos(&cursor) || !ScreenToClient(window, &cursor)) return;
  if (PtInRect(&client, cursor)) SetCursorReleasedLocked(false, "click in the game");
}
#endif

// Right stick position for mouse speed (only used when the camera hook isn't
// running): past the stick dead zone, then proportional to speed.
void MouseToStickLocked(double dx, double dy, double dt, int& rx, int& ry) {
  dt = std::clamp(dt, 0.001, 0.1);
  double a = 1.0 - std::exp(-dt / 0.03);
  g_mouse.vx += (dx / dt - g_mouse.vx) * a;
  g_mouse.vy += (dy / dt - g_mouse.vy) * a;
  const double sensitivity = g_sensitivity.load(std::memory_order_relaxed);
  auto to_stick = [&](double v) -> int {
    double speed = std::fabs(v) * sensitivity;
    if (speed < 8.0) return 0;
    constexpr double kDeadZone = 8700.0;
    double m = kDeadZone + (32767.0 - kDeadZone) * std::min(1.0, speed / 800.0);
    return int(v < 0 ? -m : m);
  };
  rx = to_stick(g_mouse.vx);
  ry = to_stick(-g_mouse.vy);
}

float LoadF32(uint8_t* base, uint32_t address) {
  uint32_t bits = PPC_LOAD_U32(address);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}
void StoreF32(uint8_t* base, uint32_t address, float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  PPC_STORE_U32(address, bits);
}

// The game's own test (script function is_player_in_vehicle, 0x824D0A50 ->
// sub_82448010), done with plain memory reads.
bool PlayerInVehicle(uint8_t* base) {
  const uint32_t player = PPC_LOAD_U32(0x8309ABECu);
  if (!player) return false;
  if (PPC_LOAD_U32(player + 3456) != 0) return false;
  const uint32_t vehicle_handle = PPC_LOAD_U32(player + 2496);
  // sub_82448590: getting in / out and similar transitions count as on foot.
  if (vehicle_handle && (PPC_LOAD_U8(player + 2569) & 0x10)) return false;
  const uint32_t state = PPC_LOAD_U32(player + 508);
  if (state == 9 || state == 12) return false;
  // sub_82569630: the handle must name a live vehicle object (type 5).
  if (!vehicle_handle) return false;
  const uint32_t index = vehicle_handle & 0xFFFF;
  if (index >= 4096) return false;
  const uint32_t object = PPC_LOAD_U32(0x830866C8u + 12 + index * 16);
  if (!object) return false;
  return PPC_LOAD_U32(object + 68) == vehicle_handle && PPC_LOAD_U32(object + 72) == 5;
}

// The character creator. Logged live across main menu, creator, gameplay
// and pause menu: 0x827B04D4 is 1 only in the creator (-1 in the front end,
// 0 in play), and 0x839E0DF8 is the active menu screen (0x82FFB7BC is the
// creator screen, 0x82FFB84C the pause menu, 0x82FFB6C0 the main menu).
// The customization slot (0x8309AD70 == 11) stays set during normal play, and
// the creator runs the gameplay camera, so neither of those can tell.
bool CharacterCreationInputActive(uint8_t* base) {
  return PPC_LOAD_U32(0x827B04D4u) == 1 || PPC_LOAD_U32(0x839E0DF8u) == 0x82FFB7BCu;
}

// Tagging (spraying a gang tag: rotate the left stick as shown). The HUD's
// "Press B again to cancel Tagging" prompt (sub_8216C560) tests the player's
// tagging spot at +3700, which is -1 when the player isn't tagging.
bool TaggingActive(uint8_t* base) {
  const uint32_t player = PPC_LOAD_U32(0x8309ABECu);
  return player != 0 && PPC_LOAD_U32(player + 3700) != 0xFFFFFFFFu;
}

struct Pad {
  uint16_t buttons = 0;
  uint8_t lt = 0, rt = 0;
  int lx = 0, ly = 0;
};

#ifdef _WIN32
// Track the in-game pause overlay from the Start-button edge that opens it.
// A live player separates it from the front end. If the overlay is dismissed
// by a menu action instead of Start, the returning gameplay camera clears the
// state below.
// A game screen is open (the game's own test, see the multiplayer note in
// the input hook): help pop-ups, the taxi and subway maps, shops.
bool AnyMenuUp(uint8_t* base) {
  return PPC_LOAD_U32(0x839E0DF8u) != 0 || PPC_LOAD_U32(0x839E0FB0u) != 0 ||
         PPC_LOAD_U32(0x82FFE434u) != 0 || PPC_LOAD_U32(0x82FFE43Cu) != 0;
}

// A tutorial pop-up is on screen ("pushback", the activity intros...). It is
// not a screen (none of the slots above is set, sub_82223320 only shows one
// when no menu is up): sub_82223610 runs the queue at 0x82B8BE88 (head = the
// tutorial's 32-byte record in 0x838FD080), and state 3 at +12 means a page is
// shown and the game is paused (sub_82223178). Each page waits for action 80
// "tutorial continue" or 53, both Start in the bindings (0x8203A448).
bool TutorialShowing(uint8_t* base) {
  const uint32_t tutorial = PPC_LOAD_U32(0x82B8BE88u);
  return tutorial != 0 && PPC_LOAD_U32(tutorial + 12) == 3;
}

// Milliseconds since the gameplay camera last ran (it stops while the game
// is paused by a screen).
long long CameraIdleMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                               g_mouse.last_camera).count();
}

bool UpdatePauseMenuState(uint8_t* base, uint16_t controller_buttons) {
  const bool player_loaded = PPC_LOAD_U32(0x8309ABECu) != 0;
  // Inside the pause menu Esc is Back (B), so only M / Start close it here;
  // leaving through Back is caught by the gameplay camera returning.
  const bool toggle_down = (!g_pause_menu_active && Down(VK_ESCAPE)) || Down('M') ||
                           (controller_buttons & X_INPUT_GAMEPAD_START) != 0;
  if (!player_loaded) {
    g_pause_menu_active = false;
  } else if (TutorialShowing(base)) {
    // Tutorial pages need Start, so Esc stays Start. The game stays paused
    // from one page to the next, so the camera never cleared a pause counted
    // on the first page, and Esc was Back (B) on the second: only M got out.
    // The pause menu can't open meanwhile (it needs the game unpaused).
    g_pause_menu_active = false;
    if (toggle_down && !g_pause_toggle_down) {
      static int logged = 0;
      const uint32_t tutorial = PPC_LOAD_U32(0x82B8BE88u);
      if (logged++ < 20)
        REXLOG_INFO("KBM: Start went to tutorial {} | pause count {} slot A {:08X} Esc {} M {} Enter {}",
                    int32_t(tutorial - 0x838FD080u) / 32, int32_t(PPC_LOAD_U32(0x8370DAE4u)),
                    PPC_LOAD_U32(0x839E0DF8u), Down(VK_ESCAPE), Down('M'), Down(VK_RETURN));
    }
  } else if (toggle_down && !g_pause_toggle_down) {
    // A screen that already paused the game (a help pop-up, a map) takes this
    // Start press itself; no pause menu opens. Counting it as the pause menu
    // made Esc the Back key, and pop-ups that missed the first press could
    // then only be closed with M.
    const bool screen_open = !g_pause_menu_active && AnyMenuUp(base) && CameraIdleMs() > 200 &&
                             !PPC_LOAD_U8(0x8370D991u) && !PPC_LOAD_U8(0x8370D990u);
    if (screen_open) {
      static int logged = 0;
      if (logged++ < 20)
        REXLOG_INFO("KBM: Start went to an open screen | slot A {:08X} slot B {:08X} E434 {:08X} E43C {:08X} vehicle {}",
                    PPC_LOAD_U32(0x839E0DF8u), PPC_LOAD_U32(0x839E0FB0u), PPC_LOAD_U32(0x82FFE434u),
                    PPC_LOAD_U32(0x82FFE43Cu), PlayerInVehicle(base));
    } else {
      g_pause_menu_active = !g_pause_menu_active;
      g_pause_toggled = std::chrono::steady_clock::now();
    }
  }
  g_pause_toggle_down = toggle_down;
  return g_pause_menu_active;
}

bool g_esc_released = false;

Pad ReadKeyboard(uint8_t* base, bool pause_menu, bool player_creation, bool map_screen) {
  Pad p;
  // Taxi and subway maps open while sitting in the vehicle: on-foot keys
  // there (W/S move the cursor instead of driving).
  const bool in_vehicle = PlayerInVehicle(base) && !map_screen;
  auto press = [&](bool down, uint16_t button) {
    if (down) p.buttons |= button;
  };

  // Everywhere.
  // Menus before the player exists (main menu, the multiplayer menus,
  // matchmaking...) show the keyboard glyph set where B is ESC (glyphs.cpp,
  // GlyphContext::kMenu), so Esc is B there like in the pause menu - not
  // Start. M is Start everywhere.
  const bool front_end = PPC_LOAD_U32(0x8309ABECu) == 0;
  press((Down(VK_ESCAPE) && !front_end) || Down('M'), X_INPUT_GAMEPAD_START);
  // Tutorial pop-ups only take Start: Enter turns the page too.
  press(Down(VK_RETURN) && !front_end && TutorialShowing(base), X_INPUT_GAMEPAD_START);
  press(Down(VK_TAB), X_INPUT_GAMEPAD_BACK);
  press(Down(VK_RETURN), X_INPUT_GAMEPAD_A);
  press(Down(VK_BACK) || (Down(VK_ESCAPE) && front_end), X_INPUT_GAMEPAD_B);
  press(Down(VK_UP), X_INPUT_GAMEPAD_DPAD_UP);
  press(Down(VK_DOWN), X_INPUT_GAMEPAD_DPAD_DOWN);
  press(Down(VK_LEFT), X_INPUT_GAMEPAD_DPAD_LEFT);
  press(Down(VK_RIGHT), X_INPUT_GAMEPAD_DPAD_RIGHT);

  // Front end (no player yet): X and Y keys for the menus' X / Y actions
  // (e.g. Select Device), matching the keyboard glyphs shown there.
  if (front_end) {
    press(Down('X'), X_INPUT_GAMEPAD_X);
    press(Down('Y'), X_INPUT_GAMEPAD_Y);
    // Q / E: the tabs at the top of front-end screens (LT / RT, as in the
    // pause menu and player creation), not Back / Y.
    if (Down('Q')) p.lt = 0xFF;
    if (Down('E')) p.rt = 0xFF;
  }

  const int left = Down('A') ? 1 : 0, right = Down('D') ? 1 : 0;
  p.lx = (right - left) * 32767;

  if (!pause_menu) g_esc_released = false;
  if (pause_menu) {
    // Esc is Back here (B), like Backspace; M still closes the menu.
    // (The Esc press that opened the menu must be released first.)
    if (!Down(VK_ESCAPE)) g_esc_released = true;
    if (Down(VK_ESCAPE) && g_esc_released && !Down('M')) p.buttons &= uint16_t(~X_INPUT_GAMEPAD_START);
    press(Down(VK_ESCAPE) && g_esc_released, X_INPUT_GAMEPAD_B);
    const int up = Down('W') ? 1 : 0, down = Down('S') ? 1 : 0;
    p.ly = (up - down) * 32767;
    press(Down(VK_LBUTTON), X_INPUT_GAMEPAD_A);
    press(Down('Y'), X_INPUT_GAMEPAD_Y);  // e.g. Resume
    press(Down('X'), X_INPUT_GAMEPAD_X);
    if (Down('Q')) p.lt = 0xFF;
    if (Down('E')) p.rt = 0xFF;
    return p;
  }

  if (player_creation) {
    // W/S and arrows: up/down. LMB: select. RMB, Tab, Backspace: back.
    press(Down('W'), X_INPUT_GAMEPAD_DPAD_UP);
    press(Down('S'), X_INPUT_GAMEPAD_DPAD_DOWN);
    press(Down(VK_LBUTTON), X_INPUT_GAMEPAD_A);
    press(Down(VK_RBUTTON) || Down(VK_TAB), X_INPUT_GAMEPAD_B);
    p.buttons &= uint16_t(~X_INPUT_GAMEPAD_BACK);
    press(Down('Y'), X_INPUT_GAMEPAD_Y);
    press(Down('X'), X_INPUT_GAMEPAD_X);  // randomize
    if (Down('Q')) p.lt = 0xFF;
    if (Down('E')) p.rt = 0xFF;
    return p;
  }

  // Cutscenes (0x8370D991: a cutscene is playing, see the script function
  // cutscene_play_check_done 824CB740; 0x8370D990: scripted cutscene, set by
  // scripted_cutscene_playing 824DAD78): a mouse click skips, sent as the
  // skip button (Y, or A in some scenes). Pressing every face button and
  // Back at once stopped the Y skip from registering.
  if (PPC_LOAD_U8(0x8370D991u) || PPC_LOAD_U8(0x8370D990u)) {
    if (Down(VK_LBUTTON) || Down(VK_RBUTTON)) p.buttons |= X_INPUT_GAMEPAD_Y;
    if (Down(VK_LBUTTON)) p.buttons |= X_INPUT_GAMEPAD_A;
    return p;
  }

  if (!front_end) {
    press(Down('Q'), X_INPUT_GAMEPAD_B);
    press(Down('E'), X_INPUT_GAMEPAD_Y);
  }
  if (map_screen) press(Down(VK_LBUTTON), X_INPUT_GAMEPAD_A);
  else if (Down(VK_LBUTTON)) p.rt = 0xFF;
  press(Down(VK_MBUTTON) || Down('V'), X_INPUT_GAMEPAD_RIGHT_THUMB);

  if (in_vehicle) {
    press(Down('W'), X_INPUT_GAMEPAD_A);  // accelerate
    press(Down('S'), X_INPUT_GAMEPAD_X);  // brake / reverse
    if (Down(VK_SPACE)) p.lt = 0xFF;       // handbrake
    press(Down(VK_SHIFT), X_INPUT_GAMEPAD_RIGHT_THUMB);  // nitrous
    press(Down(VK_CONTROL), X_INPUT_GAMEPAD_LEFT_THUMB);  // hydraulics
    press(Down('Z') || Down('X'), X_INPUT_GAMEPAD_LEFT_SHOULDER);   // look left
    press(Down('C') || Down('X'), X_INPUT_GAMEPAD_RIGHT_SHOULDER);  // look right
  } else {
    const int up = Down('W') ? 1 : 0, down = Down('S') ? 1 : 0;
    p.ly = (up - down) * 32767;
    if (Down(VK_RBUTTON)) p.lt = 0xFF;                            // secondary attack
    press(Down(VK_SPACE), X_INPUT_GAMEPAD_X);                     // jump
    press(Down(VK_SHIFT), X_INPUT_GAMEPAD_RIGHT_SHOULDER);        // sprint
    press(Down('R'), X_INPUT_GAMEPAD_A);                          // reload / grab weapon
    press(Down('F'), X_INPUT_GAMEPAD_LEFT_SHOULDER);              // kick
    press(Down('C'), X_INPUT_GAMEPAD_LEFT_THUMB);                 // crouch
  }
  return p;
}
#endif

}  // namespace

// For the Discord status (discord_presence.cpp).
bool sr::PlayerDriving(uint8_t* base) { return PlayerInVehicle(base); }
bool sr::PauseMenuOpen() { return g_pause_menu_active; }

double sr::GetMouseSensitivity() { return g_sensitivity.load(std::memory_order_relaxed); }

void sr::SetMouseSensitivity(double sensitivity) {
  g_sensitivity.store(sensitivity, std::memory_order_relaxed);
}

void sr::AddMouseWheel(int delta) {
#ifdef _WIN32
  if (!delta) return;
  std::lock_guard<std::mutex> lock(g_mouse_mutex);
  g_mouse.wheel_y = delta > 0 ? 1 : -1;
  // Keep the virtual stick engaged long enough for the guest's next input
  // update. Wheel events are momentary, while controller input is sampled.
  g_mouse.wheel_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(90);
#else
  (void)delta;
#endif
}

bool sr::CursorReleased() {
#ifdef _WIN32
  return g_cursor_released.load(std::memory_order_relaxed);
#else
  return false;
#endif
}

void sr::SetCursorReleaseListener(std::function<void(bool)> listener) {
#ifdef _WIN32
  std::lock_guard<std::mutex> lock(g_mouse_mutex);
  g_cursor_release_listener = std::move(listener);
#else
  (void)listener;
#endif
}

// Adds the keyboard and mouse to the controller state the game reads.
// Unattended benchmark (file "autobench", see AutoBench below): button presses it needs.
static uint16_t AutoBenchButtons(uint8_t* base);

// XamInputGetState: the SDK's own (the real controllers), then the keyboard
// and mouse on top.
SR_EXPORT_RAW(__imp__XamInputGetState) {
  const uint32_t user_index = ctx.r3.u32;
  const uint32_t state_addr = ctx.r5.u32;
  static PPCFunc* const sdk_get_state = sr::SdkExport(rex::kernel::ExportModule::kXAM, "XamInputGetState");
  if (!sdk_get_state) return;
  sdk_get_state(ctx, base);
#ifdef _WIN32
  static bool base_logged = false;
  if (!base_logged) {
    base_logged = true;
    REXLOG_INFO("KBM guest memory base: 0x{:X}", reinterpret_cast<uintptr_t>(base));
  }
  const uint32_t result = ctx.r3.u32;
  if (!state_addr || result != 0) return;
  if ((user_index & 0xFF) != 0 && (user_index & 0xFF) != 0xFF) return;
  constexpr uint32_t kPlayerPointer = 0x8309ABECu;
  const uint32_t player = PPC_LOAD_U32(kPlayerPointer);
  auto* state = reinterpret_cast<X_INPUT_STATE*>(base + state_addr);
  if (sr::world_studio::EditorHostEnabled() && player == 0) {
    // The editor host should pass through the normal startup movies, then
    // activate the front end's default Continue path without user input.
    // A few separated A-button edges cover both "press start" and Continue;
    // injection stops immediately when the front-end screen changes.
    static std::chrono::steady_clock::time_point main_menu_seen{};
    const bool main_menu = PPC_LOAD_U32(0x839E0DF8u) == 0x82FFB6C0u;
    if (!main_menu) {
      main_menu_seen = {};
    } else {
      const auto now = std::chrono::steady_clock::now();
      if (main_menu_seen.time_since_epoch().count() == 0) main_menu_seen = now;
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - main_menu_seen).count();
      const bool auto_accept = (elapsed >= 700 && elapsed < 850) ||
                               (elapsed >= 1700 && elapsed < 1850) ||
                               (elapsed >= 2700 && elapsed < 2850);
      // Disabled: the first main-menu item is NEW GAME (MAINMENU_NEW, then
      // MAINMENU_LOAD), so pressing A started a new game and the character
      // creator. Skipping the menu needs the load-save path (see HANDOFF).
      (void)auto_accept;
    }
  }
  if (sr::world_studio::EditorHostEnabled()) {
    sr::g_studio_menu_active.store(CharacterCreationInputActive(base) ||
                                   PPC_LOAD_U32(0x839E0DF8u) == 0x82FFB84Cu);
    // Screen changes, to learn the front-end flow (title, main menu, creator).
    static uint32_t last_screen = 0xFFFFFFFFu;
    const uint32_t screen = PPC_LOAD_U32(0x839E0DF8u);
    if (screen != last_screen) {
      static int lines = 0;
      if (lines++ < 200)
        REXLOG_INFO("World Studio: screen {:08X} player {:08X} creator {}", screen, player,
                    CharacterCreationInputActive(base));
      last_screen = screen;
    }
  }
  if (sr::world_studio::EditorHostEnabled() && player != 0 && !sr::world_studio::PlayMode() &&
      PPC_LOAD_U32(player + 72) == 1 && !CharacterCreationInputActive(base)) {
    state->gamepad = {};
    // The game opens its pause menu after loading when its window never had
    // focus (it lives inside the Studio). Close it with short Start presses.
    static std::chrono::steady_clock::time_point pause_seen{};
    if (PPC_LOAD_U32(0x839E0DF8u) == 0x82FFB84Cu) {
      const auto now = std::chrono::steady_clock::now();
      if (pause_seen.time_since_epoch().count() == 0) pause_seen = now;
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - pause_seen).count();
      if (ms >= 400 && (ms % 1000) < 120) state->gamepad.buttons = X_INPUT_GAMEPAD_START;
    } else {
      pause_seen = {};
    }
    return;
  }
  sr::CoopMenuPoll(base);
  {
    // Top-level mode 6 is the System Link lobby, the matches run above it.
    const int32_t mode = int32_t(PPC_LOAD_U32(0x827D578Cu));
    sr::ChatPoll(mode >= 6 && mode <= 31 && PPC_LOAD_U32(0x8309ABECu) != 0);
  }
  if (const uint16_t auto_buttons = AutoBenchButtons(base)) {
    state->gamepad = {};
    state->gamepad.buttons = auto_buttons;
    return;
  }
  std::lock_guard<std::mutex> lock(g_mouse_mutex);
  if (!GameHasFocus()) {
    ReleaseMouseLocked();
    if (g_mouse.windowed && !sr::world_studio::EditorHostEnabled()) SetCursorReleasedLocked(true, "focus lost");
    return;
  }
  if (sr::CoopDialogOpen() || sr::ChatTyping()) {
    // The Join Co-op code box (coop_menu.cpp) reads the keyboard itself; the
    // menus behind it get nothing. (The Quit Game box also answers to the
    // controller's A / B, so it is handed the buttons first.)
    sr::CoopDialogPad(uint16_t(state->gamepad.buttons));
    state->gamepad = {};
    return;
  }
  UpdateCursorReleaseLocked();
  if (sr::photo::Active()) {
    // Photo mode (photo_mode.cpp) has the pad, mouse and wheel; the game gets nothing
    // (not even the co-op menu's Start pulse).
    double dx = 0, dy = 0;
    PollMouseLocked(dx, dy);
    const int wheel = g_mouse.wheel_y;
    g_mouse.wheel_y = 0;
    g_mouse.dx = g_mouse.dy = 0;
    const auto& p = state->gamepad;
    sr::photo::Input(uint16_t(p.buttons), uint8_t(p.left_trigger), uint8_t(p.right_trigger), int16_t(p.thumb_lx),
                     int16_t(p.thumb_ly), int16_t(p.thumb_rx), int16_t(p.thumb_ry), dx, dy, wheel);
    state->gamepad = {};
    return;
  }
  if (sr::CoopResumePulse()) {
    state->gamepad = {};
    state->gamepad.buttons = X_INPUT_GAMEPAD_START;
    return;
  }
  sr::OptionsMenuPoll(base);
  RefreshKeys();
  auto& pad = state->gamepad;
  bool pause_menu = UpdatePauseMenuState(base, uint16_t(pad.buttons));
  const bool player_creation = CharacterCreationInputActive(base);
  {
    static std::chrono::steady_clock::time_point next_log{};
    const auto t = std::chrono::steady_clock::now();
    if (t >= next_log) {
      next_log = t + std::chrono::seconds(3);
      REXLOG_INFO("KBM state: cutscene {}/{} slot {} camera idle {} ms pause {} creator {} player {:08X} | c1 {:X} c2 {:X} c3 {:X} c4 {:X} c5 {:X} c6 {:X} c7 {:X}",
                  PPC_LOAD_U8(0x8370D991u), PPC_LOAD_U8(0x8370D990u), PPC_LOAD_U32(0x8309AD70u),
                  std::chrono::duration_cast<std::chrono::milliseconds>(t - g_mouse.last_camera).count(),
                  pause_menu, player_creation, PPC_LOAD_U32(0x8309ABECu),
                  PPC_LOAD_U32(0x827B04D4u), PPC_LOAD_U32(0x83126E20u), PPC_LOAD_U32(0x839E0DF8u),
                  PPC_LOAD_U32(0x83710258u), PPC_LOAD_U32(0x83117C1Cu), PPC_LOAD_U32(0x83710070u),
                  PPC_LOAD_U32(0x82AD5888u));
      if (const uint32_t pl = PPC_LOAD_U32(0x8309ABECu)) REXLOG_INFO("KBM state: tagging spot {:08X}", PPC_LOAD_U32(pl + 3700));
    }
  }
  // Multiplayer (top-level game mode 0x827D578C: 6 = System Link lobby, above = matches).
  // The player exists there, so the keys would follow the on-foot layout even
  // with a menu on screen. 0x839E0DF8 (the active menu screen) is 0 whenever no
  // menu is open, so in multiplayer any open menu (lobby menu, match pause,
  // results) gets the pause menu layout and menu button pictures; walking
  // around the lobby or playing a match stays on foot. Single player unchanged.
  // Switching lobby tabs replaces the menu screen, so the active screen is 0
  // for a moment: the menu layout is kept until no menu has been open for
  // 400 ms (otherwise the pictures flickered and Q, which is Back on foot,
  // closed the menu). A Q / E held from the menu does nothing on foot until
  // it is released.
  // "A menu is up" is the game's own test (sub_82287F30), not just
  // 0x839E0DF8: menus live in two slots (0x839E0DF8 and 0x839E0FB0, 440
  // bytes each; sub_8228B9D0 opens a screen in whichever is free), plus the
  // two words at 0x82FFE434 / 0x82FFE43C. Lobby screens opened while slot A
  // was busy sit in slot B, which left slot A at 0 for seconds and dropped
  // the lobby to the on-foot keys and pictures.
  const auto any_menu_up = [base] {
    return PPC_LOAD_U32(0x839E0DF8u) != 0 || PPC_LOAD_U32(0x839E0FB0u) != 0 ||
           PPC_LOAD_U32(0x82FFE434u) != 0 || PPC_LOAD_U32(0x82FFE43Cu) != 0;
  };
  // Top-level modes (research/multiplayer-gamemode-restoration.md): 4 free roam, 5 mission, 6 the System
  // Link lobby, and the matches run in the modes after it (a Gangsta Brawl match logged 13), so the match
  // pause menu needs the same menu layout / pictures as the lobby.
  const int32_t top_mode = int32_t(PPC_LOAD_U32(0x827D578Cu));
  const bool multiplayer = top_mode >= 6 && top_mode <= 31 && PPC_LOAD_U32(0x8309ABECu) != 0;
  static std::chrono::steady_clock::time_point mp_menu_seen{};
  static bool mp_block_q = false, mp_block_e = false;
  bool mp_menu = false;
  if (multiplayer && !player_creation) {
    const auto t = std::chrono::steady_clock::now();
    if (any_menu_up()) mp_menu_seen = t;
    mp_menu = mp_menu_seen.time_since_epoch().count() != 0 && t - mp_menu_seen < std::chrono::milliseconds(400);
  }
  {
    static bool logged_mp_menu = false;
    if (multiplayer && mp_menu != logged_mp_menu) {
      logged_mp_menu = mp_menu;
      REXLOG_INFO("KBM multiplayer: {} | slot A {:08X} slot B {:08X} E434 {:08X} E43C {:08X}",
                  mp_menu ? "menu keys" : "on-foot keys", PPC_LOAD_U32(0x839E0DF8u), PPC_LOAD_U32(0x839E0FB0u),
                  PPC_LOAD_U32(0x82FFE434u), PPC_LOAD_U32(0x82FFE43Cu));
    }
  }
  if (mp_menu) {
    mp_block_q = Down('Q');
    mp_block_e = Down('E');
  } else {
    if (!Down('Q')) mp_block_q = false;
    if (!Down('E')) mp_block_e = false;
  }
  if (multiplayer) {
    pause_menu = mp_menu;
    g_pause_menu_active = mp_menu;
  }
  if (player_creation) pause_menu = false;  // Esc in the creator is its own back key
  // In a cutscene the gameplay camera doesn't run, so a pause toggled there
  // (Esc to skip, or a stray Start edge) never got cleared and the mouse
  // clicks went to the pause menu branch instead of skipping. Trust the
  // active menu screen: only the pause menu screen (0x82FFB84C) is a pause.
  if (pause_menu && (PPC_LOAD_U8(0x8370D991u) || PPC_LOAD_U8(0x8370D990u)) &&
      PPC_LOAD_U32(0x839E0DF8u) != 0x82FFB84Cu) {
    pause_menu = false;
    g_pause_menu_active = false;
  }
  // A screen open while sitting in a vehicle with the game paused: the taxi
  // and subway maps. They get the pause map's controls (WASD and the mouse
  // move the cursor, the wheel zooms, a click picks).
  const bool map_screen = !pause_menu && !player_creation && !multiplayer && PPC_LOAD_U32(0x8309ABECu) != 0 &&
                          PlayerInVehicle(base) && any_menu_up() && CameraIdleMs() > 200 &&
                          !PPC_LOAD_U8(0x8370D991u) && !PPC_LOAD_U8(0x8370D990u);
  {
    static bool logged_map = false;
    if (map_screen != logged_map) {
      logged_map = map_screen;
      REXLOG_INFO("KBM: vehicle screen {} | slot A {:08X} slot B {:08X} E434 {:08X} E43C {:08X}", map_screen ? "open" : "closed",
                  PPC_LOAD_U32(0x839E0DF8u), PPC_LOAD_U32(0x839E0FB0u), PPC_LOAD_U32(0x82FFE434u),
                  PPC_LOAD_U32(0x82FFE43Cu));
    }
  }
  Pad k = ReadKeyboard(base, pause_menu, player_creation, map_screen);
  {
    // 1-7 pick a weapon slot directly (PickWeaponSlot at the end).
    static bool was_down[8] = {};
    const bool can_pick = !pause_menu && !player_creation && !map_screen && !mp_menu &&
                          PPC_LOAD_U32(0x8309ABECu) != 0 && !PPC_LOAD_U8(0x8370D991u) &&
                          !PPC_LOAD_U8(0x8370D990u) && !Down('Q');
    for (int i = 1; i <= 7; ++i) {
      const bool d = Down('0' + i);
      if (d && !was_down[i] && can_pick) g_weapon_key.store(i);
      was_down[i] = d;
    }
  }
  if (!pause_menu) {
    // Q / E still held from a multiplayer menu (see above): no Back / Y / radial.
    if (mp_block_q && !Down(VK_BACK)) k.buttons &= uint16_t(~X_INPUT_GAMEPAD_B);
    if (mp_block_e) k.buttons &= uint16_t(~X_INPUT_GAMEPAD_Y);
  }

  auto now = std::chrono::steady_clock::now();
  double poll_dt = std::chrono::duration<double>(now - g_mouse.last_poll).count();
  g_mouse.last_poll = now;
  double dx, dy;
  PollMouseLocked(dx, dy);

  {
    // Button prompts follow the device used last (glyphs.cpp).
    const auto stick = [](int v) { return v > 9000 || v < -9000; };
    const bool controller_used = uint16_t(pad.buttons) != 0 || pad.left_trigger > 40 ||
                                 pad.right_trigger > 40 || stick(int16_t(pad.thumb_lx)) ||
                                 stick(int16_t(pad.thumb_ly)) || stick(int16_t(pad.thumb_rx)) ||
                                 stick(int16_t(pad.thumb_ry));
    const bool kbm_used = k.buttons || k.lt || k.rt || k.lx || k.ly ||
                          std::abs(dx) + std::abs(dy) > 3.0 || g_mouse.wheel_y != 0;
    sr::GlyphContext context = sr::GlyphContext::kOnFoot;
    if (player_creation) context = sr::GlyphContext::kCreator;
    else if (pause_menu || PPC_LOAD_U32(0x8309ABECu) == 0) context = sr::GlyphContext::kMenu;
    else if (PlayerInVehicle(base)) context = sr::GlyphContext::kVehicle;
    sr::GlyphsNoteInput(base, controller_used, kbm_used, context);
  }

  int rx = 0, ry = 0;
  const bool radial = Down('Q') && !pause_menu && !player_creation && !mp_block_q;
  if (radial) {
    // Radial menu: point at an item with the mouse, like Saints Row 2.
    if (!g_mouse.radial_open) {
      g_mouse.radial_open = true;
      g_mouse.radial_x = g_mouse.radial_y = 0;
    }
    g_mouse.radial_x += dx;
    g_mouse.radial_y += dy;
    const double len = std::hypot(g_mouse.radial_x, g_mouse.radial_y);
    constexpr double kRadius = 120.0;
    if (len > kRadius) {
      g_mouse.radial_x *= kRadius / len;
      g_mouse.radial_y *= kRadius / len;
    }
    // The pointer goes out on the right stick, so the left stick (WASD)
    // still moves the player: the radial reads the right stick while it was
    // opened with Q (see the radial hooks at the end).
    if (len > 25.0) {
      rx = int(g_mouse.radial_x / len * 32767.0);
      ry = int(-g_mouse.radial_y / len * 32767.0);
    }
    g_mouse.dx = g_mouse.dy = 0;  // the camera stays still meanwhile
  } else if (mp_menu) {
    // Multiplayer menus are lists without a map: the mouse would only move
    // the selection around, so menus there are keys only (W/S, arrows).
    g_mouse.wheel_y = 0;
    g_mouse.dx = g_mouse.dy = 0;
  } else if (pause_menu || map_screen) {
    // The pause map normally pans with the left stick (and therefore WASD).
    // Feed mouse motion into those same axes; held WASD wins on either axis.
    int mx = 0, my = 0;
    MouseToStickLocked(dx, dy, poll_dt, mx, my);
    if (!k.lx) k.lx = mx;
    if (!k.ly) k.ly = my;
    if (g_mouse.wheel_y && now < g_mouse.wheel_until) {
      // The original pause map zooms with the right stick: up zooms in and
      // down zooms out. The wheel is deliberately ignored outside this menu.
      ry = g_mouse.wheel_y * 32767;
    } else if (now >= g_mouse.wheel_until) {
      g_mouse.wheel_y = 0;
    }
    g_mouse.dx = g_mouse.dy = 0;
  } else if (!player_creation && TaggingActive(base)) {
    // Tagging: moving the mouse in circles turns the left stick the same way
    // (the stick points where the mouse is moving). WASD still works.
    static double tag_vx = 0, tag_vy = 0;
    const double t = std::clamp(poll_dt, 0.001, 0.1);
    const double a = 1.0 - std::exp(-t / 0.05);
    tag_vx += (dx / t - tag_vx) * a;
    tag_vy += (dy / t - tag_vy) * a;
    const double speed = std::hypot(tag_vx, tag_vy);
    if (speed * g_sensitivity.load(std::memory_order_relaxed) > 150.0 && !k.lx && !k.ly) {
      k.lx = int(tag_vx / speed * 32767.0);
      k.ly = int(-tag_vy / speed * 32767.0);
    }
    g_mouse.dx = g_mouse.dy = 0;
  } else if (player_creation) {
    // Character creation uses the right stick horizontally to rotate the
    // preview and vertically to zoom. Feed mouse motion into those axes.
    MouseToStickLocked(dx, dy, poll_dt, rx, ry);
    if (g_mouse.wheel_y && now < g_mouse.wheel_until) {
      ry = g_mouse.wheel_y * 32767;
    } else if (now >= g_mouse.wheel_until) {
      g_mouse.wheel_y = 0;
    }
    g_mouse.dx = g_mouse.dy = 0;
  } else {
    g_mouse.wheel_y = 0;
    g_mouse.radial_open = false;
    g_mouse.dx += dx;
    g_mouse.dy += dy;
    {
      // For mods that steer a view themselves (wml.mouse_look): the mouse,
      // and the controller's right stick, as turning in radians.
      const uint8_t invert = PPC_LOAD_U8(0x829B83F2u);  // bit 0x40 invert X, 0x20 invert Y
      const double k = 0.001 * g_sensitivity.load(std::memory_order_relaxed);
      double yaw = dx * k, pitch = -dy * k;
      auto stick = [](int v) {
        const double s = double(v) / 32767.0;
        return std::abs(s) < 0.24 ? 0.0 : (s - (s > 0 ? 0.24 : -0.24)) / 0.76;
      };
      const double t = std::clamp(poll_dt, 0.0, 0.1);
      yaw += stick(int16_t(pad.thumb_rx)) * 2.5 * t;
      pitch += stick(int16_t(pad.thumb_ry)) * 1.8 * t;
      if (invert & 0x40) yaw = -yaw;
      if (invert & 0x20) pitch = -pitch;
      if (yaw != 0 || pitch != 0) wml::AddMouseLook(yaw, pitch);
    }
    // Fallback for cameras that don't go through the hook below.
    double since_camera = std::chrono::duration<double>(now - g_mouse.last_camera).count();
    if (since_camera > 0.25) {
      MouseToStickLocked(g_mouse.dx, g_mouse.dy, poll_dt, rx, ry);
      g_mouse.dx = g_mouse.dy = 0;
    }
  }

  if (!k.buttons && !k.lt && !k.rt && !k.lx && !k.ly && !rx && !ry) return;

  pad.buttons = uint16_t(pad.buttons) | k.buttons;
  if (k.lt > pad.left_trigger) pad.left_trigger = k.lt;
  if (k.rt > pad.right_trigger) pad.right_trigger = k.rt;
  if (k.lx) pad.thumb_lx = int16_t(std::clamp(k.lx, -32767, 32767));
  if (k.ly) pad.thumb_ly = int16_t(std::clamp(k.ly, -32767, 32767));
  if (rx) pad.thumb_rx = int16_t(rx);
  if (ry) pad.thumb_ry = int16_t(ry);
  // The game ignores a state whose packet number hasn't changed.
  state->packet_number = uint32_t(state->packet_number) + 1;
#endif
}

// ---------------------------------------------------------------------------
// Mouse look
// ---------------------------------------------------------------------------
//
// sub_8210D518 updates the third-person camera once per frame (f1 = frame
// time). Its camera state is at 0x827D9778: +320 is the horizontal and +336
// the vertical turn input, which the player controls fill in from the right
// stick. The turn code (sub_8210CFE0 / sub_8210C9E0, tuned by
// camera_free.xtbl) uses a "slow pan" zone that turns at input x multiplier,
// immediately, and a "fast pan" zone with acceleration for a pegged stick.
// For the mouse the fast zone is switched off and the slow multipliers set to
// 1 for the duration of the call, so the camera turns exactly by the mouse
// movement of this frame.
extern "C" void __imp__sub_8210D518(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8210D518) {
  // World Studio free camera: the game's own camera update would move the
  // camera back every frame (the view flickered between both cameras).
  if (sr::world_studio::OwnsCamera()) {
    sr::world_studio::WriteEditorCamera(base);
    return;
  }
  // Photo mode: its own camera, no game camera update (same flicker).
  if (sr::photo::Active()) {
    sr::photo::AfterCamera(base);
    return;
  }
  constexpr uint32_t kCamera = 0x827D9778;
  constexpr uint32_t kSlowPanH = 0x827D9348, kSlowPanV = 0x827D934C;
  constexpr uint32_t kFastPanThreshold = 0x827D9350;
  constexpr uint32_t kInvertFlags = 0x829B83F2;  // bit 0x40 invert X, 0x20 invert Y

  if (g_radial_kbm) {
    // Q radial open: the right stick carries the mouse pointer (see the
    // radial hooks at the end), so the camera doesn't turn with it.
    StoreF32(base, kCamera + 320, 0.0f);
    StoreF32(base, kCamera + 324, 0.0f);
    StoreF32(base, kCamera + 336, 0.0f);
  }
  double dx = 0, dy = 0;
  {
    std::lock_guard<std::mutex> lock(g_mouse_mutex);
    const auto now = std::chrono::steady_clock::now();
    g_mouse.last_camera = now;
    // Choosing Resume can close the overlay without another Start edge. The
    // gameplay camera returning is the authoritative signal in that path. A
    // short grace period keeps the last gameplay-camera call in the opening
    // frame from immediately undoing the pause state.
    if (g_pause_menu_active && now - g_pause_toggled > std::chrono::milliseconds(250)) {
      g_pause_menu_active = false;
    }
    dx = g_mouse.dx;
    dy = g_mouse.dy;
    g_mouse.dx = g_mouse.dy = 0;
  }
  const double dt = ctx.f1.f64;
  const double mod_turn = wml::TakeCameraTurn();

  // In vehicles the game doesn't clear the turn inputs (+320 / +336)
  // between calls, so a turn from the mouse kept going after the mouse
  // stopped (the view swung off to the side). Clear them when there is no
  // mouse input.
  // Only a turn the mouse wrote is cleared (once): the controller's right
  // stick writes these inputs itself, and clearing them every call stopped
  // the stick from looking around in vehicles.
  const bool in_vehicle = PlayerInVehicle(base);
  static bool mouse_turn_written = false;
  if (dx == 0 && dy == 0 && mod_turn == 0) {
    if (in_vehicle && mouse_turn_written) {
      StoreF32(base, kCamera + 320, 0.0f);
      StoreF32(base, kCamera + 324, 0.0f);
      StoreF32(base, kCamera + 336, 0.0f);
    }
    mouse_turn_written = false;
  }

  if ((dx == 0 && dy == 0 && mod_turn == 0) || !(dt > 0.0001) || dt > 0.5) {
    __imp__sub_8210D518(ctx, base);
    return;
  }

  // Radians per pixel at sensitivity 1.
  constexpr double kRadiansPerPixel = 0.001;
  const double k = kRadiansPerPixel * g_sensitivity.load(std::memory_order_relaxed) / dt;
  const uint8_t invert = PPC_LOAD_U8(kInvertFlags);
  double yaw = dx * k, pitch = -dy * k;
  if (invert & 0x40) yaw = -yaw;
  if (invert & 0x20) pitch = -pitch;
  yaw += mod_turn / dt;
  // A short camera step (dt) made one mouse movement a huge turn speed;
  // in vehicles that threw the view far round in one frame.
  if (in_vehicle) {
    constexpr double kMaxTurn = 6.0;  // radians per second
    yaw = std::clamp(yaw, -kMaxTurn, kMaxTurn);
    pitch = std::clamp(pitch, -kMaxTurn, kMaxTurn);
  }

  // Turn limits from mods (e.g. first person in a vehicle). Which way an
  // input turns the view is learned by comparing the view direction (final
  // camera orientation, row 3 at +104) with the one at the previous call.
  static int yaw_sign = 0, pitch_sign = 0;
  static double last_yaw_in = 0, last_pitch_in = 0, last_view_yaw = 0, last_view_pitch = 0;
  static bool have_last = false;
  {
    const float fx = LoadF32(base, kCamera + 104), fy = LoadF32(base, kCamera + 108),
                fz = LoadF32(base, kCamera + 112);
    const double view_yaw = std::atan2(fx, fz), view_pitch = std::asin(std::clamp(fy, -1.0f, 1.0f));
    if (have_last) {
      double dyaw = view_yaw - last_view_yaw;
      while (dyaw > 3.14159265) dyaw -= 6.2831853;
      while (dyaw < -3.14159265) dyaw += 6.2831853;
      const double dpitch = view_pitch - last_view_pitch;
      // Votes rather than the last sample: in a vehicle the view also turns
      // with the vehicle, and a single wrong sample flipped the sign, which
      // then blocked turning back from the limit (the view locked up).
      static int yaw_votes = 0, pitch_votes = 0;
      if (std::abs(last_yaw_in) > 1e-3 && std::abs(dyaw) > 1e-3)
        yaw_votes = std::clamp(yaw_votes + (((dyaw > 0) == (last_yaw_in > 0)) ? 1 : -1), -200, 200);
      if (std::abs(last_pitch_in) > 1e-3 && std::abs(dpitch) > 1e-3)
        pitch_votes = std::clamp(pitch_votes + (((dpitch > 0) == (last_pitch_in > 0)) ? 1 : -1), -200, 200);
      yaw_sign = yaw_votes > 0 ? 1 : yaw_votes < 0 ? -1 : 0;
      pitch_sign = pitch_votes > 0 ? 1 : pitch_votes < 0 ? -1 : 0;
    }
    last_view_yaw = view_yaw; last_view_pitch = view_pitch; have_last = true;
  }
  wml::CameraLimit limit;
  if (wml::GetCameraLimit(limit)) {
    if (yaw_sign && ((limit.yaw > limit.yaw_limit && yaw * yaw_sign > 0) ||
                     (limit.yaw < -limit.yaw_limit && yaw * yaw_sign < 0))) yaw = 0;
    if (pitch_sign && ((limit.pitch > limit.pitch_up && pitch * pitch_sign > 0) ||
                       (limit.pitch < -limit.pitch_down && pitch * pitch_sign < 0))) pitch = 0;
  }
  last_yaw_in = yaw; last_pitch_in = pitch;

  const float slow_h = LoadF32(base, kSlowPanH), slow_v = LoadF32(base, kSlowPanV);
  const float threshold = LoadF32(base, kFastPanThreshold);
  StoreF32(base, kSlowPanH, 1.0f);
  StoreF32(base, kSlowPanV, 1.0f);
  StoreF32(base, kFastPanThreshold, 1.0e6f);
  StoreF32(base, kCamera + 320, float(yaw));
  StoreF32(base, kCamera + 324, 0.0f);
  StoreF32(base, kCamera + 336, float(pitch));
  mouse_turn_written = true;
  __imp__sub_8210D518(ctx, base);
  StoreF32(base, kSlowPanH, slow_h);
  StoreF32(base, kSlowPanV, slow_v);
  StoreF32(base, kFastPanThreshold, threshold);
}

// World Studio editor host: skip the main menu by loading the newest save.
// The main menu's update (sub_822861F0, from its screen table at 0x8205EC8C)
// runs every frame while it is shown. Its LOAD GAME item (jump table entry 1)
// only sets mode 0x827AF780 = 0, 0x8300FD3C/40 = 4 and front-end state 44;
// the load list's A press (sub_822BCDD8, mode 0) then sets 0x8370DDA0 = 1,
// calls sub_822BF470(1) (load_save_file_to_memory + apply, entry index at
// 0x8300FD38) and sub_82284600 (leave the front end, start loading).
// sub_822BB4E0 fills the list: count 0x836FE1DC, entries 0x8300FFD0 (312
// bytes: XCONTENT_DATA + corrupt flags +308/+309), sorted newest first.
extern "C" void __imp__sub_822861F0(PPCContext& ctx, uint8_t* base);
extern "C" void sub_822BB4E0(PPCContext& ctx, uint8_t* base);
extern "C" void sub_822BF470(PPCContext& ctx, uint8_t* base);
extern "C" void sub_82284600(PPCContext& ctx, uint8_t* base);
// Newest good save in the load list, or -1.
static int32_t NewestSave(uint8_t* base) {
  const int32_t count = int32_t(PPC_LOAD_U32(0x836FE1DCu));
  for (int32_t i = 0; i < count && i < 24; ++i) {
    const uint32_t e = 0x8300FFD0u + uint32_t(i) * 312u;
    if (PPC_LOAD_U8(e + 308) == 0 && PPC_LOAD_U8(e + 309) == 0) return i;
  }
  return -1;
}

// Loads entry `pick` the way the load list's A press does from the main menu.
static bool LoadSave(PPCContext& ctx, uint8_t* base, int32_t pick) {
  PPC_STORE_U32(0x827AF780u, 0);
  PPC_STORE_U32(0x8300FD38u, uint32_t(pick));
  PPC_STORE_U8(0x8370DDA0u, 1);
  ctx.r3.u64 = 1;
  sub_822BF470(ctx, base);
  const bool loaded = (ctx.r3.u32 & 0xFF) != 0;
  REXLOG_INFO("World Studio: save {} load {}", pick, loaded ? "started" : "failed");
  if (loaded) sub_82284600(ctx, base);
  return loaded;
}

// Unattended benchmark: a file named "autobench" next to the exe loads the
// newest save like the World Studio host does; the Benchmark mod then runs by
// itself (modding/mods/Benchmark).
static bool AutoBench() {
  static int on = -1;
  if (on < 0) {
    FILE* f = std::fopen("autobench", "rb");
    on = f ? 1 : 0;
    if (f) std::fclose(f);
  }
  return on == 1;
}

static bool g_auto_load_pending = false;  // the load screen was opened for us
static std::chrono::steady_clock::time_point g_auto_load_since{};

// On the load screen the save device isn't chosen yet ("You must select a
// storage device"): press X (SELECT DEVICE) once a second until it is. In the
// world: close a pause menu the game opens by itself (window without focus)
// with short Start presses.
static uint16_t AutoBenchButtons(uint8_t* base) {
  if (!AutoBench()) return 0;
  const auto now = std::chrono::steady_clock::now();
  // Load screen: X until a device is chosen, then A on the list (newest save
  // first) until the screen changes, for at most 60 s.
  static uint32_t load_screen = 0;
  static bool load_done = false;
  static std::chrono::steady_clock::time_point device_at{};
  if (!load_done && g_auto_load_since.time_since_epoch().count() != 0 && PPC_LOAD_U32(0x8309ABECu) == 0) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_auto_load_since).count();
    if (ms > 60000) {
      load_done = true;
      return 0;
    }
    const uint32_t screen = PPC_LOAD_U32(0x839E0DF8u);
    if (PPC_LOAD_U32(0x827AE154u) == 0xFFFFFFFFu) {
      load_screen = screen;
      return (ms >= 800 && (ms % 1000) < 120) ? uint16_t(0x4000) /* X */ : uint16_t(0);
    }
    if (device_at.time_since_epoch().count() == 0) {
      device_at = now;
      REXLOG_INFO("Autobench: save device {:08X} chosen, screen {:08X}", PPC_LOAD_U32(0x827AE154u), screen);
    }
    if (load_screen && screen != load_screen) {
      load_done = true;
      REXLOG_INFO("Autobench: load screen left (screen {:08X})", screen);
      return 0;
    }
    const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - device_at).count();
    return (since >= 2500 && (since % 1500) < 120) ? uint16_t(0x1000) /* A */ : uint16_t(0);
  }
  static std::chrono::steady_clock::time_point pause_seen{};
  if (PPC_LOAD_U32(0x8309ABECu) != 0 && PPC_LOAD_U32(0x839E0DF8u) == 0x82FFB84Cu) {
    if (pause_seen.time_since_epoch().count() == 0) pause_seen = now;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - pause_seen).count();
    return (ms >= 1500 && (ms % 1000) < 120) ? uint16_t(0x0010) /* Start */ : uint16_t(0);
  }
  pause_seen = {};
  return 0;
}

PPC_FUNC(sub_822861F0) {
  // At the main menu the save device isn't chosen yet (the list comes back
  // empty), so open the LOAD GAME screen the way its menu item does (jump
  // table entry 1: mode 0x827AF780 = 0, 0x8300FD3C/40 = 4, front-end state
  // 0x8370DDB0 = 44) and load the newest save from there (sub_822BCDD8).
  static bool done = false;
  static std::chrono::steady_clock::time_point first{};
  if (!done && (sr::world_studio::EditorHostEnabled() || AutoBench())) {
    const auto now = std::chrono::steady_clock::now();
    if (first.time_since_epoch().count() == 0) first = now;
    static bool logged = false;
    if (!logged) { logged = true; REXLOG_INFO("World Studio: main menu seen, user {}", PPC_LOAD_U8(0x827ADEC2u)); }
    if (now - first >= std::chrono::milliseconds(300) && PPC_LOAD_U8(0x827ADEC2u) != 0xFF) {
      done = true;
      PPC_STORE_U32(0x827AF780u, 0);
      PPC_STORE_U32(0x8300FD3Cu, 4);
      PPC_STORE_U32(0x8300FD40u, 4);
      PPC_STORE_U32(0x8370DDB0u, 44);
      g_auto_load_pending = true;
      g_auto_load_since = now;
      REXLOG_INFO("World Studio: main menu -> load screen (user {}, device {:08X})",
                  PPC_LOAD_U8(0x827ADEC2u), PPC_LOAD_U32(0x827AE154u));
      ctx.r3.u64 = 1;
      return;
    }
    if (now - first > std::chrono::seconds(20)) done = true;
  }
  // Join Co-op row (coop_menu.cpp).
  if (sr::CoopMainMenuPre(ctx, base)) return;
  __imp__sub_822861F0(ctx, base);
  sr::CoopMainMenuPost(ctx, base);
}

// Load list screen update (A press handler etc.). Loads the newest save once
// the list has been filled after the editor host opened this screen.
extern "C" void __imp__sub_822BCDD8(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_822BCDD8) {
  if (g_auto_load_pending) {
    const auto waited = std::chrono::steady_clock::now() - g_auto_load_since;
    const int32_t pick = NewestSave(base);
    if (pick >= 0 && waited > std::chrono::milliseconds(300)) {
      g_auto_load_pending = false;
      REXLOG_INFO("World Studio: load screen has {} saves, loading entry {}", PPC_LOAD_U32(0x836FE1DCu), pick);
      if (LoadSave(ctx, base, pick)) return;
    } else if (waited > std::chrono::seconds(AutoBench() ? 40 : 15)) {
      g_auto_load_pending = false;
      REXLOG_INFO("World Studio: load screen still has no saves after 15 s, left to the user");
    }
  }
  __imp__sub_822BCDD8(ctx, base);
}

// ---------------------------------------------------------------------------
// Radial menu (Q) without pausing
// ---------------------------------------------------------------------------
//
// The weapon radial is a screen with open (sub_8229DA78), update
// (sub_8229DFB0) and close (sub_8229DD58) functions. Open pauses the game
// (sub_8220C778) and close unpauses it (sub_8220C868), both only when the
// "pause_on_weapon_switch" flag at 0x8370DED5 is set; the player controls
// (sub_8216A038) do nothing while the game is paused, so nobody could move.
// When Q opened the radial the flag reads 0 for open and close (the same
// decision for both, so the pause count stays balanced).
//
// The update picks the item from the left stick. With Q the mouse pointer
// goes out on the right stick (above) and the update sees the right stick in
// the left stick's place, so only the mouse picks and WASD keeps moving the
// player. The camera hook ignores the right stick meanwhile.
namespace {
constexpr uint32_t kPauseOnWeaponSwitch = 0x8370DED5u;
}

extern "C" void __imp__sub_8229DA78(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8229DA78) {
#ifdef _WIN32
  g_radial_kbm = GameHasFocus() && Down('Q');
#endif
  if (!g_radial_kbm) {
    __imp__sub_8229DA78(ctx, base);
    return;
  }
  const uint8_t pause = PPC_LOAD_U8(kPauseOnWeaponSwitch);
  PPC_STORE_U8(kPauseOnWeaponSwitch, 0);
  __imp__sub_8229DA78(ctx, base);
  PPC_STORE_U8(kPauseOnWeaponSwitch, pause);
}

extern "C" void __imp__sub_8229DD58(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8229DD58) {
  const bool kbm = g_radial_kbm;
  g_radial_kbm = false;
  if (!kbm) {
    __imp__sub_8229DD58(ctx, base);
    return;
  }
  const uint8_t pause = PPC_LOAD_U8(kPauseOnWeaponSwitch);
  PPC_STORE_U8(kPauseOnWeaponSwitch, 0);
  __imp__sub_8229DD58(ctx, base);
  PPC_STORE_U8(kPauseOnWeaponSwitch, pause);
}

extern "C" void __imp__sub_8229DFB0(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8229DFB0) {
  if (!g_radial_kbm) {
    __imp__sub_8229DFB0(ctx, base);
    return;
  }
  // The stick reader sub_8216F128 takes the sticks from 0x83710690: two
  // floats per stick (+0 / +4 and +40 / +44) with "centred" bytes (+36 / +37
  // and +76 / +77). For this call the right stick (the mouse pointer) is put
  // in the left stick's place, so the radial follows the mouse and not WASD.
  constexpr uint32_t kSticks = 0x83710690u;
  uint8_t saved[80];
  std::memcpy(saved, base + kSticks, sizeof(saved));
  std::memcpy(base + kSticks + 0, saved + 40, 8);
  base[kSticks + 36] = saved[76];
  base[kSticks + 37] = saved[77];
  g_in_radial_update = true;
  __imp__sub_8229DFB0(ctx, base);
  g_in_radial_update = false;
  std::memcpy(base + kSticks + 0, saved + 0, 8);
  base[kSticks + 36] = saved[36];
  base[kSticks + 37] = saved[37];
}

// ---------------------------------------------------------------------------
// 1-7: weapon slots without the radial
// ---------------------------------------------------------------------------
//
// The radial's slots are 10 words at 0x82FFE658, filled from the player's
// inventory by sub_8229CD70 (slot = weapon class through sub_823F7958:
// 0 fists / pimp slap (-1 = unarmed), 1 melee, 2 pistol, 3 SMG, 4 shotgun,
// 5 rifle, 6 launcher, 7 thrown). Closing the radial (sub_8229DD58) equips
// the slot whose index is at 0x8370DE98, unless 0x8370DE69 (cancelled) is
// set or an item is chosen at 0x82FFE654. A key fills those the way the
// radial does and runs the close, without the unpause (flag 0x8370DED5 = 0).
// Runs after the player controls (sub_8216A038) on the game thread.
extern "C" void sub_8229CD70(PPCContext& ctx, uint8_t* base);

namespace {
void PickWeaponSlot(PPCContext& ctx, uint8_t* base, int key) {
  constexpr uint32_t kSlots = 0x82FFE658u;
  const uint32_t player = PPC_LOAD_U32(0x8309ABECu);
  if (!player || PPC_LOAD_U32(0x8370DAE4u) != 0) return;  // no player / game paused
  sub_8229CD70(ctx, base);
  int slot = key;  // 2 pistol ... 7 thrown
  if (key == 1) {
    // Melee; fists when there is none or it is already in hand.
    const uint32_t melee = PPC_LOAD_U32(kSlots + 4);
    slot = (melee == 0 || melee == PPC_LOAD_U32(player + 3548)) ? 0 : 1;
  }
  if (PPC_LOAD_U32(kSlots + slot * 4) == 0) return;  // nothing in that slot
  PPC_STORE_U32(0x82FFE654u, 0);
  PPC_STORE_U8(0x8370DE69u, 0);
  PPC_STORE_U32(0x8370DE98u, uint32_t(slot));
  const uint8_t pause = PPC_LOAD_U8(kPauseOnWeaponSwitch);
  PPC_STORE_U8(kPauseOnWeaponSwitch, 0);
  __imp__sub_8229DD58(ctx, base);
  PPC_STORE_U8(kPauseOnWeaponSwitch, pause);
}
}  // namespace

namespace sr {
void MusicUpdate(PPCContext& ctx, uint8_t* base);  // music_player.cpp
}

extern "C" void __imp__sub_8216A038(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8216A038) {
  __imp__sub_8216A038(ctx, base);
  {
    const uint64_t r3 = ctx.r3.u64;
    const double f1 = ctx.f1.f64;
    sr::MusicUpdate(ctx, base);
    ctx.r3.u64 = r3;
    ctx.f1.f64 = f1;
  }
  if (const int key = g_weapon_key.exchange(0)) {
    const uint64_t r3 = ctx.r3.u64;
    const double f1 = ctx.f1.f64;
    PickWeaponSlot(ctx, base, key);
    ctx.r3.u64 = r3;
    ctx.f1.f64 = f1;
  }
}
