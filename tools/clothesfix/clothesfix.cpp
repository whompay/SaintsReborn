// clothesfix - builds dist/core/ClothesFix/clothes.bin, new bone weights for a few
// models whose clothes or hair hang on the wrong part of the skeleton.
//
//   clothesfix <game packfiles folder> <output clothes.bin>
//
// Setup runs this on the player's PC. It reads the models, skeletons and tables
// from the player's own game files and works out new weights for:
//   - skirts, coats and long shirts the legs walk out of: the cloth takes over how
//     the skin under it moves, tried out on a few long steps,
//   - locks of hair that hang on the bones of an arm or the chest: they go to the head,
//   - the tie of the player's work shirts, which sinks into the shirt at a run: it
//     moves like the shirt right behind it.
// Shape, order and textures stay as they are. No game data is stored in this
// repository; the result only exists in the player's dist folder.
//
// Output format (big-endian), read by core/ClothesFix/patch.lua:
//   "CLTH", u32 model count
//   per model: u16 name length, name, u32 file size, u32 row count, u32 checksum of
//   the bytes to be replaced, then per row u32 file offset, u8 weights[4], u8 bones[4].
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "packfile.h"

#pragma STDC FP_CONTRACT OFF  // the same result on every processor

namespace fs = std::filesystem;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// Models to look at: each was looked at in the game with the fix.
const char* const kModels[] = {
    "lc_l_f_luz",           "ac_w_f_racing-libby",  "ac_w_f_escort-jenna",     "ac_w_f_vandalism-mary",
    "ac_a_f_vandilism-girl", "ac_l_f_madam-loreana", "ac_b_m_hitman-marcel",    "ac_b_m_chopshop-sampson",
    "lc_l_m_manuelorejuela", "ac_w_m_hijacking-ralph", "ac_b_m_vandalism-jack", "ac_b_m_racing-tyrell",
    "ac_a_m_hitman_ser"};
const char* const kOnePiece = "lc_l_f_luz";  // her skirt needs the corners the rule for hands leaves out

constexpr int kShared = 41;  // the first bones are the body; later ones are clothes and hair

[[noreturn]] void Bad(const std::string& why) { throw std::runtime_error(why); }

// ---- small vectors ---------------------------------------------------------------
struct V3 {
  double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Len(V3 a) { return std::sqrt(Dot(a, a)); }

using Tri = std::array<int, 3>;
using Four = std::array<int, 4>;
using Weights = std::array<double, 4>;

struct Skin {  // per vertex: weights and skeleton bones
  std::vector<Weights> w;
  std::vector<Four> b;
};

// ---- reading files ---------------------------------------------------------------
struct Bytes {
  const std::string& d;
  void Check(size_t o, size_t n) const {
    if (o > d.size() || n > d.size() - o) Bad("the file ends too early");
  }
  uint8_t U8(size_t o) const { Check(o, 1); return uint8_t(d[o]); }
  uint32_t U16(size_t o) const { return uint32_t(U8(o)) << 8 | U8(o + 1); }
  uint32_t U32(size_t o) const { return U16(o) << 16 | U16(o + 2); }
  float F32(size_t o) const {
    const uint32_t v = U32(o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  std::string Text(size_t o) const {
    const size_t e = d.find('\0', o);
    if (o > d.size() || e == std::string::npos) Bad("a name has no end");
    return d.substr(o, e - o);
  }
};
size_t Up(size_t x, size_t n) { return (x + n - 1) / n * n; }

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(uint8_t(c)));
  return s;
}
std::string Plain(const std::string& s) {
  std::string out;
  for (char c : Lower(s))
    if (c != '-' && c != '_' && c != ' ') out += c;
  return out;
}

struct Rig {
  std::vector<std::string> names;
  std::vector<int> up;  // the bone above, -1 = none
  std::vector<V3> rest;  // where each bone is in the model's own pose

  int Find(std::initializer_list<const char*> want) const {
    for (size_t i = 0; i < names.size(); ++i)
      for (const char* w : want)
        if (Plain(names[i]) == w) return int(i);
    return -1;
  }
  bool Under(int i, const std::vector<int>& tops) const {
    for (; i >= 0; i = up[i])
      if (std::find(tops.begin(), tops.end(), i) != tops.end()) return true;
    return false;
  }
};

Rig ReadRig(const std::string& data) {
  const Bytes f{data};
  const uint32_t n = f.U32(36), step = f.U32(32) & 4 ? 36 : 32;
  const size_t at = 64 + 4 * size_t(n), end = at + size_t(n) * step;
  if (n == 0 || n >= 200 || end > data.size()) Bad("not a skeleton");
  Rig rig;
  std::vector<size_t> name(n);
  for (uint32_t i = 0; i < n; ++i) {
    const size_t o = at + size_t(i) * step;
    name[i] = f.U32(o);
    const int u = int(f.U32(o + 28));
    if (u >= int(i)) Bad("a bone hangs from a later one");
    const V3 p{f.F32(o + 16), f.F32(o + 20), f.F32(o + 24)};
    rig.up.push_back(u < 0 ? -1 : u);
    rig.rest.push_back(u < 0 ? p : rig.rest[u] + p);
  }
  // The names start where bone 0's name ("Root") lands so that every other one fits too.
  const std::string root = data.find(std::string("Root\0", 5), end) != std::string::npos ? std::string("Root\0", 5)
                                                                                          : std::string("root\0", 5);
  for (size_t text = data.find(root, end); text != std::string::npos; text = data.find(root, text + 1)) {
    const int64_t base = int64_t(text) - int64_t(name[0]);
    bool fits = true;
    for (size_t o : name) {
      const int64_t p = base + int64_t(o);
      fits = fits && p >= 0 && p < int64_t(data.size());
      if (!fits) break;
      const uint8_t before = p ? uint8_t(data[size_t(p) - 1]) : 0;
      fits = before == 0 || before == 0xCC || before == 0xFF || o == 0;
      if (!fits) break;
    }
    if (!fits) continue;
    for (size_t o : name) rig.names.push_back(f.Text(size_t(base + int64_t(o))));
    return rig;
  }
  Bad("no person's skeleton");
}

struct Draw {
  uint32_t start = 0, count = 0;
};
struct Level {  // one level of detail
  uint32_t flags = 0, nv = 0, ni = 0, stride = 0;
  bool has_vb = false, has_ib = false;
  size_t vb = 0, ib = 0;
  std::vector<Draw> draws;
  std::vector<std::pair<uint32_t, std::vector<Draw>>> groups;  // by variant id
  std::vector<V3> pos, normal;
  std::vector<Weights> w;
  std::vector<Four> own;  // bones, as numbers of the model's own list
  std::vector<int> strip;

  void Triangles(const std::vector<Draw>& list, std::vector<Tri>& out) const {
    for (const Draw& q : list) {
      const size_t end = std::min<size_t>(size_t(q.start) + q.count, strip.size());
      for (size_t i = q.start; i + 2 < end; ++i) {
        Tri t{strip[i], strip[i + 1], strip[i + 2]};
        if ((i - q.start) & 1) std::swap(t[0], t[1]);
        if (t[0] < int(nv) && t[1] < int(nv) && t[2] < int(nv) && t[0] != t[1] && t[1] != t[2] && t[0] != t[2])
          out.push_back(t);
      }
    }
  }
};

struct Mesh {  // a .cmesh_xbox2 file, version 28 (read by the game in 82238510, 8223D768, 82235318)
  std::vector<int> bones;  // the skeleton's bones this model uses; empty = all, in order
  std::vector<Level> levels;

  int Bone(int own) const { return bones.empty() ? own : bones[size_t(std::min<int>(own, int(bones.size()) - 1))]; }
  int Own(int bone) const {
    if (bones.empty()) return bone < 256 ? bone : -1;
    const auto it = std::find(bones.begin(), bones.end(), bone);
    return it == bones.end() || it - bones.begin() > 255 ? -1 : int(it - bones.begin());
  }
  std::vector<Four> Bones(const Level& l) const {
    std::vector<Four> out(l.own.size());
    for (size_t v = 0; v < out.size(); ++v)
      for (int k = 0; k < 4; ++k) out[v][k] = Bone(l.own[v][k]);
    return out;
  }
};

Mesh ReadMesh(const std::string& data) {
  const Bytes f{data};
  if (data.size() < 64 || f.U32(0) != 0x424BD00D || f.U16(4) != 28) Bad("not a version 28 model");
  Mesh m;
  size_t o = 64;
  const uint32_t textures = f.U16(12);
  o = Up(o, 16) + 4 * textures;
  o = Up(o, 16) + 1;
  for (uint32_t i = 0; i < textures; ++i) o += f.Text(o).size() + 1;
  if (f.U16(14)) o = Up(o, 16) + 96 * size_t(f.U16(14));
  if (const uint32_t n = f.U16(36)) {
    o = Up(o, 16);
    for (uint32_t i = 0; i < n; ++i) m.bones.push_back(int(f.U32(o + 4 * i)));
    o += 4 * n;
  }
  {  // materials
    const size_t h = Up(o, 16);
    o = h + 12;
    const uint32_t n = f.U16(h), tail = f.U16(h + 2);
    if (n) {
      o = Up(o, 16);
      const size_t at = o;
      o = Up(o + 56 * size_t(n), 16);
      for (uint32_t i = 0; i < n; ++i) {
        const size_t a = at + 56 * i;
        o = Up(o, 4) + 12 * f.U16(a + 10);
        o = Up(o, 4) + 8 * f.U16(a + 20);
        for (int c : {28, 40}) {
          o = Up(o, 16) + 24 * f.U16(a + c);
          o = Up(o, 16) + 2 * f.U16(a + c + 2);
        }
        o = Up(o, 4) + 6 * f.U16(a + 8);
      }
    }
    if (tail) {
      o = Up(o, 4);
      const size_t at = o;
      o += 16 * tail;
      for (uint32_t i = 0; i < tail; ++i) o = Up(o, 4) + 4 * f.U16(at + 16 * i + 8);
    }
  }
  const size_t R = Up(o, 4);  // render data
  const uint32_t n = f.U16(R + 28);
  if (f.U32(44) != 1 || n == 0 || n > 8) Bad("render data not understood");
  const auto draws = [&](size_t at, uint32_t count) {
    std::vector<Draw> list;
    for (uint32_t j = 0; j < count; ++j) list.push_back({f.U32(at + 8 * j), f.U16(at + 8 * j + 4)});
    return list;
  };
  o = Up(R + 56, 16);
  const size_t rec = o;
  o += 16 * n;
  size_t extra = 0;
  if (f.U32(R + 36)) {
    extra = o = Up(o, 16);
    o += 12 * n;
  }
  m.levels.resize(n);
  for (uint32_t i = 0; i < n; ++i) {
    Level& l = m.levels[i];
    l.flags = f.U16(rec + 16 * i);
    if (const uint32_t k = f.U16(rec + 16 * i + 2)) {
      o = Up(o, 16);
      l.draws = draws(o, k);
      o += 8 * k;
    }
    o = Up(o, 16);
    l.has_vb = f.U32(o + 4);
    l.has_ib = f.U32(o + 8);
    l.nv = f.U16(o + 12);
    l.ni = f.U16(o + 14);
    l.stride = f.U16(o + 16);
    o += 88;
    if (extra) {
      if (const uint32_t k = f.U16(extra + 12 * i + 2)) o = Up(o, 16) + 8 * k;
      o = Up(o, 16);
      const uint32_t a = f.U16(o + 8), b = f.U16(o + 10);
      o = Up(o + 16, 32) + 2 * a;
      o = Up(o, 32) + 2 * b;
    }
  }
  {
    o = Up(o, 16);
    const uint32_t k = f.U16(R + 50);
    const size_t at = o;
    o = Up(o + 16 * size_t(k), 4);
    for (uint32_t j = 0; j < k; ++j) o += 16 * f.U16(at + 16 * j + 10);
  }
  if (f.U32(R + 44)) {
    o = Up(o, 16) + 4 * n;
    const uint32_t g = f.U16(R + 48);
    for (Level& l : m.levels) {
      o = Up(o, 64);
      const size_t at = o;
      o += 12 * g;
      for (uint32_t j = 0; j < g; ++j) {
        o = Up(o, 16);
        const uint32_t c = f.U16(at + 12 * j + 8);
        l.groups.emplace_back(f.U32(at + 12 * j), draws(o, c));
        o += 8 * c;
      }
    }
  }
  if (f.U32(R + 40)) {
    o = Up(o, 16);
    const size_t at = o;
    o += 8 * n;
    for (uint32_t i = 0; i < n; ++i) o = Up(o, 16) + 8 * f.U16(at + 8 * i);
  }
  size_t size = 0;
  for (Level& l : m.levels) {
    if (!l.has_ib || !l.has_vb || l.flags & 0x20 || l.stride < 24) Bad("a level of detail has no vertices of its own");
    l.ib = size = Up(size, 32);
    size += 2 * size_t(l.ni);
    l.vb = size = Up(size, 32);
    size += size_t(l.stride) * l.nv;
  }
  const size_t base = Up(o, 4096);
  f.Check(base, size);
  for (Level& l : m.levels) {
    l.ib += base;
    l.vb += base;
    for (uint32_t i = 0; i < l.ni; ++i) l.strip.push_back(int(f.U16(l.ib + 2 * i)));
    for (uint32_t v = 0; v < l.nv; ++v) {
      const size_t p = l.vb + size_t(v) * l.stride;
      l.pos.push_back({f.F32(p), f.F32(p + 4), f.F32(p + 8)});
      Weights w;
      Four b;
      for (int k = 0; k < 4; ++k) {
        w[k] = f.U8(p + 12 + k) / 255.0;
        b[k] = f.U8(p + 16 + k);
      }
      l.w.push_back(w);
      l.own.push_back(b);
      const uint32_t packed = f.U32(p + 20);
      const auto part = [&](int shift) { return (int((packed >> shift & 1023) ^ 512) - 512) / 511.0; };
      l.normal.push_back({part(0), part(10), part(20)});
    }
  }
  return m;
}

// ---- the game's tables (.xtbl) ----------------------------------------------------
struct Node {
  std::string tag, text;  // text = what stands before the first child, without spaces around it
  std::vector<Node> kids;

  template <class F>
  void Each(const F& f) const {
    f(*this);
    for (const Node& k : kids) k.Each(f);
  }
};

std::string Strip(const std::string& s) {
  const char* const space = " \t\r\n\v\f";
  const size_t a = s.find_first_not_of(space);
  return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(space) - a + 1);
}

// Reads one element from s[at] ("<" of its start tag); false = not well formed.
bool ReadNode(const std::string& s, size_t& at, Node& out, int depth = 0) {
  if (depth > 64) return false;
  size_t e = s.find('>', at);
  if (e == std::string::npos) return false;
  std::string head = s.substr(at + 1, e - at - 1);
  at = e + 1;
  const bool closed = !head.empty() && head.back() == '/';
  if (closed) head.pop_back();
  out.tag = head.substr(0, head.find_first_of(" \t\r\n"));
  if (closed) return true;
  while (true) {
    e = s.find('<', at);
    if (e == std::string::npos) return false;
    if (out.kids.empty()) out.text += s.substr(at, e - at);
    at = e;
    if (s.compare(at, 4, "<!--") == 0) {
      e = s.find("-->", at);
      if (e == std::string::npos) return false;
      at = e + 3;
    } else if (s.compare(at, 2, "</") == 0) {
      e = s.find('>', at);
      if (e == std::string::npos || Strip(s.substr(at + 2, e - at - 2)) != out.tag) return false;
      at = e + 1;
      out.text = Strip(out.text);
      return true;
    } else {
      out.kids.emplace_back();
      if (!ReadNode(s, at, out.kids.back(), depth + 1)) return false;
    }
  }
}
bool ReadTable(const std::string& s, Node& root) {
  size_t at = 0;
  while ((at = s.find('<', at)) != std::string::npos) {
    if (s.compare(at, 4, "<!--") == 0)
      at = s.find("-->", at);
    else if (s.compare(at, 2, "<?") == 0 || s.compare(at, 2, "<!") == 0)
      at = s.find('>', at);
    else
      return ReadNode(s, at, root);
  }
  return false;
}

// "12", "12, 13", "12 13"
bool Numbers(const std::string& s, std::set<uint32_t>& out) {
  size_t i = 0;
  while (true) {
    const size_t start = i;
    while (i < s.size() && std::isdigit(uint8_t(s[i]))) ++i;
    if (i == start || i - start > 9) return false;
    out.insert(uint32_t(std::stoul(s.substr(start, i - start))));
    if (i == s.size()) return true;
    int commas = 0, blanks = 0;
    for (; i < s.size() && (s[i] == ',' || std::isspace(uint8_t(s[i]))); ++i) {
      commas += s[i] == ',';
      blanks += s[i] == ' ';
    }
    if (commas > 1 || (!commas && !blanks)) return false;
  }
}

// The sets of parts a character can be made with, the largest first; empty = all of them, always.
std::vector<std::set<uint32_t>> Looks(const std::string& table) {
  Node root;
  if (!ReadTable(table, root)) return {};
  std::set<std::set<uint32_t>> found;
  root.Each([&](const Node& variant) {
    if (variant.tag != "Variant") return;
    std::vector<std::vector<std::set<uint32_t>>> groups;
    variant.Each([&](const Node& ids) {
      if (ids.tag != "Variant_IDs") return;
      for (const Node& g : ids.kids) {
        std::vector<std::set<uint32_t>> options;
        g.Each([&](const Node& e) {
          for (const Node& c : e.kids) {
            std::set<uint32_t> list;
            if (c.kids.empty() && Lower(c.tag).find("id") != std::string::npos && Numbers(c.text, list))
              options.push_back(list);
          }
        });
        if (!options.empty()) groups.push_back(options);
      }
    });
    size_t most = 0;
    for (const auto& g : groups) most = std::max(most, g.size());
    for (size_t k = 0; k < std::min<size_t>(most, 6); ++k) {
      std::set<uint32_t> look;
      for (const auto& g : groups) look.insert(g[k % g.size()].begin(), g[k % g.size()].end());
      found.insert(look);
    }
  });
  std::vector<std::set<uint32_t>> out(found.begin(), found.end());
  std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
  return out;
}

// The bones that the cloth simulations named in this character's entry move.
std::set<std::string> Moved(const std::string& simulations, const std::string& character) {
  std::set<std::string> want, out;
  const std::string open = "<Simulation_Name>", close = "</Simulation_Name>";
  for (size_t at = 0; (at = character.find(open, at)) != std::string::npos;) {
    at += open.size();
    const size_t e = character.find('<', at);
    if (e != std::string::npos && character.compare(e, close.size(), close) == 0)
      want.insert(Strip(character.substr(at, e - at)));
  }
  Node root;
  if (!ReadTable(simulations, root)) return out;
  root.Each([&](const Node& e) {
    bool named = false;
    for (const Node& c : e.kids) named |= c.tag == "Name" && want.count(c.text);
    if (named)
      e.Each([&](const Node& x) {
        if (!x.text.empty()) out.insert(Plain(x.text));
      });
  });
  return out;
}

// ---- weights ---------------------------------------------------------------------
using Row = std::vector<double>;  // the share of every bone

Row Spread(const Weights& w, const Four& b, size_t bones) {
  Row m(bones);
  for (int k = 0; k < 4; ++k) m.at(size_t(b[k])) += w[k];
  return m;
}
// The four strongest bones, in the 255ths the file holds.
void Strongest(const Row& m, Weights& w, Four& b) {
  std::vector<int> q(m.size());
  for (size_t i = 0; i < q.size(); ++i) q[i] = int(i);
  std::stable_sort(q.begin(), q.end(), [&](int x, int y) { return m[x] > m[y]; });
  double sum = 0;
  for (int k = 0; k < 4; ++k) sum += m[q[k]];
  sum = std::max(sum, 1e-9);
  std::array<int, 4> f;
  int left = 255;
  for (int k = 0; k < 4; ++k) left -= f[k] = int(std::floor(m[q[k]] / sum * 255 + 1e-6));
  f[0] += left;
  for (int k = 0; k < 4; ++k) {
    w[k] = f[k] / 255.0;
    b[k] = f[k] > 0 ? q[k] : q[0];
  }
}
double Share(const Weights& w, const Four& b, const std::vector<char>& on) {
  double s = 0;
  for (int k = 0; k < 4; ++k)
    if (size_t(b[k]) < on.size() && on[size_t(b[k])]) s += w[k];
  return s;
}

// Vertices in the same place get the same number.
std::vector<int> Places(const std::vector<V3>& pos, double grid) {
  std::map<std::array<double, 3>, int> seen;
  std::vector<int> out;
  for (const V3& p : pos) {
    const std::array<double, 3> key{std::nearbyint(p.x * grid), std::nearbyint(p.y * grid), std::nearbyint(p.z * grid)};
    out.push_back(seen.emplace(key, int(seen.size())).first->second);
  }
  return out;
}
// Which vertices hang together: a number each, -1 = not used.
std::vector<int> Pieces(const std::vector<int>& place, const std::vector<Tri>& tris) {
  std::vector<int> up(place.size());
  for (size_t i = 0; i < up.size(); ++i) up[i] = int(i);
  const auto root = [&](int x) {
    while (up[x] != x) x = up[x] = up[up[x]];
    return x;
  };
  for (const Tri& t : tris) {
    up[root(place[t[1]])] = root(place[t[0]]);
    up[root(place[t[2]])] = root(place[t[0]]);
  }
  std::vector<int> out(place.size(), -1);
  for (const Tri& t : tris)
    for (int v : t) out[v] = root(place[v]);
  return out;
}

// ---- a long step -----------------------------------------------------------------
constexpr int kSteps[][2] = {{28, -22}, {-22, 28}, {45, -10}, {14, 14}};  // degrees, left and right thigh

struct Pose {
  struct M {
    V3 x, y, z;  // rows
    V3 operator*(V3 v) const { return {Dot(x, v), Dot(y, v), Dot(z, v)}; }
  };
  std::vector<M> turn;
  std::vector<V3> at;
};
Pose Step(const Rig& rig, int left, int right) {
  std::map<int, double> bend;
  const std::pair<std::pair<int, int>, int> legs[] = {
      {{rig.Find({"lthigh", "lupleg"}), rig.Find({"lcalf", "lleg"})}, left},
      {{rig.Find({"rthigh", "rupleg"}), rig.Find({"rcalf", "rleg"})}, right}};
  for (const auto& [bones, degrees] : legs) {
    if (bones.first < 0) Bad("the skeleton has no thigh");
    bend[bones.first] = degrees;
  }
  for (const auto& [bones, degrees] : legs)
    if (bones.second >= 0) bend[bones.second] = -std::max(8.0, std::abs(degrees) * .7);  // knees give, backwards
  Pose p;
  for (size_t i = 0; i < rig.up.size(); ++i) {
    const auto it = bend.find(int(i));
    const double a = (it == bend.end() ? 0.0 : -it->second) * (3.14159265358979323846 / 180), c = std::cos(a), s = std::sin(a);
    const Pose::M m{{1, 0, 0}, {0, c, -s}, {0, s, c}};
    const int u = rig.up[i];
    if (u < 0) {
      p.turn.push_back(m);
      p.at.push_back(rig.rest[i]);
      continue;
    }
    const Pose::M& o = p.turn[u];
    const auto row = [&](V3 r) { return m.x * r.x + m.y * r.y + m.z * r.z; };
    const V3 at = p.at[u] + o * (rig.rest[i] - rig.rest[u]);
    const Pose::M all{row(o.x), row(o.y), row(o.z)};
    p.turn.push_back(all);
    p.at.push_back(at);
  }
  return p;
}
void Move(const Rig& rig, const Level& l, const Skin& skin, const Pose& pose, std::vector<V3>& pos, std::vector<V3>* normal) {
  pos.assign(l.nv, {});
  if (normal) normal->assign(l.nv, {});
  for (uint32_t v = 0; v < l.nv; ++v) {
    const Weights& w = skin.w[v];
    const double sum = std::max(w[0] + w[1] + w[2] + w[3], 1e-6);
    V3 p, n;
    for (int k = 0; k < 4; ++k) {
      const size_t b = w[k] > 0 ? std::min<size_t>(size_t(skin.b[v][k]), rig.rest.size() - 1) : 0;
      p = p + (pose.turn[b] * (l.pos[v] - rig.rest[b]) + pose.at[b]) * (w[k] / sum);
      if (normal) n = n + pose.turn[b] * l.normal[v] * (w[k] / sum);
    }
    pos[v] = p;
    if (normal) (*normal)[v] = n * (1 / std::max(Len(n), 1e-9));
  }
}

// ---- rays ------------------------------------------------------------------------
struct Hit {
  double far = kInf;
  int tri = -1;
};
// For every ray the nearest triangle closer than far.
std::vector<Hit> FirstHit(const std::vector<V3>& o, const std::vector<V3>& d, const std::vector<std::array<V3, 3>>& tris,
                          double far) {
  std::vector<Hit> out(o.size());
  const auto each = [](V3 a, V3 b, auto f) { return V3{f(a.x, b.x), f(a.y, b.y), f(a.z, b.z)}; };
  const auto lo2 = [](double a, double b) { return std::min(a, b); };
  const auto hi2 = [](double a, double b) { return std::max(a, b); };
  std::vector<std::pair<V3, V3>> box;
  for (const auto& t : tris) box.push_back({each(each(t[0], t[1], lo2), t[2], lo2), each(each(t[0], t[1], hi2), t[2], hi2)});
  std::vector<int> close;
  for (size_t s = 0; s < o.size(); s += 64) {
    const size_t e = std::min(o.size(), s + 64);
    V3 lo = o[s], hi = o[s];
    for (size_t i = s; i < e; ++i) {
      lo = each(lo, o[i], lo2);
      hi = each(hi, o[i], hi2);
    }
    close.clear();
    for (size_t t = 0; t < tris.size(); ++t) {
      const auto& [a, b] = box[t];
      if (a.x < hi.x + far && a.y < hi.y + far && a.z < hi.z + far && b.x > lo.x - far && b.y > lo.y - far && b.z > lo.z - far)
        close.push_back(int(t));
    }
    for (size_t i = s; i < e; ++i)
      for (int t : close) {
        const V3 e1 = tris[t][1] - tris[t][0], e2 = tris[t][2] - tris[t][0], h = Cross(d[i], e2);
        const double det = Dot(e1, h);
        if (std::abs(det) <= 1e-12) continue;
        const double inv = 1 / det;
        const V3 q = o[i] - tris[t][0], k = Cross(q, e1);
        const double u = Dot(q, h) * inv, v = Dot(d[i], k) * inv, at = Dot(e2, k) * inv;
        if (u >= -1e-6 && v >= -1e-6 && u + v <= 1 + 1e-6 && at > 1e-5 && at < far && at < out[i].far) out[i] = {at, t};
      }
  }
  return out;
}

// ---- cloth over legs -------------------------------------------------------------
struct Covered {
  int skin = 0, tri = 0;  // a point of the leg and the triangle that lies over it
};
struct Out {  // for each covered point: in how many steps it comes out, and how far
  std::vector<int> times;
  std::vector<double> far;
  int Count() const { return int(std::count_if(times.begin(), times.end(), [](int t) { return t > 0; })); }
  double Most() const { return far.empty() ? 0 : *std::max_element(far.begin(), far.end()); }
  double Sum() const {
    double s = 0;
    for (double f : far) s += f;
    return s;
  }
};

struct Body {
  const Rig& rig;
  const Level& l;
  Skin skin;
  std::vector<char> driven;  // bones a cloth simulation of the game moves
  bool one_piece = false;
  std::vector<Tri> tris;
  std::vector<int> piece, place, layer;  // layer: per triangle, below 0 = leg or trousers
  std::vector<char> is_leg;              // per vertex
  std::vector<double> hang;              // per vertex: how much hangs on clothes bones nobody moves
  std::set<int> moved;                   // layers the game's own cloth simulation carries
  std::vector<int> judged;               // triangles of all other layers
  std::vector<Covered> covered;
  std::vector<Pose> steps;
  double hip = 0, knee = 0;

  Body(const Mesh& m, const Rig& r, const Level& level, const std::set<uint32_t>* look, const std::vector<char>& moves, bool one)
      : rig(r), l(level), skin{level.w, m.Bones(level)}, driven(moves), one_piece(one) {
    bool any = false;
    for (const auto& [id, draws] : l.groups)
      if (!look || look->count(id)) {
        l.Triangles(draws, tris);
        any = true;
      }
    if (!any) l.Triangles(l.draws, tris);
    place = Places(l.pos, 1e5);
    const std::vector<int> fine = Places(l.pos, 1e6);
    piece = Pieces(fine, tris);
    const std::vector<int> hips{rig.Find({"lthigh", "lupleg"}), rig.Find({"rthigh", "rupleg"})};
    const int knees[] = {rig.Find({"lcalf", "lleg"}), rig.Find({"rcalf", "rleg"})};
    if (hips[0] < 0 || hips[1] < 0) Bad("the skeleton has no thigh");
    hip = (rig.rest[hips[0]].y + rig.rest[hips[1]].y) / 2;
    knee = knees[0] >= 0 && knees[1] >= 0 ? (rig.rest[knees[0]].y + rig.rest[knees[1]].y) / 2 : hip - .45;
    for (const auto& s : kSteps) steps.push_back(Step(rig, s[0], s[1]));

    // Clothes may be sewn to the skin, so pieces aren't enough: a triangle whose corners all follow a
    // leg and no clothes bone is leg (or trousers); what is left falls into layers of its own.
    const size_t bones = rig.names.size();
    std::vector<char> loose(bones), legs(bones);
    for (size_t i = 0; i < bones; ++i) {
      loose[i] = i >= kShared && Plain(rig.names[i]).find("coat") != std::string::npos && !driven[i];
      legs[i] = rig.Under(int(i), hips);
    }
    for (uint32_t v = 0; v < l.nv; ++v) {
      hang.push_back(Share(skin.w[v], skin.b[v], loose));
      is_leg.push_back(Share(skin.w[v], skin.b[v], legs) > .5 && hang[v] < .02);
    }
    std::vector<Tri> rest;
    for (const Tri& t : tris)
      if (!(is_leg[t[0]] && is_leg[t[1]] && is_leg[t[2]])) rest.push_back(t);
    const std::vector<int> other = Pieces(fine, rest);
    for (const Tri& t : tris) layer.push_back(is_leg[t[0]] && is_leg[t[1]] && is_leg[t[2]] ? -2 - piece[t[0]] : other[t[0]]);
    for (const auto& [id, vertices] : Layers()) {
      int low = 0, carried = 0;
      for (int v : vertices)
        if (l.pos[v].y < hip - .05) {
          ++low;
          carried += Share(skin.w[v], skin.b[v], driven) > .1;
        }
      if (low && double(carried) / low > .3) moved.insert(id);
    }
    for (size_t t = 0; t < tris.size(); ++t)
      if (!moved.count(layer[t])) judged.push_back(int(t));
    FindCovered();
  }

  std::map<int, std::set<int>> Layers() const {
    std::map<int, std::set<int>> out;
    for (size_t t = 0; t < tris.size(); ++t)
      if (layer[t] >= 0) out[layer[t]].insert(tris[t].begin(), tris[t].end());
    return out;
  }
  // Corners that move with an arm: on some men the hands are one piece with the shirt.
  std::vector<char> Arms() const {
    std::vector<char> out(l.nv);
    if (one_piece) return out;
    std::vector<int> tops;
    for (size_t i = 0; i < rig.names.size(); ++i)
      if (const std::string n = Plain(rig.names[i]); n == "lclavicle" || n == "rclavicle") tops.push_back(int(i));
    std::vector<char> on;
    for (size_t i = 0; i < rig.names.size(); ++i) on.push_back(rig.Under(int(i), tops));
    for (uint32_t v = 0; v < l.nv; ++v) out[v] = Share(skin.w[v], skin.b[v], on) > .02;
    return out;
  }

  // For each point the nearest judged triangle outside it that faces the same way.
  std::vector<int> Over(const std::vector<V3>& pos, const std::vector<V3>& normal, const std::vector<int>& points, double far) const {
    std::vector<std::array<V3, 3>> shape;
    for (int t : judged) shape.push_back({pos[tris[t][0]], pos[tris[t][1]], pos[tris[t][2]]});
    std::vector<int> out(points.size(), -1), todo(points.size());
    std::vector<double> away(points.size());
    for (size_t i = 0; i < todo.size(); ++i) todo[i] = int(i);
    for (int round = 0; round < 4 && !todo.empty(); ++round) {  // look on behind what faces the other way or touches the point
      std::vector<V3> o, d;
      for (int i : todo) {
        d.push_back(normal[points[i]]);
        o.push_back(pos[points[i]] + d.back() * (.0015 + away[i]));
      }
      const std::vector<Hit> hits = FirstHit(o, d, shape, far);
      std::vector<int> again;
      for (size_t k = 0; k < todo.size(); ++k) {
        const int i = todo[k];
        if (hits[k].tri < 0 || away[i] + hits[k].far >= far) continue;
        const int t = judged[hits[k].tri], p = place[points[i]];
        const Tri& c = tris[t];
        away[i] += hits[k].far + .0015;
        if (Dot(normal[c[0]] + normal[c[1]] + normal[c[2]], d[k]) > 0 && place[c[0]] != p && place[c[1]] != p && place[c[2]] != p)
          out[i] = t;
        else
          again.push_back(i);
      }
      todo = again;
    }
    return out;
  }
  void FindCovered() {
    std::vector<int> points;
    for (uint32_t v = 0; v < l.nv; ++v)
      if (piece[v] >= 0 && is_leg[v] && l.pos[v].y > knee - .1 && l.pos[v].y < hip + .12) points.push_back(int(v));
    const std::vector<int> over = Over(l.pos, l.normal, points, .14);
    std::vector<char> under(l.nv);
    for (size_t i = 0; i < points.size(); ++i)
      if (over[i] >= 0) under[points[i]] = 1;
    for (size_t i = 0; i < points.size(); ++i)
      if (over[i] >= 0)
        if (const Tri& t = tris[over[i]]; !(under[t[0]] && under[t[1]] && under[t[2]]))  // skin over skin isn't cloth
          covered.push_back({points[i], over[i]});
  }
  // Takes the steps and counts where nothing covers a covered point any more and its cloth lies behind it.
  Out Poke(const Skin& with) const {
    Out out{std::vector<int>(covered.size()), std::vector<double>(covered.size())};
    if (covered.empty()) return out;
    std::vector<char> cloth(l.nv);
    std::vector<int> points, back;
    for (const Covered& c : covered)
      for (int v : tris[c.tri]) cloth[v] = 1;
    for (const Covered& c : covered) {
      cloth[c.skin] = 0;
      points.push_back(c.skin);
    }
    for (size_t t = 0; t < tris.size(); ++t)
      if (cloth[tris[t][0]] || cloth[tris[t][1]] || cloth[tris[t][2]]) back.push_back(int(t));
    for (const Pose& pose : steps) {
      std::vector<V3> pos, normal, o, d;
      Move(rig, l, with, pose, pos, &normal);
      const std::vector<int> over = Over(pos, normal, points, .2);
      std::vector<std::array<V3, 3>> shape;
      for (int t : back) shape.push_back({pos[tris[t][0]], pos[tris[t][1]], pos[tris[t][2]]});
      for (int p : points) {
        o.push_back(pos[p] - normal[p] * .001);
        d.push_back(normal[p] * -1);
      }
      const std::vector<Hit> in = FirstHit(o, d, shape, .15);
      for (size_t i = 0; i < points.size(); ++i)
        if (over[i] < 0 && in[i].far < .15) {
          ++out.times[i];
          out.far[i] = std::max(out.far[i], in[i].far);
        }
    }
    return out;
  }
};

constexpr double kTop = .08, kFull = .03;     // metres above / below the hip: from here the leg starts to count, from there it alone counts
constexpr double kSpread = .10;               // how far the skin around a point counts
constexpr double kClose = .04, kLoose = .10;  // cloth this near to covered skin moves like it at any height

// The corners of the hanging layers that legs came out of, or that hang on clothes bones nobody moves.
std::vector<int> Garment(const Body& B, const Out& out) {
  const Level& l = B.l;
  std::map<int, int> hits;
  for (size_t i = 0; i < B.covered.size(); ++i)
    if (out.times[i] > 0) ++hits[B.layer[B.covered[i].tri]];
  const auto low = [&](int v) { return l.pos[v].y < B.hip + kTop + .06; };
  std::vector<char> take(l.nv), skin(l.nv);
  bool any = false;
  for (const auto& [id, vertices] : B.Layers()) {
    if (B.moved.count(id)) continue;
    int loose = 0;
    bool deep = false;
    for (int v : vertices)
      if (low(v) && B.hang[v] > .02) {
        ++loose;
        deep |= l.pos[v].y < B.hip - .05;
      }
    if (hits[id] < 4 && !(loose >= 20 && deep)) continue;
    any = true;
    for (int v : vertices)
      if (!B.is_leg[v]) take[v] = 1;
  }
  if (!any) return {};
  for (const Covered& c : B.covered) skin[c.skin] = 1;
  for (const Covered& c : B.covered)
    for (int v : B.tris[c.tri]) take[v] = 1;  // parts of a dress that follow a thigh already lie over skin too
  std::set<int> stay;
  for (uint32_t v = 0; v < l.nv; ++v)
    if (skin[v]) stay.insert(B.place[v]);
  const std::vector<char> arms = B.Arms();
  std::vector<int> V;
  for (uint32_t v = 0; v < l.nv; ++v)
    if (take[v] && low(int(v)) && !skin[v] && !arms[v] && !stay.count(B.place[v])) V.push_back(int(v));
  return V;
}

// How much the worst edge of the cloth grows in one step (99th in a hundred).
double Stretch(const Body& B, const std::vector<char>& cloth, const Skin& skin, const Pose& pose) {
  std::vector<V3> pos;
  Move(B.rig, B.l, skin, pose, pos, nullptr);
  std::vector<double> grow;
  for (const Tri& t : B.tris) {
    if (!(cloth[t[0]] || cloth[t[1]] || cloth[t[2]])) continue;
    for (int k = 0; k < 3; ++k) {
      const int a = t[k], b = t[(k + 1) % 3];
      const double was = Len(B.l.pos[a] - B.l.pos[b]);
      if (was > .004) grow.push_back(Len(pos[a] - pos[b]) / was);
    }
  }
  if (grow.empty()) return 1;
  std::sort(grow.begin(), grow.end());
  const double at = .99 * double(grow.size() - 1);
  const size_t i = size_t(at);
  return i + 1 < grow.size() ? grow[i] + (grow[i + 1] - grow[i]) * (at - double(i)) : grow[i];
}

double Smooth(double t) {
  t = std::clamp(t, 0.0, 1.0);
  return t * t * (3 - 2 * t);
}

Skin Follow(const Body& B, const std::vector<int>& V) {
  const Level& l = B.l;
  const size_t bones = B.rig.names.size();
  std::vector<char> cloth(l.nv);
  for (int v : V) cloth[v] = 1;
  std::set<int> pieces;
  for (const Covered& c : B.covered) pieces.insert(B.piece[c.skin]);
  const std::vector<char> arms = B.Arms();
  std::vector<int> S;  // the skin the cloth may learn from
  std::vector<Row> full;
  for (uint32_t v = 0; v < l.nv; ++v)
    if (pieces.count(B.piece[v]) && !cloth[v] && !arms[v] && B.hang[v] < .02 && l.pos[v].y < B.hip + .2 && l.pos[v].y > B.knee - .15) {
      S.push_back(int(v));
      full.push_back(Spread(B.skin.w[v], B.skin.b[v], bones));
    }
  if (S.empty()) Bad("no skin under the cloth");

  // One row for each place, so that no seam can open.
  std::map<int, int> rows;
  std::vector<int> row(l.nv, -1);
  std::vector<Row> M;
  for (int v : V) {
    const auto [it, fresh] = rows.emplace(B.place[v], int(M.size()));
    row[v] = it->second;
    if (!fresh) continue;
    std::vector<double> d;
    double least = kInf, near = kInf, sum = 0;
    for (int s : S) {
      d.push_back(Len(l.pos[v] - l.pos[s]));
      least = std::min(least, d.back());
    }
    for (const Covered& c : B.covered) near = std::min(near, Len(l.pos[v] - l.pos[c.skin]));
    Row skin(bones), own = Spread(B.skin.w[v], B.skin.b[v], bones);
    for (size_t s = 0; s < S.size(); ++s) {
      const double x = (d[s] - least) / kSpread, k = std::exp(-(x * x) * 4);
      sum += k;
      for (size_t b = 0; b < bones; ++b) skin[b] += k * full[s][b];
    }
    const double t = std::max(Smooth((B.hip + kTop - l.pos[v].y) / (kTop + kFull)), Smooth((kLoose - near) / (kLoose - kClose)));
    for (size_t b = 0; b < bones; ++b) own[b] = own[b] * (1 - t) + skin[b] / sum * t;
    M.push_back(std::move(own));
  }

  // Where skin still comes out, the corners that lay over it move a bit more like it, as long as it gets better.
  const auto worst = [&](const Skin& s) {
    double most = 0;
    for (const Pose& p : B.steps) most = std::max(most, Stretch(B, cloth, s, p));
    return most;
  };
  const double limit = std::max(2.3, worst(B.skin));
  Skin best;
  std::pair<int, double> best_score;
  for (int round = 0; round < 16; ++round) {
    Skin now = B.skin;
    for (int v : V) Strongest(M[row[v]], now.w[v], now.b[v]);
    const Out out = B.Poke(now);
    const std::pair<int, double> score{out.Count(), out.Sum()};
    if (best.w.empty() || (score < best_score && worst(now) <= limit)) {
      best = now;
      best_score = score;
    }
    if (!score.first) break;
    std::map<int, std::pair<Row, int>> pull;
    for (size_t i = 0; i < B.covered.size(); ++i) {
      if (!out.times[i]) continue;
      const Row want = Spread(B.skin.w[B.covered[i].skin], B.skin.b[B.covered[i].skin], bones);
      for (int v : B.tris[B.covered[i].tri]) {
        if (row[v] < 0) continue;
        auto& [sum, count] = pull[row[v]];
        sum.resize(bones);
        for (size_t b = 0; b < bones; ++b) sum[b] += want[b];
        ++count;
      }
    }
    for (const auto& [r, p] : pull)
      for (size_t b = 0; b < bones; ++b) M[r][b] = M[r][b] * .6 + p.first[b] / p.second * .4;
  }
  return best;
}

// ---- the changes of one model ----------------------------------------------------
using Changes = std::map<size_t, std::array<uint8_t, 8>>;  // file offset -> weights and bones

void Put(Changes& out, const std::string& data, const Mesh& m, const Level& l, int v, const Weights& w, const Four& b) {
  const size_t at = l.vb + size_t(v) * l.stride + 12;
  std::array<uint8_t, 8> row;
  for (int k = 0; k < 4; ++k) {
    const int own = m.Own(w[k] > 0 ? b[k] : b[0]);
    if (own < 0) Bad("the model doesn't have the bone it needs");
    row[k] = uint8_t(std::lround(w[k] * 255));
    row[4 + k] = uint8_t(own);
  }
  if (std::memcmp(row.data(), data.data() + at, 8)) out.emplace(at, row);
}

// Hair on clothes bones that lie on the head but hang on another part of the body.
void Hair(Changes& out, const std::string& data, const Mesh& m, const Level& l, const Rig& rig, const std::vector<char>& driven) {
  int head = -1, pelvis = -1;
  for (int i = int(rig.names.size()) - 1; i >= 0; --i) {
    const std::string n = Lower(rig.names[i]);
    if (n == "head") head = i;
    if (n == "pelvis") pelvis = i;
  }
  if (head < 0 || pelvis < 0 || rig.rest[head].y - rig.rest[pelvis].y < .4) return;  // not made standing
  std::vector<char> wrong(rig.names.size());
  for (size_t i = kShared; i < wrong.size(); ++i) wrong[i] = !driven[i] && rig.rest[i].y > rig.rest[head].y && !rig.Under(int(i), {head});
  const std::vector<Four> bones = m.Bones(l);
  for (uint32_t v = 0; v < l.nv; ++v) {
    Weights w = l.w[v];
    Four b = bones[v];
    bool change = false;
    for (int k = 0; k < 4; ++k)
      if (size_t(b[k]) < wrong.size() && wrong[b[k]]) {
        change |= w[k] > 0;
        b[k] = head;
      }
    if (!change) continue;
    Strongest(Spread(w, b, rig.names.size()), w, b);
    Put(out, data, m, l, int(v), w, b);
  }
}

Changes Clothes(const std::string& data, const Rig& rig, const std::string& table, const std::set<std::string>& simulated,
                bool one_piece, std::string& notes) {
  const Mesh m = ReadMesh(data);
  Changes out;
  std::vector<char> driven;
  for (size_t i = 0; i < rig.names.size(); ++i) driven.push_back(i >= kShared && simulated.count(Plain(rig.names[i])));
  std::vector<std::set<uint32_t>> looks = Looks(table);
  for (auto& look : looks) look.insert(0);
  for (size_t k = 0; k < m.levels.size(); ++k) {
    const Level& l = m.levels[k];
    Hair(out, data, m, l, rig, driven);
    for (size_t i = 0; i < std::max<size_t>(looks.size(), 1); ++i) {
      const Body B(m, rig, l, looks.empty() ? nullptr : &looks[i], driven, one_piece);
      const Out before = B.Poke(B.skin);
      if (before.Count() < 6) continue;
      const std::vector<int> V = Garment(B, before);
      if (V.empty()) continue;
      const Skin skin = Follow(B, V);
      const Out after = B.Poke(skin);
      // Only when it is clearly better: a third of the places at most, none further out than before.
      const bool good = after.Count() * 3 <= before.Count() && (!after.Count() || after.Most() <= before.Most() + 1e-6);
      notes += "  level " + std::to_string(k) + ", look " + std::to_string(i) + ": " + std::to_string(before.Count()) + " of " +
               std::to_string(B.covered.size()) + " places come out, with the fix " + std::to_string(after.Count()) +
               (good ? "\n" : " (left alone)\n");
      if (!good) continue;
      for (int v : V) Put(out, data, m, l, v, skin.w[v], skin.b[v]);
    }
  }
  return out;
}

// The tie of the work shirts hangs on the necklace bones, which the game swings through the chest.
Changes Tie(const std::string& data, const Rig& rig) {
  const Mesh m = ReadMesh(data);
  Changes out;
  const int swing[] = {rig.Find({"bling"}), rig.Find({"bling1"})};
  std::vector<char> arm;
  for (const std::string& name : rig.names) {
    bool is = false;
    for (const char* part : {"arm", "hand", "fore", "finger", "thumb", "head"}) is |= Lower(name).find(part) != std::string::npos;
    arm.push_back(is);
  }
  for (const Level& l : m.levels) {
    const std::vector<Four> bones = m.Bones(l);
    size_t count = rig.names.size();
    for (const Four& b : bones)
      for (int x : b) count = std::max(count, size_t(x) + 1);
    std::vector<Row> rows;
    std::vector<double> tie;
    std::vector<char> shirt;
    for (uint32_t v = 0; v < l.nv; ++v) {
      rows.push_back(Spread(l.w[v], bones[v], count));
      const Row& r = rows.back();
      double clothes = 0, arms = 0, t = 0;
      for (size_t b = 0; b < count; ++b) {
        if (b >= kShared) clothes += r[b];
        if (b < arm.size() && arm[b]) arms += r[b];
      }
      for (int s : swing)
        if (s >= 0) t += r[s];
      tie.push_back(t);
      shirt.push_back(clothes == 0 && arms < .5 && l.pos[v].z > 0);
    }
    std::vector<Tri> all, tris;
    l.Triangles(l.draws, all);
    for (const Tri& t : all)
      if (shirt[t[0]] && shirt[t[1]] && shirt[t[2]]) tris.push_back(t);
    if (tris.empty()) continue;
    for (uint32_t v = 0; v < l.nv; ++v) {
      if (!(tie[v] > 0)) continue;
      // The nearest spot of the shirt, as shares of a triangle's corners: inside it, or on one of its edges.
      double least[4] = {kInf, kInf, kInf, kInf};
      const Tri* which[4] = {};
      std::array<double, 3> share[4];
      for (const Tri& t : tris) {
        const V3 p[] = {l.pos[t[0]], l.pos[t[1]], l.pos[t[2]]}, q = l.pos[v];
        const V3 e = p[1] - p[0], f = p[2] - p[0], g = q - p[0];
        const double d11 = Dot(e, e), d12 = Dot(e, f), d22 = Dot(f, f), det = std::max(d11 * d22 - d12 * d12, 1e-15);
        const double x = Dot(g, e), y = Dot(g, f), a = (d22 * x - d12 * y) / det, b = (d11 * y - d12 * x) / det;
        const auto look = [&](int n, std::array<double, 3> c) {
          const double far = Len(p[0] * c[0] + p[1] * c[1] + p[2] * c[2] - q);
          if (far < least[n]) {
            least[n] = far;
            which[n] = &t;
            share[n] = c;
          }
        };
        if (1 - a - b >= 0 && a >= 0 && b >= 0) look(0, {1 - a - b, a, b});
        for (int n = 0; n < 3; ++n) {
          const int j = n, k = (n + 1) % 3;
          const V3 side = p[k] - p[j];
          const double h = std::clamp(Dot(q - p[j], side) / std::max(Dot(side, side), 1e-15), 0.0, 1.0);
          std::array<double, 3> c{};
          c[j] = 1 - h;
          c[k] = h;
          look(n + 1, c);
        }
      }
      const int n = int(std::min_element(least, least + 4) - least);
      Row r = rows[v];
      for (int s : swing)
        if (s >= 0) r[s] = 0;
      for (int c = 0; c < 3; ++c)
        for (size_t b = 0; b < count; ++b) r[b] += tie[v] * share[n][c] * rows[(*which[n])[c]][b];
      Weights w;
      Four b;
      Strongest(r, w, b);
      Put(out, data, m, l, int(v), w, b);
    }
  }
  return out;
}

// ---- files -----------------------------------------------------------------------
void Add(std::string& s, uint32_t v, int bytes) {
  while (bytes--) s += char(v >> (8 * bytes));
}

std::string Read(const wml::Packfile& pack, const std::string& name) {
  std::string out;
  if (!pack.Read(name, out)) Bad(name + " isn't in the game's files");
  return out;
}

// The entry of character.xtbl that uses this model.
std::string Character(const std::string& table, const std::string& model) {
  const std::string end = "</Character>";
  for (size_t at = 0; (at = table.find("<Character>", at)) != std::string::npos;) {
    const size_t e = table.find(end, at);
    if (e == std::string::npos) break;
    std::string entry = table.substr(at, e + end.size() - at);
    if (Lower(entry).find(model + ".cmeshx") != std::string::npos) return entry;
    at = e + end.size();
  }
  Bad("no character uses it");
}
std::string RigName(const std::string& entry) {
  const std::string low = Lower(entry);
  const size_t e = low.find(".rigx");
  size_t a = e == std::string::npos ? 0 : e;
  while (a > 0 && (std::isalnum(uint8_t(low[a - 1])) || std::strchr("_.- ", low[a - 1]))) --a;
  if (e == std::string::npos || a == e) Bad("no skeleton named");
  return low.substr(a, e - a) + ".rig_xbox2";
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: clothesfix <game packfiles folder> <output clothes.bin>\n");
    return 1;
  }
  try {
    const fs::path packs = argv[1], target = argv[2];
    const auto load = [&](const char* name) {
      wml::Packfile p;
      std::string error;
      if (!p.Load(packs / name, &error)) Bad(std::string(name) + ": " + error);
      return p;
    };
    const wml::Packfile models = load("cmesh_stream.vpp_xbox2"), preload = load("preload.vpp_xbox2"),
                        misc2 = load("misc2.vpp_xbox2"), variants = load("variants.vpp_xbox2");
    const std::string characters = Read(misc2, "character.xtbl");
    const char* const sims_name = "anim_simulation.xtbl";
    const std::string simulations = misc2.Contains(sims_name) ? Read(misc2, sims_name) : Read(load("misc.vpp_xbox2"), sims_name);

    std::vector<std::pair<std::string, bool>> list;  // model, is it a shirt with a tie
    for (const char* name : kModels) list.emplace_back(name, false);
    for (const char* sleeves : {"ss", "ls"})
      for (const char* way : {"op", "cl", "tb", "se", "te", "th", "tl"})
        list.emplace_back(std::string("covrs_workshirt") + sleeves + "_" + way + "t", true);

    std::string body;
    uint32_t count = 0;
    for (const auto& [name, tie] : list) {
      const std::string file = name + ".cmesh_xbox2";
      try {
        const std::string data = Read(models, file);
        std::string notes;
        Changes rows;
        if (tie) {
          rows = Tie(data, ReadRig(Read(preload, "pc.rig_xbox2")));
        } else {
          const std::string entry = Character(characters, name), table = name + ".xtbl";
          rows = Clothes(data, ReadRig(Read(preload, RigName(entry))), variants.Contains(table) ? Read(variants, table) : "",
                         Moved(simulations, entry), name == kOnePiece, notes);
        }
        std::printf("%s: %d vertices change\n%s", name.c_str(), int(rows.size()), notes.c_str());
        if (rows.empty()) continue;
        uint32_t sum = 0;
        std::string changes;
        for (const auto& [at, row] : rows) {
          const Bytes f{data};
          sum = (sum * 31 + f.U32(at)) * 31 + f.U32(at + 4);
          Add(changes, uint32_t(at), 4);
          changes.append(reinterpret_cast<const char*>(row.data()), row.size());
        }
        Add(body, uint32_t(file.size()), 2);
        body += file;
        Add(body, uint32_t(data.size()), 4);
        Add(body, uint32_t(rows.size()), 4);
        Add(body, sum, 4);
        body += changes;
        ++count;
      } catch (const std::exception& e) {
        std::printf("%s: left alone, %s\n", name.c_str(), e.what());
      }
    }
    if (!count) Bad("none of the models could be fixed");
    std::string all = "CLTH";
    Add(all, count, 4);
    all += body;
    fs::create_directories(target.parent_path());
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(all.data(), std::streamsize(all.size()));
    out.close();
    if (!out) Bad("cannot write " + target.string());
    std::printf("%d models, %d bytes\n", int(count), int(all.size()));
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "clothesfix: %s\n", e.what());
    return 1;
  }
}
