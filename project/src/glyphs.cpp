// Button glyphs that follow the input device.
//
// The game draws its button prompts (HUD help, pause menu and creator tabs,
// "Press <btn> ..." text) from DXT textures: HUD sprite sheets in
// interface-backend.peg, px_btn* textures in px_base / px_pause_menu_base and
// button characters in the px_thin fonts. kbm_ui.bin next to the exe holds,
// for each of those textures, the DXT blocks covering the button pictures:
// the original and a keyboard/mouse version for each control context (menus,
// on foot, in a vehicle, character creator). Setup makes the file on the
// player's PC from their own game files (tools/glyphgen).
//
// A background thread finds the loaded textures in guest physical memory
// (pegs stay loaded; the pause menu peg comes and goes) and writes the set
// that matches the device the player used last. The GPU texture cache sees
// the write through its memory watch and uploads the new picture.

#include "glyphs.h"
#include "hw_profile.h"
#include "physical_ext.h"
#include "sr_settings.h"
#include "saintsrow_config.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/kernel/title_runtime.h>
#include <span>
#include <rex/logging/log_category.h>

#include "wml/mod_loader.h"
#include "wml/packfile.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace sr {
namespace {

constexpr uint32_t kPhysicalSize = 0x20000000u;
constexpr unsigned kSamples = 16;

std::atomic<uint8_t*> g_base{nullptr};
std::atomic<int> g_device{0};   // 0 controller, 1 keyboard/mouse
std::atomic<int> g_context{1};
std::atomic<int> g_loaded{0};  // 1 kbm_ui.bin loaded, -1 missing or damaged
std::once_flag g_start;
std::atomic<bool> g_stop{false};
std::mutex g_memory_mutex;  // held by the thread while it uses guest memory

uint64_t Key(const uint8_t* page) {
  // Sixteen 8-byte samples spread over the first 4 KB of the texture.
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (unsigned i = 0; i < kSamples; ++i) {
    uint64_t v;
    std::memcpy(&v, page + 0x40 + i * 0xF8, 8);
    h = (h ^ v) * 0x100000001B3ull;
    h ^= h >> 29;
  }
  return h;
}

// Textures from kbm_ui.bin. Only the DXT blocks covering the button
// pictures are stored.
struct FontTex {
  char name[49]{};
  uint32_t size = 0;
  std::vector<uint32_t> offsets;           // block offsets in the texture
  std::vector<std::vector<uint8_t>> data;  // per version: 16 bytes per block
  std::vector<std::vector<uint8_t>> pages; // per version: first 4 KB
  bool small = false;                      // found by its first 64 bytes only
  uint32_t key_offset = 0;                 // where the 4 KB it is found by starts
};
std::vector<FontTex> g_fonts;
std::unordered_multimap<uint64_t, unsigned> g_font_keys;  // first-page key -> font
std::unordered_multimap<uint64_t, unsigned> g_small_keys; // first-64-bytes key -> texture

uint64_t KeySmall(const uint8_t* p) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (int i = 0; i < 64; i += 8) {
    uint64_t v;
    std::memcpy(&v, p + i, 8);
    h = (h ^ v) * 0x100000001B3ull;
    h ^= h >> 31;
  }
  return h;
}

// Key page as it looks in each version (for finding it again after a swap),
// from the texture's 4 KB at the key offset.
void MakePages(FontTex& t, const uint8_t* page) {
  t.pages.clear();
  for (size_t v = 0; v < t.data.size(); ++v) {
    std::vector<uint8_t> pv(page, page + 4096);
    for (size_t b = 0; b < t.offsets.size(); ++b)
      if (t.offsets[b] >= t.key_offset && t.offsets[b] + 16 <= t.key_offset + 4096u)
        std::memcpy(pv.data() + (t.offsets[b] - t.key_offset), t.data[v].data() + b * 16, 16);
    t.pages.push_back(std::move(pv));
  }
}

// ---- Textures changed by mods ----------------------------------------------
// kbm_ui.bin is made from the game's own files, and a texture is only found
// when it still matches them. A mod that replaces one of these textures (a
// HUD reskin, through its files folder or a patch script) would leave its
// prompts as controller buttons, so at start-up the mod's version is read and
// becomes the "original": its blocks are used wherever a keyboard version
// leaves the original picture alone, and it is found by its own bytes.

// Where each texture of kbm_ui.bin comes from (tools/glyphgen/art.txt).
struct Source {
  const char* label;
  const char* pack;
  const char* peg;
  const char* texture;  // "#0": the peg's first texture
  uint16_t w, h, fmt;
};
constexpr Source kSources[] = {
    {"hud_sheet_01", "pegfiles.vpp_xbox2", "interface-backend.peg_xbox2", "hud_sheet_01.tga", 768, 512, 0x191},
    {"hud_sheet_02", "pegfiles.vpp_xbox2", "interface-backend.peg_xbox2", "hud_sheet_02.tga", 512, 512, 0x191},
    {"hud_sheet_10", "pegfiles.vpp_xbox2", "interface-backend.peg_xbox2", "hud_sheet_10.tga", 512, 512, 0x191},
    {"hud_sheet_15", "pegfiles.vpp_xbox2", "interface-backend.peg_xbox2", "hud_sheet_15.tga", 768, 512, 0x191},
    {"px_base:px_btnaroup", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnaroup.tga", 32, 32, 0x191},
    {"px_base:px_btnaroupdwn", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnaroupdwn.tga", 64, 32, 0x191},
    {"px_base:px_btnb", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnb.tga", 32, 32, 0x191},
    {"px_base:px_btnl1", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnl1.tga", 64, 32, 0x191},
    {"px_base:px_btnl2", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnl2.tga", 64, 32, 0x191},
    {"px_base:px_btnr1", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnr1.tga", 64, 32, 0x191},
    {"px_base:px_btnr2", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnr2.tga", 64, 32, 0x191},
    {"px_base:px_btnselect", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnselect.tga", 64, 32, 0x191},
    {"px_base:px_btnthumbl", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnthumbl.tga", 64, 64, 0x191},
    {"px_base:px_btnthumbr", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnthumbr.tga", 64, 64, 0x191},
    {"px_base:px_btnx", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnx.tga", 32, 32, 0x191},
    {"px_base:px_btny", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btny.tga", 32, 32, 0x191},
    {"px_base:px_btna", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btna.tga", 32, 32, 0x191},
    {"px_base:px_btnaroall4", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnaroall4.tga", 64, 64, 0x191},
    {"px_base:px_btnarodown", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnarodown.tga", 32, 32, 0x191},
    {"px_base:px_btnaroleft", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnaroleft.tga", 32, 32, 0x191},
    {"px_base:px_btnarolftrght", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnarolftrght.tga", 64, 32, 0x191},
    {"px_base:px_btnaroright", "pegfiles.vpp_xbox2", "px_base.peg_xbox2", "px_btnaroright.tga", 32, 32, 0x191},
    {"px_pause_menu_base:px_btnl1b", "pegfiles.vpp_xbox2", "px_pause_menu_base.peg_xbox2", "px_btnl1b.tga", 64, 32, 0x191},
    {"px_pause_menu_base:px_btnr1b", "pegfiles.vpp_xbox2", "px_pause_menu_base.peg_xbox2", "px_btnr1b.tga", 64, 32, 0x191},
    {"px_thin", "misc.vpp_xbox2", "px_thin.peg_xbox2", "#0", 512, 512, 0x191},
    {"px_thinoutline", "misc.vpp_xbox2", "px_thinoutline.peg_xbox2", "#0", 512, 512, 0x192},
    {"px_thinvar", "misc.vpp_xbox2", "px_thinvar.peg_xbox2", "#0", 512, 512, 0x191},
};

// One DXT3 (0x191) or DXT5 (0x192) block as stored in guest memory (16-bit
// words in console byte order) to 16 RGBA pixels.
void DecodeBlock(const uint8_t* b, uint16_t fmt, uint8_t px[16][4]) {
  auto word = [b](int i) { return uint32_t((b[2 * i] << 8) | b[2 * i + 1]); };
  const uint32_t c0 = word(4), c1 = word(5);
  const uint32_t idx = word(6) | (word(7) << 16);
  uint8_t pal[4][3];
  for (int k = 0; k < 2; ++k) {
    const uint32_t c = k ? c1 : c0;
    pal[k][0] = uint8_t(((c >> 11) & 31) * 255 / 31);
    pal[k][1] = uint8_t(((c >> 5) & 63) * 255 / 63);
    pal[k][2] = uint8_t((c & 31) * 255 / 31);
  }
  for (int ch = 0; ch < 3; ++ch) {
    pal[2][ch] = uint8_t((2 * pal[0][ch] + pal[1][ch]) / 3);
    pal[3][ch] = uint8_t((pal[0][ch] + 2 * pal[1][ch]) / 3);
  }
  uint8_t alpha[8] = {};
  uint64_t abits = 0;
  if (fmt == 0x192) {
    const uint32_t a01 = word(0);
    alpha[0] = uint8_t(a01 & 0xFF);
    alpha[1] = uint8_t(a01 >> 8);
    for (int k = 2; k < 8; ++k)
      alpha[k] = alpha[0] > alpha[1]
                     ? uint8_t(((8 - k) * alpha[0] + (k - 1) * alpha[1]) / 7)
                     : k < 6 ? uint8_t(((6 - k) * alpha[0] + (k - 1) * alpha[1]) / 5) : uint8_t(k == 6 ? 0 : 255);
    abits = uint64_t(word(1)) | (uint64_t(word(2)) << 16) | (uint64_t(word(3)) << 32);
  }
  for (int i = 0; i < 16; ++i) {
    const uint8_t* c = pal[(idx >> (2 * i)) & 3];
    px[i][0] = c[0];
    px[i][1] = c[1];
    px[i][2] = c[2];
    px[i][3] = fmt == 0x192 ? alpha[(abits >> (3 * i)) & 7] : uint8_t(((word(i / 4) >> (4 * (i % 4))) & 15) * 17);
  }
}

// True when two blocks show the same picture, give or take the loss of
// re-encoding it (the keyboard versions re-encode every block they list).
bool SamePicture(const uint8_t* a, const uint8_t* b, uint16_t fmt) {
  uint8_t pa[16][4], pb[16][4];
  DecodeBlock(a, fmt, pa);
  DecodeBlock(b, fmt, pb);
  for (int i = 0; i < 16; ++i) {
    if (std::abs(pa[i][3] - pb[i][3]) > 32) return false;
    if (pa[i][3] < 8 && pb[i][3] < 8) continue;  // both see-through
    for (int ch = 0; ch < 3; ++ch)
      if (std::abs(pa[i][ch] - pb[i][ch]) > 32) return false;
  }
  return true;
}

// A texture's bytes in a peg file (u16 texture count at 0x10, then 0x48-byte
// entries from 0x18: u32 data offset, u16 width, height, format, name at
// +0x16; as tools/glyphgen reads it). Empty when missing or different.
std::string PegTexture(const std::string& peg, const Source& s, size_t bytes) {
  const auto* d = reinterpret_cast<const uint8_t*>(peg.data());
  auto be16 = [d](size_t o) { return unsigned((d[o] << 8) | d[o + 1]); };
  if (peg.size() < 0x18) return {};
  const unsigned count = be16(0x10);
  const bool by_index = s.texture[0] == '#';
  for (unsigned j = 0; j < count; ++j) {
    const size_t e = 0x18 + size_t(j) * 0x48;
    if (e + 0x48 > peg.size()) break;
    std::string name(reinterpret_cast<const char*>(d + e + 0x16), 0x30);
    name = name.substr(0, name.find('\0'));
    while (!name.empty() && name.front() >= 1 && name.front() < 32) name.erase(name.begin());
    while (!name.empty() && name.back() >= 1 && name.back() < 32) name.pop_back();
    if (by_index ? int(j) != std::atoi(s.texture + 1) : name != s.texture) continue;
    const uint32_t off = (uint32_t(be16(e)) << 16) | be16(e + 2);
    if (be16(e + 4) != s.w || be16(e + 6) != s.h || be16(e + 8) != s.fmt) return {};
    if (off + bytes > peg.size()) return {};
    return peg.substr(off, bytes);
  }
  return {};
}

void FollowModdedTextures() {
  std::map<std::string, std::unique_ptr<wml::Packfile>> packs;  // null: not changed by a mod
  std::map<std::string, std::string> pegs;
  int followed = 0;
  for (FontTex& t : g_fonts) {
    const Source* s = nullptr;
    for (const Source& c : kSources) s = s ? s : (!std::strcmp(c.label, t.name) ? &c : nullptr);
    if (!s || t.data.empty()) continue;
    auto pit = packs.find(s->pack);
    if (pit == packs.end()) {
      std::unique_ptr<wml::Packfile> pack;
      const auto file = wml::ModdedGameFile(std::string("packfiles/") + s->pack);
      if (!file.empty()) {
        pack = std::make_unique<wml::Packfile>();
        std::string error;
        if (!pack->Load(file, &error)) {
          REXLOG_WARN("Glyphs: could not read {} from a mod: {}", s->pack, error);
          pack.reset();
        }
      }
      pit = packs.emplace(s->pack, std::move(pack)).first;
    }
    if (!pit->second) continue;
    const std::string peg_key = std::string(s->pack) + "/" + s->peg;
    auto git = pegs.find(peg_key);
    if (git == pegs.end()) {
      std::string data;
      if (!pit->second->Read(s->peg, data)) data.clear();
      git = pegs.emplace(peg_key, std::move(data)).first;
    }
    const size_t bytes = std::max<size_t>(t.size, t.key_offset + 4096u);
    const std::string tex = PegTexture(git->second, *s, bytes);
    if (tex.empty()) {
      REXLOG_WARN("Glyphs: {} has a different size or format in a mod; its prompts stay as controller buttons",
                  t.name);
      continue;
    }
    const auto* m = reinterpret_cast<const uint8_t*>(tex.data());
    bool same = !std::memcmp(m + t.key_offset, t.pages[0].data(), 4096);
    for (size_t b = 0; b < t.offsets.size() && same; ++b)
      same = !std::memcmp(m + t.offsets[b], t.data[0].data() + b * 16, 16);
    if (same) continue;
    for (size_t b = 0; b < t.offsets.size(); ++b) {
      uint8_t* original = t.data[0].data() + b * 16;
      for (size_t v = 1; v < t.data.size(); ++v) {
        uint8_t* block = t.data[v].data() + b * 16;
        if (SamePicture(block, original, s->fmt)) std::memcpy(block, m + t.offsets[b], 16);
      }
      std::memcpy(original, m + t.offsets[b], 16);
    }
    MakePages(t, m + t.key_offset);
    ++followed;
    REXLOG_INFO("Glyphs: {} is changed by a mod; the keyboard pictures go on the mod's version", t.name);
  }
  if (followed) REXLOG_INFO("Glyphs: {} UI textures follow a mod's changes", followed);
}

bool LoadFonts() {
  const auto path = sr::AppRoot() / "kbm_ui.bin";
  FILE* f = std::fopen(path.string().c_str(), "rb");
  if (!f) {
    REXLOG_INFO("Glyphs: {} not found; button prompts stay as controller buttons", path.string());
    return false;
  }
  char magic[4];
  uint32_t count = 0, versions = 0;
  bool ok = std::fread(magic, 1, 4, f) == 4 && !std::memcmp(magic, "SRG3", 4) &&
            std::fread(&count, 4, 1, f) == 1 && std::fread(&versions, 4, 1, f) == 1 && count < 64 &&
            versions >= 1 && versions <= 8;
  for (uint32_t i = 0; ok && i < count; ++i) {
    FontTex t;
    uint32_t blocks = 0;
    std::vector<uint8_t> page(4096);
    ok = std::fread(t.name, 1, 48, f) == 48 && std::fread(&t.size, 4, 1, f) == 1 &&
         std::fread(&blocks, 4, 1, f) == 1 && blocks < 100000;
    uint32_t flags = 0;
    ok = ok && std::fread(&flags, 4, 1, f) == 1;
    if (ok && (flags & 2)) ok = std::fread(&t.key_offset, 4, 1, f) == 1 && t.key_offset % 4096 == 0;
    ok = ok && std::fread(page.data(), 1, 4096, f) == 4096;
    t.small = (flags & 1) != 0;
    ok = ok && (t.small || t.size >= t.key_offset + 4096u);
    if (!ok) break;
    t.offsets.resize(blocks);
    ok = std::fread(t.offsets.data(), 4, blocks, f) == blocks;
    for (uint32_t v = 0; ok && v < versions; ++v) {
      std::vector<uint8_t> d(size_t(blocks) * 16);
      ok = std::fread(d.data(), 1, d.size(), f) == d.size();
      t.data.push_back(std::move(d));
    }
    for (uint32_t o : t.offsets) ok = ok && o + 16 <= t.size;
    if (!ok) break;
    MakePages(t, page.data());
    g_fonts.push_back(std::move(t));
  }
  std::fclose(f);
  if (!ok) { g_fonts.clear(); REXLOG_WARN("Glyphs: {} is damaged; not used", path.string()); return false; }
  FollowModdedTextures();
  for (unsigned i = 0; i < g_fonts.size(); ++i)
    for (auto& pv : g_fonts[i].pages) {
      auto& keys = g_fonts[i].small ? g_small_keys : g_font_keys;
      const uint64_t k = g_fonts[i].small ? KeySmall(pv.data()) : Key(pv.data());
      bool dup = false;
      auto range = keys.equal_range(k);
      for (auto it = range.first; it != range.second; ++it) dup = dup || it->second == i;
      if (!dup) keys.emplace(k, i);
    }
  REXLOG_INFO("Glyphs: {} UI textures with keyboard button pictures loaded", g_fonts.size());
  return !g_fonts.empty();
}

// Which version all of a font's icon blocks currently show, or -1.
int FontVersion(const uint8_t* tex, const FontTex& t, int prefer = -1) {
  // Versions can be identical (a picture that looks the same in two
  // contexts): report the wanted one when it matches, so it isn't rewritten.
  if (prefer >= 0 && size_t(prefer) < t.data.size()) {
    bool all = true;
    for (size_t b = 0; b < t.offsets.size() && all; ++b)
      all = !std::memcmp(tex + t.offsets[b], t.data[prefer].data() + b * 16, 16);
    if (all) return prefer;
  }
  for (size_t v = 0; v < t.data.size(); ++v) {
    bool all = true;
    for (size_t b = 0; b < t.offsets.size() && all; ++b)
      all = !std::memcmp(tex + t.offsets[b], t.data[v].data() + b * 16, 16);
    if (all) return int(v);
  }
  return -1;
}

struct FoundFont { uint32_t address; unsigned font; };
uint32_t PhysOf(uint32_t a) { return a >= 0xE0000000u ? (a - 0xE0000000u + 0x1000u) : sr::PhysMask(a); }
std::vector<FoundFont> g_found_fonts;

#ifdef _WIN32
// Host pointer for a guest physical-view address (the 0xE0000000 view sits
// 4 KB further on in the host mapping, as REX_RAW_ADDR does).
uint8_t* HostPointer(uint8_t* base, uint32_t address) {
  return base + address + SrHostOffset(address);
}

// Physical memory is visible through three guest views (0xA0000000 4 KB
// pages, 0xC0000000 16 MB pages, 0xE0000000 4 KB pages). An allocation is
// only accessible through the view it was made in, so all three are scanned.
size_t g_scanned_bytes[3] = {};

constexpr size_t kPage = 0x1000;
constexpr size_t kMaxPages = 4096;  // asked about at once: 16 MB

// Which of `count` pages from `from` can be read right now. Not with VirtualQuery: it walks to the end of the region it
// is asked about, 10 ms for 512 MB, and no other thread can change the protection of a page meanwhile, which the game
// and the GPU thread do all the time. Wine on a Mac doesn't know its working set, there it has to be VirtualQuery.
void ReadablePages(const uint8_t* from, size_t count, bool* readable) {
  static std::vector<PSAPI_WORKING_SET_EX_INFORMATION> pages(kMaxPages);
  static const bool working_set = !sr::WineOnMac();
  std::fill_n(readable, count, false);
  if (working_set) {
    for (size_t i = 0; i < count; ++i) pages[i].VirtualAddress = const_cast<uint8_t*>(from + i * kPage);
    if (!K32QueryWorkingSetEx(GetCurrentProcess(), pages.data(), DWORD(count * sizeof(pages[0])))) return;
    // Bit 4 of the protection is PAGE_GUARD; a page without access is not in the working set.
    for (size_t i = 0; i < count; ++i)
      readable[i] = pages[i].VirtualAttributes.Valid && !(pages[i].VirtualAttributes.Win32Protection & 16);
    return;
  }
  for (size_t i = 0; i < count;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(from + i * kPage, &mbi, sizeof(mbi))) return;
    const DWORD p = mbi.Protect & 0xFF;
    const bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) &&
                    (p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_EXECUTE_READ ||
                     p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY);
    const size_t n = std::min(count - i, std::max<size_t>(1, mbi.RegionSize / kPage));
    std::fill_n(readable + i, n, ok);
    i += n;
  }
}

// `slice` pages at a time with a pause in between, so that the game's threads don't feel it.
void ScanView(uint8_t* base, uint32_t view, size_t slice, size_t& scanned) {
  static bool readable[kMaxPages], texture_pages[kMaxPages];
  uint8_t* start = HostPointer(base, view);
  uint8_t* end = start + kPhysicalSize;
  uint8_t* piece = start;
  size_t count = 0;
  auto found = [&](unsigned font, uint8_t* tex) {
    const FontTex& t = g_fonts[font];
    if (size_t(end - tex) < t.size) return;
    const size_t pages = (t.size + kPage - 1) / kPage;
    if (pages > kMaxPages) return;
    // A blank page looks like eight of the small pictures, so this runs for very many pages: only a texture that
    // reaches out of the piece needs another question to the system.
    const bool* ok = readable + (tex - piece) / ptrdiff_t(kPage);
    if (tex < piece || size_t(tex - piece) / kPage + pages > count) {
      ReadablePages(tex, pages, texture_pages);
      ok = texture_pages;
    }
    if (std::find(ok, ok + pages, false) != ok + pages || FontVersion(tex, t) < 0) return;
    const uint32_t address = view + uint32_t(tex - start);
    for (auto& f : g_found_fonts)
      if (PhysOf(f.address) == PhysOf(address)) return;
    g_found_fonts.push_back({address, font});
    REXLOG_INFO("Glyphs: {}{} found at {:08X}", t.small ? "" : "font ", t.name, address);
  };
  for (; piece < end && !g_stop.load(); piece += slice * kPage) {
    count = std::min(slice, size_t(end - piece) / kPage);
    ReadablePages(piece, count, readable);
    for (size_t i = 0; i < count; ++i) {
      if (!readable[i]) continue;
      uint8_t* page = piece + i * kPage;
      scanned += kPage;
      auto franges = g_font_keys.equal_range(Key(page));
      for (auto it = franges.first; it != franges.second; ++it) {
        const uint32_t offset = g_fonts[it->second].key_offset;
        if (size_t(page - start) >= offset) found(it->second, page - offset);
      }
      auto sranges = g_small_keys.equal_range(KeySmall(page));
      for (auto it = sranges.first; it != sranges.second; ++it) found(it->second, page);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Scan(uint8_t* base, size_t slice) {
  // Without the second physical block 0xC0000000 is one more view of the first 512 MB (its fonts are found
  // through 0xA0000000); with it, it is the block.
  const uint32_t views[3] = {0xA0000000u, 0xC0000000u, 0xE0000000u};
  for (int i = 0; i < 3; ++i) {
    g_scanned_bytes[i] = 0;
    if (views[i] == 0xC0000000u && !sr::SecondBlockMapped()) continue;
    ScanView(base, views[i], slice, g_scanned_bytes[i]);
  }
}

// Scanning reads a little of every committed physical page (about 1.5 GB of
// address space), so it only runs when keyboard pictures are wanted: a quick
// series of scans after the device or context changes (a menu's textures load
// a moment after it opens), then one every few seconds for textures that load
// later. With a controller nothing needs finding: textures show their
// original pictures when loaded, and the ones already switched are restored
// from the list below.
void Worker() {
  using namespace std::chrono;
  static constexpr int kQuickScansMs[] = {0, 300, 700, 1500, 3000};
  constexpr int kQuickScans = int(sizeof(kQuickScansMs) / sizeof(kQuickScansMs[0]));
  auto next_scan = steady_clock::now();
  int quick = 0;
  int last_want = -1;
  int last_logged_count = -1;
  for (;;) {
    std::this_thread::sleep_for(milliseconds(100));
    std::lock_guard<std::mutex> lock(g_memory_mutex);
    if (g_stop.load()) return;
    uint8_t* base = g_base.load();
    if (!base) continue;
    const auto now = steady_clock::now();
    const int want_now = g_device.load() ? 1 + g_context.load() : 0;
    if (want_now != last_want) {
      last_want = want_now;
      quick = 0;
      next_scan = now;
    }
    if (want_now != 0 && now >= next_scan) {
      // The quick ones find a menu's pictures as it opens, the later ones have time.
      size_t slice = kMaxPages;
      if (quick + 1 < kQuickScans) {
        next_scan = now + milliseconds(kQuickScansMs[quick + 1] - kQuickScansMs[quick]);
        ++quick;
      } else {
        next_scan = now + seconds(5);
        slice = kMaxPages / 16;
      }
      Scan(base, slice);
      const auto took = duration_cast<milliseconds>(steady_clock::now() - now).count();
      if (int(g_found_fonts.size()) != last_logged_count) {
        last_logged_count = int(g_found_fonts.size());
        REXLOG_INFO("Glyphs: {} UI textures found (scanned {} / {} / {} MB in {} ms)", g_found_fonts.size(),
                    g_scanned_bytes[0] >> 20, g_scanned_bytes[1] >> 20, g_scanned_bytes[2] >> 20, took);
      }
    }
    const int want = g_device.load() ? 1 + g_context.load() : 0;
    for (size_t i = 0; i < g_found_fonts.size();) {
      const FontTex& t = g_fonts[g_found_fonts[i].font];
      uint8_t* p = HostPointer(base, g_found_fonts[i].address);
      const int have = FontVersion(p, t, want);
      if (have < 0) {
        g_found_fonts.erase(g_found_fonts.begin() + i);
        continue;
      }
      if (have != want && want < int(t.data.size())) {
        // Written through the SDK's guest memory, which tells the GPU side
        // the texture memory changed (write watches) so it is re-read.
        auto* memory = REX_GUEST_MEMORY();
        for (size_t b = 0; b < t.offsets.size(); ++b) {
          const auto* block = reinterpret_cast<const std::byte*>(t.data[want].data() + b * 16);
          if (!memory || !memory->CopyTo(g_found_fonts[i].address + t.offsets[b], std::span(block, 16)))
            std::memcpy(p + t.offsets[b], block, 16);
        }
        REXLOG_INFO("Glyphs: {} at {:08X} switched to {} (was {})", t.name, g_found_fonts[i].address,
                    want == 0 ? "controller" : want == 1 ? "keyboard (menus)" : want == 2 ? "keyboard (on foot)" : want == 3 ? "keyboard (vehicle)" : "keyboard (creator)",
                    have);
      }
      ++i;
    }
  }
}
#endif

}  // namespace

void GlyphsNoteInput(uint8_t* base, bool controller_used, bool kbm_used, GlyphContext context) {
#ifdef _WIN32
  // Loaded on the worker thread: reading a mod's packfiles takes a moment.
  std::call_once(g_start, [] {
    std::thread([] {
      if (!LoadFonts()) {
        g_loaded.store(-1);
        return;
      }
      g_loaded.store(1);
      Worker();
    }).detach();
  });
  if (g_loaded.load(std::memory_order_relaxed) < 0) return;
  sr::SecondBlockMapped();  // decided here, on a game thread, for the scan thread
  g_base.store(base, std::memory_order_relaxed);
  if (controller_used && !kbm_used) g_device.store(0, std::memory_order_relaxed);
  else if (kbm_used && !controller_used) g_device.store(1, std::memory_order_relaxed);
  g_context.store(int(context), std::memory_order_relaxed);
#else
  (void)base; (void)controller_used; (void)kbm_used; (void)context;
#endif
}

void StopGlyphs() {
  g_stop.store(true);  // a scan ends after the piece it is at
  std::lock_guard<std::mutex> lock(g_memory_mutex);
}

}  // namespace sr
