// Photo mode's panel - see photo_panel.h.
//
// Everything is laid out in the game's own 1280 x 720 units, as its menus are. One texture holds the two font
// sheets and the pieces of the HUD sheets that are used (places from bitmap_sheets.xtbl).
#include "photo_panel.h"

#include <windows.h>

#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "wml/packfile.h"

namespace sr::photo {
namespace {

constexpr int kAtlasW = 1024, kAtlasH = 768;
constexpr int kFontSheet = 512;

enum Pic { kBox, kEdge, kOrnate, kSelected, kSlideBack, kSlideKnob, kSlideFill, kSlideBase, kRule, kArrowL, kArrowR,
           kPicLB, kPicRB, kPicLT, kPicRT, kPicA, kPicB, kPicY, kPicLS, kPicRS, kPicDpad, kPicCount };
struct Source {
  const char* sheet;
  int sheet_w, sheet_h, x, y, w, h;
};
const Source kSources[kPicCount] = {
    {"hud_sheet_13", 512, 512, 450, 20, 8, 16},   // ui_menu_box_base_c
    {"hud_sheet_13", 512, 512, 4, 3, 506, 12},    // ui_menu_box_edge
    {"hud_sheet_13", 512, 512, 1, 19, 258, 48},   // ui_menu_ornate_0
    {"hud_sheet_13", 512, 512, 2, 152, 376, 8},   // ui_menu_text_selected
    {"hud_sheet_13", 512, 512, 2, 70, 256, 11},   // ui_menu_slide_base_border
    {"hud_sheet_13", 512, 512, 351, 19, 12, 21},  // ui_menu_slide_base_control
    {"hud_sheet_13", 512, 512, 2, 85, 252, 7},    // ui_menu_slide_base_selected
    {"hud_sheet_13", 512, 512, 2, 96, 252, 7},    // ui_menu_slide_base_deselected
    {"hud_sheet_13", 512, 512, 2, 134, 378, 2},   // ui_menu_hr
    {"hud_sheet_13", 512, 512, 260, 18, 18, 23},  // ui_menu_arrow_left
    {"hud_sheet_13", 512, 512, 278, 18, 18, 23},  // ui_menu_arrow_right
    {"hud_sheet_15", 768, 512, 90, 383, 44, 34},  // control_lb
    {"hud_sheet_15", 768, 512, 134, 383, 44, 34},
    {"hud_sheet_15", 768, 512, 90, 417, 44, 34},
    {"hud_sheet_15", 768, 512, 134, 417, 44, 34},
    {"hud_sheet_15", 768, 512, 64, 451, 34, 36},  // a_button
    {"hud_sheet_15", 768, 512, 132, 451, 34, 36},
    {"hud_sheet_02", 512, 512, 472, 385, 34, 36},  // y_button
    {"hud_sheet_15", 768, 512, 0, 383, 45, 45},    // l_stick
    {"hud_sheet_15", 768, 512, 45, 383, 45, 45},
    {"hud_sheet_02", 512, 512, 256, 449, 44, 44},  // control_dpad
};

struct Glyph {
  int width = 0, x = 0, y = 0;
};
struct GameFont {
  int height = 0, tracking = 0;
  int sheet_x = 0;  // where its sheet is in the atlas
  Glyph glyphs[256];
};
struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
};
struct Art {
  std::vector<uint8_t> px;  // RGBA, kAtlasW x kAtlasH; emptied once the texture has it
  GameFont giant, thin;
  Rect pics[kPicCount];
};

std::atomic<ArtState> g_state{ArtState::kNone};
Art g_art;                             // written by the worker before g_state is kReady, then the UI thread's
std::unique_ptr<ImTextureData> g_texture;  // UI thread

uint32_t Be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint16_t Be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

// ---- Xenos tiling and DXT3 / DXT5 (as tools/glyphgen)
uint64_t Tiled(uint64_t x, uint64_t y, uint64_t w, unsigned lb) {
  const uint64_t aw = (w + 31) & ~uint64_t(31);
  const uint64_t macro = ((x >> 5) + (y >> 5) * (aw >> 5)) << (lb + 7);
  const uint64_t micro = ((x & 7) + ((y & 6) << 2)) << lb;
  const uint64_t off = macro + ((micro & ~uint64_t(15)) << 1) + (micro & 15) + ((y & 8) << (3 + lb)) + ((y & 1) << 4);
  return (((off & ~uint64_t(511)) << 3) + ((off & 448) << 2) + (off & 63) + ((y & 16) << 7) +
          (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> lb;
}

struct Sheet {
  int w = 0, h = 0;
  std::vector<uint8_t> px;
};

bool Decode(const uint8_t* data, size_t size, int w, int h, uint32_t fmt, Sheet& out) {
  if ((fmt & 0xFF) != 0x91 && (fmt & 0xFF) != 0x92) return false;
  out.w = w;
  out.h = h;
  out.px.assign(size_t(w) * h * 4, 0);
  const int bw = w / 4, bh = h / 4;
  for (int by = 0; by < bh; ++by) {
    for (int bx = 0; bx < bw; ++bx) {
      const uint64_t o = Tiled(bx, by, bw, 4) * 16;
      if (o + 16 > size) return false;
      uint8_t b[16];
      for (int i = 0; i < 16; i += 2) {
        b[i] = data[o + i + 1];
        b[i + 1] = data[o + i];
      }
      const unsigned c[2] = {unsigned(b[8] | (b[9] << 8)), unsigned(b[10] | (b[11] << 8))};
      const uint32_t idx = uint32_t(b[12]) | (uint32_t(b[13]) << 8) | (uint32_t(b[14]) << 16) | (uint32_t(b[15]) << 24);
      int p[4][3];
      for (int k = 0; k < 2; ++k) {
        p[k][0] = int(((c[k] >> 11) & 31) * 255 / 31);
        p[k][1] = int(((c[k] >> 5) & 63) * 255 / 63);
        p[k][2] = int((c[k] & 31) * 255 / 31);
      }
      for (int k = 0; k < 3; ++k) {
        p[2][k] = (2 * p[0][k] + p[1][k]) / 3;
        p[3][k] = (p[0][k] + 2 * p[1][k]) / 3;
      }
      uint64_t bits = 0;
      for (int i = 0; i < 8; ++i) bits |= uint64_t(b[i]) << (8 * i);
      int pal[8] = {b[0], b[1]};
      if (pal[0] > pal[1]) {
        for (int i = 0; i < 6; ++i) pal[2 + i] = ((6 - i) * pal[0] + (i + 1) * pal[1]) / 7;
      } else {
        for (int i = 0; i < 4; ++i) pal[2 + i] = ((4 - i) * pal[0] + (i + 1) * pal[1]) / 5;
        pal[6] = 0;
        pal[7] = 255;
      }
      for (int i = 0; i < 16; ++i) {
        uint8_t* q = &out.px[(size_t(by * 4 + i / 4) * w + bx * 4 + i % 4) * 4];
        const int* col = p[(idx >> (2 * i)) & 3];
        for (int k = 0; k < 3; ++k) q[k] = uint8_t(col[k]);
        q[3] = (fmt & 0xFF) == 0x91 ? uint8_t(((bits >> (4 * i)) & 15) * 17) : uint8_t(pal[((bits >> 16) >> (3 * i)) & 7]);
      }
    }
  }
  return true;
}

// A texture of a peg file (0x48-byte entries from 0x18: offset, width, height, format, name at +0x16).
// Null name: the first one.
bool PegSheet(const std::string& peg, const char* name, Sheet& out) {
  const auto* d = reinterpret_cast<const uint8_t*>(peg.data());
  if (peg.size() < 0x18) return false;
  const unsigned count = Be16(d + 0x10);
  for (unsigned j = 0; j < count; ++j) {
    const size_t e = 0x18 + size_t(j) * 0x48;
    if (e + 0x48 > peg.size()) return false;
    std::string n(reinterpret_cast<const char*>(d + e + 0x16), 0x30);
    n = n.substr(0, n.find('\0'));
    while (!n.empty() && n.front() >= 1 && n.front() < 32) n.erase(n.begin());
    if (name && n.rfind(name, 0) != 0) continue;
    const uint32_t off = Be32(d + e);
    const int w = Be16(d + e + 4), h = Be16(d + e + 6);
    if (off >= peg.size() || w < 4 || h < 4 || w > 2048 || h > 2048) return false;
    return Decode(d + off, peg.size() - off, w, h, Be16(d + e + 8), out);
  }
  return false;
}

// Copies a rectangle into the atlas with its edge pixels repeated once round it: the pieces are stretched, and
// the sampler reads half a pixel past the edge.
void Place(const Sheet& from, int sx, int sy, int w, int h, int dx, int dy, int border) {
  for (int y = -border; y < h + border; ++y) {
    for (int x = -border; x < w + border; ++x) {
      const int fx = sx + std::clamp(x, 0, w - 1), fy = sy + std::clamp(y, 0, h - 1);
      std::memcpy(&g_art.px[(size_t(dy + y) * kAtlasW + dx + x) * 4], &from.px[(size_t(fy) * from.w + fx) * 4], 4);
    }
  }
}

// A .vf3 (big-endian): height at 0x14, tracking at 0x1C, kern pair count at 0x20; 224 records of 16 bytes from
// 0xBC + 4 per kern pair (width first), then 224 x and 224 y. The first letter is the space.
bool LoadFont(const wml::Packfile& pack, const std::string& name, int sheet_x, GameFont& font) {
  std::string vf3, peg;
  if (!pack.Read(name + ".vf3_xbox2", vf3) || !pack.Read(name + ".peg_xbox2", peg) || vf3.size() < 0xBC) return false;
  const auto* d = reinterpret_cast<const uint8_t*>(vf3.data());
  const uint32_t count = Be32(d + 8), first = Be32(d + 12), kerns = Be32(d + 0x20);
  if (count == 0 || first + count > 256 || kerns > 100000) return false;
  const size_t records = 0xA8 + 20 + size_t(kerns) * 4, xs = records + size_t(count) * 16, ys = xs + size_t(count) * 4;
  if (ys + size_t(count) * 4 > vf3.size()) return false;
  Sheet sheet;
  if (!PegSheet(peg, nullptr, sheet) || sheet.w != kFontSheet || sheet.h != kFontSheet) return false;
  font.height = Be16(d + 0x14);
  font.tracking = int32_t(Be32(d + 0x1C));
  font.sheet_x = sheet_x;
  if (font.height <= 0 || font.height > 100) return false;
  for (uint32_t i = 0; i < count; ++i) {
    Glyph g{int(Be32(d + records + i * 16)), int(Be32(d + xs + i * 4)), int(Be32(d + ys + i * 4))};
    if (g.width < 0 || g.x < 0 || g.y < 0 || g.x + g.width > sheet.w || g.y + font.height > sheet.h) g = {};
    font.glyphs[first + i] = g;
  }
  Place(sheet, 0, 0, sheet.w, sheet.h, sheet_x, 0, 0);
  return true;
}

bool LoadArt(const std::filesystem::path& packs) {
  g_art.px.assign(size_t(kAtlasW) * kAtlasH * 4, 0);
  std::string error;
  {
    wml::Packfile misc;
    if (!misc.Load(packs / "misc.vpp_xbox2", &error)) return false;
    if (!LoadFont(misc, "px_giantvar", 0, g_art.giant) || !LoadFont(misc, "px_thin", kFontSheet, g_art.thin)) return false;
  }
  std::string peg;
  {
    wml::Packfile pegs;
    if (!pegs.Load(packs / "pegfiles.vpp_xbox2", &error) || !pegs.Read("interface-backend.peg_xbox2", peg)) return false;
  }
  Sheet sheet;
  std::string loaded;
  int x = 2, y = kFontSheet + 2, tall = 0;
  for (int i = 0; i < kPicCount; ++i) {
    const Source& s = kSources[i];
    if (loaded != s.sheet) {
      if (!PegSheet(peg, s.sheet, sheet)) return false;
      loaded = s.sheet;
    }
    // Another size: not the sheet these places are for.
    if (sheet.w != s.sheet_w || sheet.h != s.sheet_h) return false;
    if (x + s.w + 2 > kAtlasW) {
      x = 2;
      y += tall + 3;
      tall = 0;
    }
    if (y + s.h + 2 > kAtlasH) return false;
    Place(sheet, s.x, s.y, s.w, s.h, x, y, 1);
    g_art.pics[i] = {x, y, s.w, s.h};
    x += s.w + 3;
    tall = std::max(tall, s.h);
  }
  return true;
}

// ---- drawing, in 1280 x 720 units
constexpr ImU32 kAsPainted = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kGold = IM_COL32(255, 196, 64, 255), kGrey = IM_COL32(200, 200, 200, 255), kDim = IM_COL32(140, 140, 140, 255),
                kBlack = IM_COL32(0, 0, 0, 255);
ImU32 Faded(ImU32 c, float a) {
  const auto alpha = ImU32(float(c >> IM_COL32_A_SHIFT) * std::clamp(a, 0.0f, 1.0f) + 0.5f);
  return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

struct Painter {
  ImDrawList* dl;
  ImTextureRef tex;
  float s;

  void Quad(int ax, int ay, int aw, int ah, float x, float y, float w, float h, ImU32 c, bool flip_v = false) const {
    ImVec2 a(float(ax) / kAtlasW, float(ay) / kAtlasH), b(float(ax + aw) / kAtlasW, float(ay + ah) / kAtlasH);
    if (flip_v) std::swap(a.y, b.y);
    dl->AddImage(tex, ImVec2(x * s, y * s), ImVec2((x + w) * s, (y + h) * s), a, b, c);
  }
  void Picture(Pic p, float x, float y, float w, float h, ImU32 c = kAsPainted, bool flip_v = false) const {
    const Rect& r = g_art.pics[p];
    Quad(r.x, r.y, r.w, r.h, x, y, w, h, c, flip_v);
  }
  // The left part of a picture, for a bar that fills up.
  void Part(Pic p, float x, float y, float w, float h, float part) const {
    const Rect& r = g_art.pics[p];
    const ImVec2 a(float(r.x) / kAtlasW, float(r.y) / kAtlasH), b((r.x + r.w * part) / kAtlasW, float(r.y + r.h) / kAtlasH);
    dl->AddImage(tex, ImVec2(x * s, y * s), ImVec2((x + w * part) * s, (y + h) * s), a, b, kAsPainted);
  }

  // Letters: the text is UTF-8 with nothing past U+00FF; size is the height of a line.
  template <class Each>
  static float Letters(const GameFont& f, float size, const std::string& t, Each&& each) {
    const float k = size / float(f.height);
    float x = 0;
    for (size_t i = 0; i < t.size(); ++i) {
      unsigned c = uint8_t(t[i]);
      if ((c == 0xC2 || c == 0xC3) && i + 1 < t.size()) c = ((c & 3) << 6) | (uint8_t(t[++i]) & 63);
      const Glyph& g = f.glyphs[c].width ? f.glyphs[c] : f.glyphs[' '];
      each(g, x, k);
      x += float(g.width + f.tracking) * k;
    }
    return x;
  }
  static float Width(const GameFont& f, float size, const std::string& t) {
    return Letters(f, size, t, [](const Glyph&, float, float) {});
  }
  void Text(const GameFont& f, float size, const std::string& t, float x, float y, ImU32 c) const {
    Letters(f, size, t, [&](const Glyph& g, float at, float k) {
      if (g.width) Quad(f.sheet_x + g.x, g.y, g.width, f.height, x + at, y, g.width * k, f.height * k, c);
    });
  }

  // The dark box of the game's menus, a gold line at its top and bottom.
  void Box(float x, float y, float w, float h, float solid, float a = 1.0f) const {
    Picture(kBox, x, y, w, h, Faded(kAsPainted, solid * a));
    Picture(kEdge, x, y, w, 3, Faded(kAsPainted, a));
    Picture(kEdge, x, y + h - 3, w, 3, Faded(kAsPainted, a), true);
  }
};

struct Hint {
  Pic button, button2;
  const char* key;
  const char* what;
};

// A row of controls: the buttons as pictures, or the keys in gold. Returns its width; draws when `draw`.
float Hints(const Painter& p, const std::vector<Hint>& hints, bool keyboard, float x, float y, float k, float a, bool draw) {
  const float size = 16 * k, icon = 24 * k, start = x;
  for (const Hint& h : hints) {
    if (keyboard) {
      if (draw) p.Text(g_art.thin, size, h.key, x, y, Faded(kGold, a));
      x += Painter::Width(g_art.thin, size, h.key) + 3 * k;
    } else {
      for (Pic b : {h.button, h.button2}) {
        if (b == kPicCount) continue;
        const Rect& r = g_art.pics[b];
        const float w = icon * float(r.w) / float(r.h);
        if (draw) p.Picture(b, x, y + (size - icon) * 0.5f, w, icon, Faded(kAsPainted, a));
        x += w;
      }
      x += 1 * k;
    }
    if (draw) p.Text(g_art.thin, size, h.what, x, y, Faded(kGrey, a));
    x += Painter::Width(g_art.thin, size, h.what) + 16 * k;
  }
  return x - 16 * k - start;
}

void DrawRows(const Painter& p, const Panel& ph, float x, float y, float w, float row_h) {
  const float size = 18;
  for (size_t i = 0; i < ph.rows.size(); ++i, y += row_h) {
    const PanelRow& r = ph.rows[i];
    const bool on = int(i) == ph.selected;
    const float ty = y + (row_h - size) * 0.5f - 1;
    if (on) p.Picture(kSelected, x + 8, y + 1.5f, w - 16, row_h - 3);
    const ImU32 ink = on ? kBlack : kGrey;  // black on the gold bar, as in the game's menus
    if (r.action) {
      p.Text(g_art.thin, size, r.name, x + (w - Painter::Width(g_art.thin, size, r.name)) * 0.5f, ty, ink);
      continue;
    }
    p.Text(g_art.thin, size, r.name, x + 16, ty, ink);
    const float vw = Painter::Width(g_art.thin, size, r.value);
    if (r.fill >= 0.0f) {
      const float bw = 128, bh = 10, bx = x + w - 66 - bw, by = y + (row_h - bh) * 0.5f, f = std::clamp(r.fill, 0.0f, 1.0f);
      p.Picture(kSlideBack, bx - 2, by - 2, bw + 4, bh + 4);  // solid black: under the bar, not round it
      p.Picture(kSlideBase, bx, by, bw, bh);
      p.Part(kSlideFill, bx, by, bw, bh, f);
      p.Picture(kSlideKnob, bx + bw * f - 5, by - 4, 10, bh + 8);
      p.Text(g_art.thin, size, r.value, x + w - 14 - vw, ty, ink);
    } else {
      const float right = x + w - 14 - (on ? 14 : 0);
      p.Text(g_art.thin, size, r.value, right - vw, ty, ink);
      if (on) {
        p.Picture(kArrowL, right - vw - 15, y + (row_h - 14) * 0.5f, 10, 14);
        p.Picture(kArrowR, right + 4, y + (row_h - 14) * 0.5f, 10, 14);
      }
    }
  }
}

}  // namespace

ArtState PanelArt() { return g_state.load(std::memory_order_acquire); }

void LoadPanelArt() {
  ArtState none = ArtState::kNone;
  if (!g_state.compare_exchange_strong(none, ArtState::kLoading)) return;
  std::thread([] {
    bool ok = false;
    try {
      wchar_t exe[1024] = {};
      const DWORD n = GetModuleFileNameW(nullptr, exe, 1023);
      if (n && n < 1023) ok = LoadArt(std::filesystem::path(exe).parent_path() / "game" / "packfiles");
    } catch (...) {
    }
    g_state.store(ok ? ArtState::kReady : ArtState::kFailed, std::memory_order_release);
  }).detach();
}

bool DrawPanel(ImDrawList* dl, ImVec2 display, const Panel& ph) {
  const ArtState state = PanelArt();
  if (state == ArtState::kNone) LoadPanelArt();
  if (state == ArtState::kFailed) return false;
  if (state != ArtState::kReady) return true;  // a moment: the pictures are being read
  if (!g_texture) {
    auto texture = std::make_unique<ImTextureData>();
    texture->Create(ImTextureFormat_RGBA32, kAtlasW, kAtlasH);
    std::memcpy(texture->GetPixels(), g_art.px.data(), g_art.px.size());
    texture->UseColors = true;
    ImGui::RegisterUserTexture(texture.get());
    g_texture = std::move(texture);
    std::vector<uint8_t>().swap(g_art.px);
  }
  // 1280 x 720 units; a narrow window shrinks them until the panel fits.
  const float s = std::min(display.y / 720.0f, display.x / 960.0f);
  const Painter p{dl, g_texture->GetTexRef(), s};
  const float W = display.x / s, H = display.y / s;
  if (ph.flash > 0.0f) dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(255, 255, 255, int(170 * ph.flash)));

  constexpr Pic kNone = kPicCount;
  if (ph.show) {
    const float x = 36, w = 372, row_h = 26, cx = x + w * 0.5f;
    // The heading.
    float y = 40;
    p.Picture(kBox, x, y, w, 36, Faded(kAsPainted, 0.80f));
    p.Picture(kEdge, x, y + 33, w, 3);
    const float title = 27;
    p.Text(g_art.giant, title, "PHOTO MODE", cx - Painter::Width(g_art.giant, title, "PHOTO MODE") * 0.5f, y + 4, kGold);
    y += 36 + 8;
    // The pages, changed with the shoulder buttons.
    const float tabs_h = 42, box_h = tabs_h + row_h * float(ph.rows.size()) + 18;
    p.Box(x, y, w, box_h, 0.86f);
    p.Picture(kOrnate, cx - 100, y - 13, 200, 37);
    p.Picture(kOrnate, cx - 100, y + box_h - 24, 200, 37, kAsPainted, true);
    const float ty = y + 14;
    if (ph.keyboard) {
      p.Text(g_art.thin, 14, "PGUP", x + 12, ty + 3, kDim);
      p.Text(g_art.thin, 14, "PGDN", x + w - 12 - Painter::Width(g_art.thin, 14, "PGDN"), ty + 3, kDim);
    } else {
      p.Picture(kPicLB, x + 8, ty - 3, 34, 26);
      p.Picture(kPicRB, x + w - 42, ty - 3, 34, 26);
    }
    const float left = x + 50, each = (w - 100) / float(std::max<size_t>(1, ph.tabs.size()));
    for (size_t i = 0; i < ph.tabs.size(); ++i) {
      const float tw = Painter::Width(g_art.giant, 20, ph.tabs[i]);
      p.Text(g_art.giant, 20, ph.tabs[i], left + each * (float(i) + 0.5f) - tw * 0.5f, ty, int(i) == ph.tab ? kGold : kDim);
    }
    p.Picture(kRule, x + 12, y + tabs_h - 3, w - 24, 2);
    DrawRows(p, ph, x, y + tabs_h + 1, w, row_h);

    // The controls, along the bottom.
    const std::vector<Hint> hints = {
        {kPicLS, kNone, "WASD", "Move"},       {kPicRS, kNone, "MOUSE", "Look"},
        {kPicLT, kPicRT, "Q / E", "Down / Up"}, {kPicDpad, kNone, "ARROWS", "Adjust"},
        {kPicA, kNone, "ENTER", "Take Photo"}, {kPicY, kNone, "H", "Hide"},
        {kPicB, kNone, "ESC", "Exit"}};
    const float full = Hints(p, hints, ph.keyboard, 0, 0, 1, 1, false);
    const float k = std::min(1.0f, (W - 100) / full), bar = full * k + 36, bx = (W - bar) * 0.5f, by = H - 62;
    p.Box(bx, by, bar, 36, 0.80f);
    Hints(p, hints, ph.keyboard, bx + 18, by + 18 - 9 * k, k, 1, true);
  } else {
    const std::vector<Hint> hint = {{kPicY, kNone, "H", "Show"}};
    const float w = Hints(p, hint, ph.keyboard, 0, 0, 1, 1, false);
    Hints(p, hint, ph.keyboard, W - w - 24, H - 40, 1, 0.45f, true);
  }
  if (!ph.notice.empty() && ph.notice_alpha > 0) {
    const float size = 19, tw = Painter::Width(g_art.thin, size, ph.notice), w = tw + 44, x = (W - w) * 0.5f, y = H - 116;
    p.Box(x, y, w, 38, 0.86f, ph.notice_alpha);
    p.Text(g_art.thin, size, ph.notice, x + 22, y + 9, Faded(kGold, ph.notice_alpha));
  }
  return true;
}

void ReleasePanelArt() {
  if (!g_texture) return;
  if (ImGui::GetCurrentContext()) ImGui::UnregisterUserTexture(g_texture.get());
  g_texture.reset();
  // The atlas went with it: read again if the overlay comes back.
  g_state.store(ArtState::kNone, std::memory_order_release);
}

}  // namespace sr::photo
