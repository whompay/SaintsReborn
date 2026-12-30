// PC settings rows in the game's own OPTIONS > DISPLAY menu.
//
// sub_82347478 builds the Display list. Each row is added with
// sub_8228BAB0(label, item, type, -1, 1, 0); Mini Map View is a selector item
// (static at 0x8282B16C, vtable 0x82068024) whose choices are added with
// sub_82291A58: +16 + 4i choice text, +272 + 4i choice id (-1), +528 + 4i
// colour, +784 number of choices, +788 the chosen one, byte +792 = 1. Texts are
// UTF-16 big-endian with a 0 terminator.
//
// Right after the game adds the Mini Map View row, our rows are added with
// selectors of our own in guest memory (so they sit above Restore to
// Defaults). Left / right change a row's choice; most rows apply it at once
// (polled from the input hook). Resolution applies with A / Enter: the D3D12
// driver's RexSetDrawResolutionScale export has the command processor rebuild
// its context with the new scale at the end of the frame (IssueSwap); the
// gpu.resolution_scale settings themselves apply only at start-up.
//
// Settings are saved next to the exe and read at start-up:
//   res_scale.txt (1-3), start_windowed (file = windowed), vsync (file = on),
//   fps_cap.txt, show_fps (file = shown), aspect.txt (4:3 ... 21:9, read at
//   start-up; the old widescreen_off file counts as 4:3), draw_distance.txt
//   (0-2), mouse_sensitivity.txt, aim_assist_off (file = aim assist off).
//
// Lighting rows: Lighting Style / Ambient Occlusion / Bloom / Exposure / Haze
// rewrite the scene_post switch file (and scene_post.off for Style = Off).
// The Direct3D 12 driver's scene post pass (scene_post.cpp in the SDK patches)
// reads that file again every 120 frames, so a change shows within a second
// or two, also from the pause menu. Without the file the pass is off: the
// original lighting. Tokens the menu does not own (ao_radius=40, debug
// switches) are kept.

#include "options_menu.h"
#include "sr_call_frame.h"
#include "sr_settings.h"
#include "sr_runtime.h"

#include "coop_menu.h"
#include "kbm.h"
#include "native_renderer_bridge.h"
#include "perf_monitor.h"
#include "saintsrow_config.h"
#include "saintsrow_init.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <rex/logging/log_category.h>

#include <windows.h>

namespace {

constexpr uint32_t kMiniMapItem = 0x8282B16Cu;
constexpr uint32_t kSelectorVtable = 0x82068024u;
constexpr uint32_t kDefaultChoiceColour = 0x82816CF0u;  // what Mini Map View passes (lwz 27888 of 0x8281)
// The game object is 808 bytes (Mini Map View at 0x8282B16C, the next static at
// 0x8282B494); +800..807 are written while the selector animates, so the texts
// start well after it.
constexpr uint32_t kItemSize = 1024;
constexpr uint32_t kRowMemory = 2048;              // item + texts per row
constexpr uint32_t kWidescreenFlag = 0x8370D672u;  // set by sub_82184260 from the video mode; read by
                                                   // the camera FOV (sub_8210A860) every frame

bool FileExists(const char* name) {
  if (FILE* f = std::fopen(name, "rb")) {
    std::fclose(f);
    return true;
  }
  return false;
}
// Aspect ratio (Display > Aspect Ratio, aspect.txt). Read once at start-up:
// the game makes its frame buffers when it starts, so a change applies after
// a restart. The frame stays 720 lines tall and its width follows the ratio
// (render_fixes.cpp); the window shows it at that shape (presenter cvars
// present_aspect_x / present_aspect_y). Wider than 21:9 doesn't fit the
// 10 MB of EDRAM in one pass.
struct AspectChoice {
  const char* name;
  int x, y;
};
constexpr AspectChoice kAspects[] = {{"4:3", 4, 3},   {"5:4", 5, 4},   {"3:2", 3, 2},
                                     {"16:10", 16, 10}, {"16:9", 16, 9}, {"21:9", 21, 9}};
constexpr int kAspectCount = int(sizeof(kAspects) / sizeof(kAspects[0]));
constexpr int kAspectDefault = 4;  // 16:9

int ReadAspectChoice();

void SetFileExists(const char* name, bool exists) {
  if (exists) {
    if (FILE* f = std::fopen(name, "wb")) std::fclose(f);
  } else {
    std::remove(name);
  }
}

int ReadAspectChoice() {
  if (FILE* f = std::fopen("aspect.txt", "rb")) {
    char buf[16] = {};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    std::string text(buf, n);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    for (int i = 0; i < kAspectCount; ++i)
      if (text == kAspects[i].name) return i;
  }
  if (FileExists("widescreen_off")) return 0;  // the old Widescreen: Off row
  return kAspectDefault;
}
const int g_aspect_running = ReadAspectChoice();

// Low resolutions (Display > Resolution, frame_size.txt, read at start-up): a
// smaller 4:3 frame. 640 x 480 is the game's own SD (4:3 TV) mode.
struct FrameChoice {
  const char* name;
  int w, h;
};
constexpr FrameChoice kFrames[] = {{"640x480", 640, 480}, {"800x600", 800, 600}};
constexpr int kFrameCount = int(sizeof(kFrames) / sizeof(kFrames[0]));
int ReadFrameChoice() {
  if (FILE* f = std::fopen("frame_size.txt", "rb")) {
    char buf[16] = {};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    std::string text(buf, n);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    for (int i = 0; i < kFrameCount; ++i)
      if (text == kFrames[i].name) return i;
  }
  return -1;
}
const int g_frame_running = ReadFrameChoice();
float AspectRatioOf(int i) { return float(kAspects[i].x) / float(kAspects[i].y); }

int ReadScaleFile() {
  int scale = 2;
  if (FILE* f = std::fopen("res_scale.txt", "rb")) {
    int v = 0;
    if (std::fscanf(f, "%d", &v) == 1 && v >= 1 && v <= 3) scale = v;
    std::fclose(f);
  }
  return scale;
}

// The scale in use (main.cpp reads the same file once at start-up).
int g_running_scale = ReadScaleFile();
sr::OptionsHost g_host;

constexpr int kFpsCaps[] = {30, 60, 90, 120, 144, 0};
constexpr double kSensitivities[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 2.5, 3.0, 4.0};

constexpr uint32_t kShadowSetting = 0x827D6C90u;  // r_shadows (u32)
uint32_t GuestShadowSetting() {
  uint8_t* base = sr::GuestBase();
  uint32_t v;
  std::memcpy(&v, base + kShadowSetting, 4);
  return __builtin_bswap32(v);
}
void SetGuestShadowSetting(uint32_t v) {
  uint8_t* base = sr::GuestBase();
  const uint32_t be = __builtin_bswap32(v);
  std::memcpy(base + kShadowSetting, &be, 4);
}

// Draw distance: everything the game fades out by distance (detailed buildings,
// trees, props, people, cars) is measured with sub_821287B0, camera distance x
// the constant at 0x82089A60 (0.76975), which nothing else reads. A smaller
// constant draws all of it from further away.
constexpr uint32_t kDistanceFactor = 0x82089A60u;
constexpr float kDistanceOriginal = 0.76975f;
constexpr float kDistanceScale[] = {1.0f, 0.75f, 0.5f};  // 1x, 1.33x and 2x as far
int ReadDrawDistance() {
  int v = 0;
  if (FILE* f = std::fopen("draw_distance.txt", "rb")) {
    if (std::fscanf(f, "%d", &v) != 1 || v < 0 || v > 2) v = 0;
    std::fclose(f);
  }
  return v;
}
int g_draw_distance = 0;
void SetGuestDrawDistance(uint8_t* base, int choice) {
  static float original = 0.0f;
  uint8_t* at = base + kDistanceFactor + SrHostOffset(kDistanceFactor);
  uint32_t be;
  if (original == 0.0f) {
    std::memcpy(&be, at, 4);
    be = __builtin_bswap32(be);
    std::memcpy(&original, &be, 4);
  }
  // Another build of the game, or a mod that has set it: leave it alone.
  if (std::fabs(original - kDistanceOriginal) > 0.0001f) return;
  const float v = original * kDistanceScale[choice];
  std::memcpy(&be, &v, 4);
  be = __builtin_bswap32(be);
  DWORD old;
  if (!VirtualProtect(at, 4, PAGE_READWRITE, &old)) return;
  std::memcpy(at, &be, 4);
  VirtualProtect(at, 4, old, &old);
  g_draw_distance = choice;
}

// Aim assist (controller): the game's console toggles aim_assist_slow (the
// crosshair slows down over a target, byte 0x827ACBD5) and aim_assist_steer
// (it is pulled toward the target, byte 0x827ACBD6), handlers sub_82486738 /
// sub_82486868; both on by default. Off = the file aim_assist_off next to the exe.
constexpr uint32_t kAimAssistSlow = 0x827ACBD5u, kAimAssistSteer = 0x827ACBD6u;
int g_aim_assist = -1;  // -1 = not read yet
bool AimAssistOn() {
  if (g_aim_assist < 0) g_aim_assist = FileExists("aim_assist_off") ? 0 : 1;
  return g_aim_assist == 1;
}
void SetGuestAimAssist(uint8_t* base, bool on) {
  base[kAimAssistSlow] = on ? 1 : 0;
  base[kAimAssistSteer] = on ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Lighting (scene_post) rows. The file holds space separated tokens
// (key=value or a bare switch); see scene_post.cpp ParseOptions.
// ---------------------------------------------------------------------------
std::vector<std::string> SplitTokens(const std::string& text) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : text) {
    if (c == ' ' || c == ',' || c == '\n' || c == '\r' || c == '\t') {
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}
std::string TokenKey(const std::string& t) {
  const size_t eq = t.find('=');
  return eq == std::string::npos ? t : t.substr(0, eq);
}
std::string TokenValue(const std::string& t) {
  const size_t eq = t.find('=');
  return eq == std::string::npos ? std::string() : t.substr(eq + 1);
}
std::string ReadSmallFile(const char* name, bool* exists = nullptr) {
  std::string out;
  FILE* f = std::fopen(name, "rb");
  if (exists) *exists = f != nullptr;
  if (!f) return out;
  char buf[512];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < 4096) out.append(buf, n);
  std::fclose(f);
  return out;
}
// Written to a temporary file and moved over the old one, so the GPU thread
// never reads a half-written file.
void WriteFileAtomic(const char* name, const std::string& text) {
  const std::string tmp = std::string(name) + ".tmp";
  if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
#ifdef _WIN32
    if (!MoveFileExA(tmp.c_str(), name, MOVEFILE_REPLACE_EXISTING)) std::remove(tmp.c_str());
#else
    std::rename(tmp.c_str(), name);
#endif
  }
}

constexpr const char* kLightStyles[] = {"off", "classic", "subtle", "modern", "cinematic"};
constexpr int kLightStyleCount = 5;
constexpr int kLightStyleDefault = 3;  // modern = scene_post.cpp's default preset
constexpr float kExposures[] = {0.8f, 0.9f, 1.0f, 1.1f, 1.2f};

// One menu choice per row; 0 = "Default" (whatever the style sets) except
// for Style itself and Exposure (index 2 = 1.0 = default).
struct Lighting {
  int style = kLightStyleDefault;
  int ao = 0;        // Default / Off / Low / High
  int bloom = 0;     // Default / Off / Low / High
  int exposure = 2;  // -2 .. +2
  int haze = 0;      // Default / Off / Heavy
};
// Keys the menu owns (removed from the file before it adds its own).
bool LightingKey(const std::string& k) {
  return k == "preset" || k == "noao" || k == "ao" || k == "ao_strength" || k == "nobloom" || k == "bloom" ||
         k == "bloom_strength" || k == "exposure" || k == "nohaze" || k == "haze";
}
bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }

Lighting ReadLighting() {
  Lighting l;
  bool exists = false;
  const std::string text = ReadSmallFile("scene_post", &exists);
  if (!exists || FileExists("scene_post.off")) l.style = 0;
  for (const std::string& t : SplitTokens(text)) {
    const std::string k = TokenKey(t), v = TokenValue(t);
    const float f = v.empty() ? 0.0f : float(std::atof(v.c_str()));
    if (k == "preset" && l.style != 0) {
      for (int i = 1; i < kLightStyleCount; ++i)
        if (v == kLightStyles[i]) l.style = i;
    } else if (k == "noao") {
      l.ao = 1;
    } else if (k == "ao_strength") {
      l.ao = Near(f, 0.8f) ? 2 : Near(f, 2.0f) ? 3 : l.ao;
    } else if (k == "nobloom") {
      l.bloom = 1;
    } else if (k == "bloom_strength") {
      l.bloom = Near(f, 0.12f) ? 2 : Near(f, 0.55f) ? 3 : l.bloom;
    } else if (k == "exposure") {
      for (int i = 0; i < 5; ++i)
        if (Near(f, kExposures[i])) l.exposure = i;
    } else if (k == "nohaze") {
      l.haze = 1;
    } else if (k == "haze") {
      if (Near(f, 0.6f)) l.haze = 2;
    }
  }
  return l;
}

void WriteLighting(const Lighting& l) {
  // Keep the tokens the menu doesn't own (tuning such as ao_radius=40).
  // Style Off keeps the preset that was set, so switching back on restores it.
  std::string text, preset = kLightStyles[l.style == 0 ? kLightStyleDefault : l.style];
  for (const std::string& t : SplitTokens(ReadSmallFile("scene_post"))) {
    if (!LightingKey(TokenKey(t))) text += t + " ";
    else if (l.style == 0 && TokenKey(t) == "preset" && !TokenValue(t).empty()) preset = TokenValue(t);
  }
  text += "preset=" + preset;
  static const char* const kAo[] = {"", " noao", " ao_strength=0.8", " ao_strength=2.0"};
  static const char* const kBloom[] = {"", " nobloom", " bloom_strength=0.12", " bloom_strength=0.55"};
  static const char* const kHaze[] = {"", " nohaze", " haze=0.6"};
  text += kAo[l.ao < 0 || l.ao > 3 ? 0 : l.ao];
  text += kBloom[l.bloom < 0 || l.bloom > 3 ? 0 : l.bloom];
  if (l.exposure != 2 && l.exposure >= 0 && l.exposure < 5) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), " exposure=%.2f", kExposures[l.exposure]);
    text += buf;
  }
  text += kHaze[l.haze < 0 || l.haze > 2 ? 0 : l.haze];
  text += "\n";
  WriteFileAtomic("scene_post", text);
  // Style Off: scene_post.off wins in the SDK (the file keeps the settings).
  SetFileExists("scene_post.off", l.style == 0);
}
template <typename F>
void ChangeLighting(F change) {
  Lighting l = ReadLighting();
  change(l);
  WriteLighting(l);
}

struct Row {
  const char* label;
  std::vector<std::string> choices;
  int (*current)();       // choice to show when the list is built
  void (*apply)(int);     // apply a choice
  bool confirm;           // apply with A / Enter (else at once)
  uint32_t item = 0;      // guest selector
  uint32_t label_text = 0;
  std::vector<uint32_t> choice_text;
  int applied = -1;       // last applied / shown choice
};

std::vector<Row>& Rows() {
  static std::vector<Row> rows = {
      {"Resolution",
       {"640 x 480 (restart)", "800 x 600 (restart)", "1280 x 720 (native)", "2560 x 1440 (2x)",
        "3840 x 2160 (3x)"},
       [] {
         const int frame = ReadFrameChoice();
         return frame >= 0 ? frame : kFrameCount + g_running_scale - 1;
       },
       [](int c) {
         if (c < kFrameCount) {
           // A low resolution: a smaller frame after a restart, drawn at 1x.
           if (FILE* f = std::fopen("frame_size.txt", "wb")) {
             std::fprintf(f, "%s\n", kFrames[c].name);
             std::fclose(f);
           }
           c = kFrameCount;
         } else {
           std::remove("frame_size.txt");
         }
         const int scale = c - kFrameCount + 1;
         if (FILE* f = std::fopen("res_scale.txt", "wb")) {
           std::fprintf(f, "%d\n", scale);
           std::fclose(f);
         }
         if (scale == g_running_scale) return;
         // While running only the D3D12 driver can change it (another driver: from the next start).
         using SetScaleFn = void (*)(uint32_t, uint32_t);
         HMODULE gpu = GetModuleHandleW(native_renderer_bridge::kGpuModule);
         auto set_scale = gpu ? reinterpret_cast<SetScaleFn>(reinterpret_cast<void*>(
                                    GetProcAddress(gpu, "RexSetDrawResolutionScale")))
                              : nullptr;
         if (!set_scale) {
           REXLOG_INFO("Resolution: {}x from the next start (the GPU driver cannot change it while running)",
                       scale);
           return;
         }
         g_running_scale = scale;
         sr::SetSetting("gpu.resolution_scale_x", std::to_string(scale));
         sr::SetSetting("gpu.resolution_scale_y", std::to_string(scale));
         set_scale(uint32_t(scale), uint32_t(scale));
       },
       true},
      {"Display Mode", {"Fullscreen", "Windowed"},
       [] { return (g_host.is_fullscreen && !g_host.is_fullscreen()) ? 1 : 0; },
       [](int c) {
         SetFileExists("start_windowed", c == 1);
         if (g_host.set_fullscreen) g_host.set_fullscreen(c == 0);
       },
       false},
      // V-Sync: whether each present waits for the display. The game's own
      // vertical blanks (gpu.vsync) stay on either way (main.cpp).
      {"V-Sync", {"Off", "On"},
       [] { return sr::GetSetting("gpu.xenos.sr_present_vsync") == "true" ? 1 : 0; },
       [](int c) {
         SetFileExists("vsync", c == 1);
         sr::SetSetting("gpu.xenos.sr_present_vsync", c == 1 ? "true" : "false");
       },
       false},
      {"Frame Rate Cap", {"30", "60", "90", "120", "144", "Unlimited"},
       [] {
         const int cap = sr::g_fps_cap.load(std::memory_order_relaxed);
         for (int i = 0; i < int(std::size(kFpsCaps)); ++i)
           if (kFpsCaps[i] == cap) return i;
         return 1;
       },
       [](int c) { sr::SetFpsCap(kFpsCaps[c]); }, false},
      {"FPS Counter", {"Off", "On"},
       [] { return (g_host.fps_counter_shown && g_host.fps_counter_shown()) ? 1 : 0; },
       [](int c) {
         SetFileExists("show_fps", c == 1);
         if (g_host.set_fps_counter) g_host.set_fps_counter(c == 1);
       },
       false},
      {"Aspect Ratio (restart)", {"4:3", "5:4", "3:2", "16:10", "16:9", "21:9"},
       [] { return ReadAspectChoice(); },
       [](int c) {
         if (FILE* f = std::fopen("aspect.txt", "wb")) {
           std::fprintf(f, "%s\n", kAspects[c].name);
           std::fclose(f);
         }
         std::remove("widescreen_off");
       },
       false},
      // The game's own shadow setting (console variable r_shadows at
      // 0x827D6C90): 2 = shadow maps + CPU-built stencil shadows (the
      // default), 3 = shadow maps only, 1 = stencil only, 0 = none. Measured at
      // the Benchmark spot (GFXAB, 2x res, RTX 4060): 3 = +7 % fps, -6 % GPU
      // time, -0.7 CPU cores of job-thread work (sub_822447B0, the hottest
      // function of the job threads); 0 = +17 % fps, -16 % GPU; 1 is worse
      // than 3 in every way, so the menu doesn't offer it.
      {"Shadows", {"Off", "Low", "High"},
       [] {
         switch (GuestShadowSetting()) {
           case 0: return 0;
           case 3: case 1: return 1;
           default: return 2;
         }
       },
       [](int c) {
         static constexpr uint32_t kValue[] = {0, 3, 2};
         const uint32_t v = kValue[c < 0 || c > 2 ? 2 : c];
         if (FILE* f = std::fopen("shadows.txt", "wb")) {
           std::fprintf(f, "%u\n", v);
           std::fclose(f);
         }
         SetGuestShadowSetting(v);
       },
       false},
      {"Draw Distance", {"Original", "Far", "Farthest"},
       [] { return g_draw_distance; },
       [](int c) {
         if (FILE* f = std::fopen("draw_distance.txt", "wb")) {
           std::fprintf(f, "%d\n", c);
           std::fclose(f);
         }
         SetGuestDrawDistance(sr::GuestBase(), c);
       },
       false},
      {"Aim Assist", {"Off", "On"},
       [] { return AimAssistOn() ? 1 : 0; },
       [](int c) {
         g_aim_assist = c == 1 ? 1 : 0;
         if (g_aim_assist) {
           std::remove("aim_assist_off");
         } else if (FILE* f = std::fopen("aim_assist_off", "wb")) {
           std::fclose(f);
         }
         SetGuestAimAssist(sr::GuestBase(), g_aim_assist == 1);
       },
       false},
      {"Mouse Sensitivity", {"0.25", "0.5", "0.75", "1.0", "1.25", "1.5", "2.0", "2.5", "3.0", "4.0"},
       [] {
         const double s = sr::GetMouseSensitivity();
         int best = 3;
         for (int i = 0; i < 10; ++i)
           if (std::fabs(kSensitivities[i] - s) < std::fabs(kSensitivities[best] - s)) best = i;
         return best;
       },
       [](int c) {
         sr::SetMouseSensitivity(kSensitivities[c]);
         if (FILE* f = std::fopen("mouse_sensitivity.txt", "wb")) {
           std::fprintf(f, "%g\n", kSensitivities[c]);
           std::fclose(f);
         }
       },
       false},
      // Lighting (scene_post, see the top of the file).
      {"Lighting Style", {"Off", "Classic", "Subtle", "Modern", "Cinematic"},
       [] { return ReadLighting().style; },
       [](int c) { ChangeLighting([c](Lighting& l) { l.style = c; }); }, false},
      {"Ambient Occlusion", {"Default", "Off", "Low", "High"},
       [] { return ReadLighting().ao; },
       [](int c) { ChangeLighting([c](Lighting& l) { l.ao = c; }); }, false},
      {"Bloom", {"Default", "Off", "Low", "High"},
       [] { return ReadLighting().bloom; },
       [](int c) { ChangeLighting([c](Lighting& l) { l.bloom = c; }); }, false},
      {"Exposure", {"-2", "-1", "0", "+1", "+2"},
       [] { return ReadLighting().exposure; },
       [](int c) { ChangeLighting([c](Lighting& l) { l.exposure = c; }); }, false},
      {"Haze", {"Default", "Off", "Heavy"},
       [] { return ReadLighting().haze; },
       [](int c) { ChangeLighting([c](Lighting& l) { l.haze = c; }); }, false},
  };
  return rows;
}

std::recursive_mutex g_mutex;
bool g_built = false;        // guest memory set up
// The game's widescreen flag: off below 16:10, as on a 4:3 TV.
bool g_widescreen_off = sr::AspectRatioValue() < 1.5f;

uint8_t* Host(uint8_t* base, uint32_t a) { return base + a + SrHostOffset(a); }
void W32(uint8_t* base, uint32_t a, uint32_t v) {
  const uint32_t be = __builtin_bswap32(v);
  std::memcpy(Host(base, a), &be, 4);
}
uint32_t R32(uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, Host(base, a), 4);
  return __builtin_bswap32(v);
}
uint32_t PutText(uint8_t* base, uint32_t& at, const std::string& text) {
  const uint32_t start = at;
  for (char c : text) {
    Host(base, at)[0] = 0;
    Host(base, at)[1] = uint8_t(c);
    at += 2;
  }
  Host(base, at)[0] = Host(base, at)[1] = 0;
  at += 2;
  return start;
}

bool EnsureMemory(uint8_t* base) {
  if (g_built) return true;
  auto& rows = Rows();
  const uint32_t block = sr::SystemHeapAlloc(kRowMemory * uint32_t(rows.size()));
  if (!block) return false;
  std::memset(Host(base, block), 0, kRowMemory * rows.size());
  for (size_t r = 0; r < rows.size(); ++r) {
    Row& row = rows[r];
    row.item = block + uint32_t(r) * kRowMemory;
    uint32_t at = row.item + kItemSize;
    row.label_text = PutText(base, at, row.label);
    for (const auto& c : row.choices) row.choice_text.push_back(PutText(base, at, c));
  }
  g_built = true;
  return true;
}

// Fills a selector like the game fills Mini Map View.
void BuildItem(uint8_t* base, Row& row) {
  std::memset(Host(base, row.item), 0, kItemSize);
  W32(base, row.item + 0, kSelectorVtable);
  const uint32_t colour = R32(base, kDefaultChoiceColour);
  for (uint32_t i = 0; i < 64; ++i) {
    W32(base, row.item + 272 + i * 4, 0xFFFFFFFFu);
    W32(base, row.item + 528 + i * 4, colour);
  }
  for (uint32_t i = 0; i < row.choice_text.size(); ++i) W32(base, row.item + 16 + i * 4, row.choice_text[i]);
  W32(base, row.item + 784, uint32_t(row.choice_text.size()));
  int chosen = row.current();
  if (chosen < 0 || chosen >= int(row.choices.size())) chosen = 0;
  W32(base, row.item + 788, uint32_t(chosen));
  Host(base, row.item + 792)[0] = 1;
  row.applied = chosen;
}

void ApplyRow(uint8_t* base, Row& row) {
  const int chosen = int(R32(base, row.item + 788));
  if (chosen < 0 || chosen >= int(row.choices.size())) return;
  row.apply(chosen);
  row.applied = chosen;
  REXLOG_INFO("Options: {} = {}", row.label, row.choices[chosen]);
}

}  // namespace

void sr::ApplyStartupGraphics(bool weak_gpu) {
  // shadows.txt (r_shadows value 0-3) from the options menu; without it High
  // (2), or Low (3: shadow maps without the CPU stencil shadows) on weak GPUs.
  int shadows = weak_gpu ? 3 : 2;
  bool from_file = false;
  if (FILE* f = std::fopen("shadows.txt", "rb")) {
    int v = -1;
    if (std::fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 3) {
      shadows = v;
      from_file = true;
    }
    std::fclose(f);
  }
  SetGuestShadowSetting(uint32_t(shadows));
  SetGuestDrawDistance(sr::GuestBase(), ReadDrawDistance());
  REXLOG_INFO("Draw distance: {}", g_draw_distance == 2 ? "farthest (2x)" : g_draw_distance == 1 ? "far (1.33x)" : "original");
  SetGuestAimAssist(sr::GuestBase(), AimAssistOn());
  REXLOG_INFO("Aim assist: {}", AimAssistOn() ? "on" : "off (aim_assist_off)");
  REXLOG_INFO("Shadows: {} ({})",
              shadows == 2 ? "High" : shadows == 3 ? "Low (shadow maps only)" : shadows == 1 ? "stencil only" : "Off",
              from_file ? "shadows.txt" : weak_gpu ? "default for weak GPUs" : "default");
}

float sr::DrawDistanceScale() { return 1.0f / kDistanceScale[g_draw_distance]; }

int sr::AspectFrameWidth() {
  if (g_frame_running >= 0) return kFrames[g_frame_running].w;
  if (g_aspect_running == kAspectDefault) return 0;
  return int(std::lround(720.0 * AspectRatioOf(g_aspect_running) / 16.0)) * 16;
}
float sr::AspectRatioValue() { return g_frame_running >= 0 ? 4.0f / 3.0f : AspectRatioOf(g_aspect_running); }
int sr::FrameHeight() { return g_frame_running >= 0 ? kFrames[g_frame_running].h : 720; }

void sr::SetDefaultResScale(int scale) {
  if (scale >= 1 && scale <= 3) g_running_scale = scale;
}

void sr::SetOptionsHost(OptionsHost host) {
  std::lock_guard<std::recursive_mutex> lock(g_mutex);
  g_host = std::move(host);
}

void sr::RequestQuit() {
  std::function<void()> close_window;
  {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    close_window = g_host.close_window;
  }
  if (!close_window) {
    REXLOG_WARN("Quit requested, but there is no window to close");
    return;
  }
  REXLOG_INFO("Quit requested: closing the window");
  close_window();
}

// Row adder: after the game's Mini Map View row, add ours.
extern "C" void __imp__sub_8228BAB0(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8228BAB0) {
  const uint32_t item = ctx.r4.u32;
  const uint32_t label = ctx.r3.u32;
  const uint32_t caller = uint32_t(ctx.lr);
  const uint32_t list = R32(base, 0x8370DDC4u);  // current list menu (+58 rows)
  const int row = list ? int(uint16_t(Host(base, list + 58)[0] << 8 | Host(base, list + 58)[1])) : -1;
  __imp__sub_8228BAB0(ctx, base);
  if (item && row >= 0) sr::LobbyRowAdded(base, label, item, row);
  {
    // Diagnostic: which lists get rows (the pause menu's Display page had none).
    static int lines = 0;
    if ((item == kMiniMapItem || item == 0x8282AE04u) && lines++ < 40)
      REXLOG_INFO("Options: row adder item {:08X} from {:08X}", item, caller);
  }
  if (item != kMiniMapItem) return;
  std::lock_guard<std::recursive_mutex> lock(g_mutex);
  if (!EnsureMemory(base)) return;
  // The list opens with Brightness highlighted (its row is added with r5 = 1,
  // which sets menu +62), but the screen's cursor [0x8370EB28] is never reset:
  // start both on row 0.
  W32(base, 0x8370EB28u, 0);
  for (Row& row : Rows()) {
    BuildItem(base, row);
    sr::CallFrame frame(ctx);
    frame.ctx.r3.u64 = row.label_text;
    frame.ctx.r4.u64 = row.item;
    frame.ctx.r5.u64 = 0;
    frame.ctx.r6.u64 = 0xFFFFFFFFFFFFFFFFull;
    frame.ctx.r7.u64 = 1;
    frame.ctx.r8.u64 = 0;
    __imp__sub_8228BAB0(frame.ctx, base);
  }
  static int added = 0;
  if (added++ < 40) REXLOG_INFO("Options: {} PC rows added to the Display list", Rows().size());
}

// Diagnostic: the Display list builder (front end and pause menu).
extern "C" void __imp__sub_82347478(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_82347478) {
  static int lines = 0;
  if (lines++ < 40) REXLOG_INFO("Options: Display list built (called from {:08X})", uint32_t(ctx.lr));
  __imp__sub_82347478(ctx, base);
}

void sr::OptionsMenuPoll(uint8_t* base) {
  std::lock_guard<std::recursive_mutex> lock(g_mutex);
  // Aim assist off stays off (also if the console toggles were used).
  if (!AimAssistOn() && (base[kAimAssistSlow] || base[kAimAssistSteer])) SetGuestAimAssist(base, false);
  // The window shows the frame at the chosen shape (once).
  static bool presenter_set = false;
  if (!presenter_set) {
    presenter_set = true;
    const bool own = g_aspect_running == kAspectDefault && g_frame_running < 0;
    const bool four_three = g_frame_running >= 0;
    // gpu.xenos.present_aspect: "W:H", empty = the video mode's own shape.
    sr::SetSetting("gpu.xenos.present_aspect",
                   own ? std::string()
                       : four_three ? std::string("4:3")
                                    : std::to_string(kAspects[g_aspect_running].x) + ":" +
                                          std::to_string(kAspects[g_aspect_running].y));
  }
  // Widescreen: the game sets the flag once at start-up from the video mode
  // (1 for 16:9). Aspect ratios below 16:10 force 0.
  static int game_value = -1;  // what the game had set before we forced it
  uint8_t& flag = *Host(base, kWidescreenFlag);
  if (g_widescreen_off) {
    if (flag != 0) {
      game_value = flag;
      flag = 0;
    }
  } else if (game_value >= 0) {
    flag = uint8_t(game_value);
    game_value = -1;
  }
  if (!g_built) return;
  for (Row& row : Rows()) {
    if (row.confirm) continue;
    const int chosen = int(R32(base, row.item + 788));
    if (chosen != row.applied) ApplyRow(base, row);
  }
}

// ---------------------------------------------------------------------------
// The Display screen's input (sub_82347BD0) is written for exactly 5 rows: its
// cursor [0x8370EB28] wraps at 5, left / right are handled for rows 0-3 by a
// jump table, and row 4 is Restore to Defaults (A). Our rows are 4 .. 3 + N
// and Restore is 4 + N: the cursor is translated around the original call; on
// our rows left / right go to the selector's own routines (the ones Mini Map
// View uses) and A to rows that apply on confirm. The visual list (menu +62
// row, +58 count) already has the extra rows.
// ---------------------------------------------------------------------------
namespace {
constexpr uint32_t kDisplayCursor = 0x8370EB28u;  // lis 0x8371, -5336
constexpr uint32_t kMenuPointer = 0x8370DDC4u;    // lis 0x8371, -8764: current list menu
constexpr uint32_t kInputLeft = 39, kInputRight = 40;

bool GuestBool(PPCContext& parent, uint8_t* base, void (*fn)(PPCContext&, uint8_t*), uint32_t arg) {
  sr::CallFrame frame(parent);
  frame.ctx.r3.u64 = arg;
  fn(frame.ctx, base);
  return (frame.ctx.r3.u32 & 0xFF) != 0;
}
}  // namespace

extern "C" void __imp__sub_82347BD0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82347248(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_8216ED48(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82288750(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_8216FCA0(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82292CC8(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82292D68(PPCContext& ctx, uint8_t* base);

PPC_FUNC(sub_82347BD0) {
  if (!g_built) {
    __imp__sub_82347BD0(ctx, base);
    return;
  }
  const int n_rows = int(Rows().size());
  const int restore = 4 + n_rows;
  const int cur = int(R32(base, kDisplayCursor));
  if (cur >= 4 && cur < restore) {
    Row& row = Rows()[cur - 4];
    if (GuestBool(ctx, base, __imp__sub_82288750, 0)) {
      const bool left = GuestBool(ctx, base, __imp__sub_8216ED48, kInputLeft);
      const bool right = !left && GuestBool(ctx, base, __imp__sub_8216ED48, kInputRight);
      if (left || right) {
        sr::CallFrame frame(ctx);
        frame.ctx.r3.u64 = row.item;
        frame.ctx.r4.u64 = 1;
        if (left) __imp__sub_82292CC8(frame.ctx, base);
        else __imp__sub_82292D68(frame.ctx, base);
      } else if (row.confirm && GuestBool(ctx, base, __imp__sub_8216FCA0, 0)) {
        // A / Enter (the check Restore to Defaults uses): apply.
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        ApplyRow(base, row);
      }
    }
    // The rest (up / down, back) by the game with a cursor it ignores
    // otherwise: 9 - 1 = 8 means up, (9 + 1) % 5 = 0 means down.
    W32(base, kDisplayCursor, 9);
    __imp__sub_82347BD0(ctx, base);
    const int n = int(R32(base, kDisplayCursor));
    W32(base, kDisplayCursor, uint32_t(n == 8 ? cur - 1 : n == 0 ? cur + 1 : cur));
    return;
  }
  if (cur == restore) {
    // Restore to Defaults: the game's row 4.
    W32(base, kDisplayCursor, 4);
    __imp__sub_82347BD0(ctx, base);
    const int n = int(R32(base, kDisplayCursor));
    W32(base, kDisplayCursor, uint32_t(n == 3 ? restore - 1 : n == 4 ? restore : n));
    return;
  }
  __imp__sub_82347BD0(ctx, base);
  const int n = int(R32(base, kDisplayCursor));
  if (cur == 0 && n == 4) W32(base, kDisplayCursor, uint32_t(restore));  // up from the top wraps to Restore
}

// Help text for Restore to Defaults: the game shows it on visual row 4.
PPC_FUNC(sub_82347248) {
  const uint32_t menu = g_built ? R32(base, kMenuPointer) : 0;
  if (!menu) {
    __imp__sub_82347248(ctx, base);
    return;
  }
  const int restore = 4 + int(Rows().size());
  uint8_t* row = Host(base, menu + 62);
  const uint16_t r = uint16_t(row[0] << 8 | row[1]);
  const uint16_t pretend = r == restore ? 4 : (r >= 4 && r < restore) ? 3 : r;
  row[0] = uint8_t(pretend >> 8);
  row[1] = uint8_t(pretend);
  __imp__sub_82347248(ctx, base);
  row[0] = uint8_t(r >> 8);
  row[1] = uint8_t(r);
}
