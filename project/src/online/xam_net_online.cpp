// Saints Reborn online layer: the XNet exports System Link and Xbox Live need
// (addresses, keys, QoS). The SDK keeps the sockets themselves; this layer
// reaches them through rex::xam::INetHooks (lan.cpp).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <rex/kernel/heap.h>
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/types/status.h>
#include <rex/ppc/hook.h>

#include "online_internal.h"

namespace sr::online {

using namespace rex::kernel;

namespace {

// Network calls logged at info level (first few of each), to follow what the
// game's system link / multiplayer code does.
bool NetLogOnce(const char* what, int limit = 12) {
  static std::mutex m;
  static std::unordered_map<std::string, int> counts;
  std::lock_guard<std::mutex> lock(m);
  return counts[what]++ < limit;
}

void SetEvent(uint32_t handle) {
  if (!handle) return;
  if (auto event = REX_RUNTIME()->GetObjectTable().Get<IGuestEvent>(handle)) event->Set();
}

uint16_t g_system_link_port = 0;

// XNADDR (36 bytes): ina, inaOnline (network order), wPortOnline, abEnet[6],
// abOnline[20]. The MAC is made from the address so every player's differs.
void FillXnAddr(uint8_t* a, uint32_t ip) {
  std::memset(a, 0, 36);
  Store32(a + 0, ip);
  // The same XNADDR that player's XNetGetTitleXnAddr reports (inaOnline too):
  // the match setup finds players by comparing all 36 bytes (sub_82380628
  // marks a connected player ready only on a match; else the host waited for
  // its 10 s timeout before every match).
  if (SignedInToLive()) Store32(a + 4, ip);
  const uint8_t mac[6] = {0x00, 0x22, uint8_t(ip >> 24), uint8_t(ip >> 16), uint8_t(ip >> 8), uint8_t(ip)};
  std::memcpy(a + 10, mac, 6);
}

// The session key (XNKID) of the current system-link session. A real console
// returns the key of the secure association with that address from
// XNetInAddrToXnAddr; the host's join handler (sub_8235B3C0) compares it with
// its session key and refuses the join ("session in progress") when it
// differs. One session at a time here.
std::mutex g_kid_mutex;
uint8_t g_kid[8] = {};
bool g_have_kid = false;

void RememberKid(const uint8_t* kid, const char* why) {
  if (!kid) return;
  std::lock_guard<std::mutex> lock(g_kid_mutex);
  std::memcpy(g_kid, kid, 8);
  g_have_kid = true;
  ONLINE_INFO("NET key {}: {:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}", why, g_kid[0], g_kid[1], g_kid[2],
              g_kid[3], g_kid[4], g_kid[5], g_kid[6], g_kid[7]);
}

u32 XNetRandom(u32 caller, u32 buffer_ptr, u32 length) {
  // Real random bytes: games use these as their own id in system link
  // messages (a constant 0xBB.. made every game take the others' messages
  // for its own and ignore them).
  static std::mutex m;
  static std::mt19937_64 rng{std::random_device{}() ^ uint64_t(GetTickCount64()) ^
                             (uint64_t(GetCurrentProcessId()) << 32)};
  if (!buffer_ptr || !length) return 0;
  std::lock_guard<std::mutex> lock(m);
  uint8_t* out = Guest(buffer_ptr);
  for (uint32_t i = 0; i < length; ++i) out[i] = uint8_t(rng() >> 56);
  if (NetLogOnce("XNetRandom", 4)) ONLINE_INFO("NET XNetRandom {} bytes", length);
  return 0;
}

struct XnAddrStatus {
  static constexpr uint32_t kEthernet = 0x00000002;
  static constexpr uint32_t kStatic = 0x00000004;
  static constexpr uint32_t kOnline = 0x00000080;
};

u32 XNetGetTitleXnAddr(u32 caller, u32 addr_ptr) {
  // This PC's LAN address (lan.cpp LanAddress) as the console's.
  const uint32_t ip = LanAddress();
  if (addr_ptr) FillXnAddr(Guest(addr_ptr), ip);
  if (NetLogOnce("XNetGetTitleXnAddr", 3))
    ONLINE_INFO("NET XNetGetTitleXnAddr -> {}.{}.{}.{}", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
  uint32_t status = XnAddrStatus::kStatic | XnAddrStatus::kEthernet;
  if (SignedInToLive()) status |= XnAddrStatus::kOnline;
  return status;
}

// XNADDR <-> IN_ADDR: on a LAN (system link) the IN_ADDR is simply the
// XNADDR's IP address (no secure-association translation here).
u32 XNetXnAddrToInAddr(u32 caller, u32 xn_addr, u32 xid, u32 in_addr) {
  if (!xn_addr || !in_addr) return 1;
  std::memcpy(Guest(in_addr), Guest(xn_addr), 4);  // both network order in guest memory
  if (NetLogOnce("XNetXnAddrToInAddr")) ONLINE_INFO("NET XNetXnAddrToInAddr {:08X}", Read32(xn_addr));
  return 0;
}

u32 XNetInAddrToXnAddr(u32 caller, u32 in_addr, u32 xn_addr, u32 xid) {
  if (!xn_addr) return 1;
  const uint32_t ip = in_addr;  // register value = the address as the guest reads it
  FillXnAddr(Guest(xn_addr), ip);
  const char* kid_from = "none";
  if (xid) {
    // The only caller that uses the key is the host's join handler
    // (sub_8235B3C0): it compares it with the key of the session it hosts now,
    // [[0x8370EC98] + 5]. "The last key created" was wrong as soon as the game
    // had more than one session (party lobby + match): after a match, or when
    // the same lobby re-invited a player, the joiner was refused and saw
    // "host disconnected". Give that session's key; else the last one.
    uint8_t cur[8] = {};
    bool have_cur = false;
    const uint32_t session = Read32(0x8370EC98u);
    if (session >= 0x80000000u && session < 0xA0000000u) {
      std::memcpy(cur, Guest(session + 5), 8);
      for (int i = 0; i < 8; ++i) have_cur |= cur[i] != 0;
    }
    if (have_cur) {
      std::memcpy(Guest(xid), cur, 8);
      kid_from = "current session";
    } else {
      std::lock_guard<std::mutex> lock(g_kid_mutex);
      if (g_have_kid) {
        std::memcpy(Guest(xid), g_kid, 8);
        kid_from = "last created";
      }
    }
  }
  if (NetLogOnce("XNetInAddrToXnAddr", 40)) ONLINE_INFO("NET XNetInAddrToXnAddr {:08X} (key {})", ip, kid_from);
  return 0;
}

// Reserves a port for use by system link.
u32 XNetSetSystemLinkPort(u32 caller, u32 port) {
  g_system_link_port = uint16_t(port);
  if (NetLogOnce("XNetSetSystemLinkPort", 3)) ONLINE_INFO("NET XNetSetSystemLinkPort {}", port);
  return 0;
}

u32 XNetGetSystemLinkPort(u32 caller, u32 port_ptr) {
  if (port_ptr) Write32(port_ptr, g_system_link_port);
  return 0;
}

// Keys (secure associations): nothing is encrypted here; keys are random.
u32 XNetCreateKey(u32 caller, u32 xnkid, u32 xnkey) {
  static uint64_t counter = 0x5A1D0000u;
  const uint64_t v = (uint64_t(LanAddress()) << 24) ^ (++counter) ^ GetTickCount64();
  uint8_t* kid = xnkid ? Guest(xnkid) : nullptr;
  if (kid) {
    for (int i = 0; i < 8; ++i) kid[i] = uint8_t(v >> (56 - i * 8));
    kid[0] &= 0x0F;  // system link kind
  }
  if (xnkey) {
    uint8_t* key = Guest(xnkey);
    for (int i = 0; i < 16; ++i) key[i] = uint8_t((v * 2654435761u) >> (i * 3));
  }
  if (NetLogOnce("XNetCreateKey")) ONLINE_INFO("NET XNetCreateKey");
  eoslan::Activate("System Link game created");
  RememberKid(kid, "created");
  return 0;
}

u32 XNetRegisterKey(u32 caller, u32 xnkid, u32 xnkey) {
  if (NetLogOnce("XNetRegisterKey")) ONLINE_INFO("NET XNetRegisterKey");
  eoslan::Activate("System Link key registered");
  RememberKid(xnkid ? Guest(xnkid) : nullptr, "registered");
  return 0;
}

u32 XNetUnregisterKey(u32 caller, u32 xnkid) {
  if (NetLogOnce("XNetUnregisterKey")) ONLINE_INFO("NET XNetUnregisterKey");
  return 0;
}

u32 XNetUnregisterInAddr(u32 caller, u32 in_addr) { return 0; }

u32 XNetGetConnectStatus(u32 caller, u32 in_addr) {
  return 2;  // XNET_CONNECT_STATUS_CONNECTED
}

u32 XNetConnect(u32 caller, u32 in_addr) { return 0; }

u32 XNetGetEthernetLinkStatus(u32 caller) {
  // Cable connected, 100 Mbps, full duplex (0 = "no ethernet": system link refused).
  return 0x01 | 0x02 | 0x08;
}

// ------------------------------------------------------------------- QoS --

struct QosAsyncLookup {
  std::atomic<bool> released{false};
};

struct QosAsyncLookups {
  std::mutex mutex;
  std::unordered_map<uint32_t, std::shared_ptr<QosAsyncLookup>> by_address;
};

// QoS workers are detached, so their coordination state must outlive C++ static
// teardown. The small registry is intentionally process-lifetime storage.
QosAsyncLookups& GetQosAsyncLookups() {
  static auto* lookups = new QosAsyncLookups();
  return *lookups;
}

u32 XNetQosRelease(u32 caller, u32 qos) {
  if (!qos) return X_STATUS_INVALID_PARAMETER;
  auto& lookups = GetQosAsyncLookups();
  {
    std::lock_guard<std::mutex> lock(lookups.mutex);
    auto it = lookups.by_address.find(qos);
    if (it != lookups.by_address.end()) {
      // The worker may currently be between its cancellation check and a guest
      // write. Keep the allocation alive; the worker owns the eventual free.
      it->second->released.store(true, std::memory_order_release);
      ONLINE_INFO("NET XNetQosRelease deferred pending lookup at {:08X}", qos);
      return 0;
    }
  }
  REX_RUNTIME()->GetGuestHeap().SystemHeapFree(qos);
  return 0;
}

u32 XNetQosListen(u32 caller, u32 id, u32 data, u32 data_size, u32 r7, u32 flags) {
  if (NetLogOnce("XNetQosListen", 20))
    ONLINE_INFO("NET XNetQosListen size {} r7 {} flags {:X}", data_size, r7, flags);
  // XNET_QOS_LISTEN_SET_DATA: the joiner's XNetQosLookup must get this back
  // (Saints Row abandons the join without it, "host disconnected").
  if ((flags & 0x4) && id && data && data_size) {
    eoslan::SetQosData(Guest(id), Guest(data), std::min<uint32_t>(data_size, 100));
  } else if ((flags & 0x10) && id) {
    // XNET_QOS_LISTEN_RELEASE: that session is gone.
    eoslan::SetQosData(Guest(id), nullptr, 0);
  }
  return 0;  // accepted (probes are answered by XNetQosLookup on the other side)
}

// XNetQosLookup(cxna, apxna, apxnkid, apxnkey, cina, aina, adwServiceId,
// cProbes, dwBitsPerSec, dwFlags, hEvent, ppxnqos) - game wrapper
// sub_8265AC68, used before joining a Live session (search result or invite).
// Players reach each other over the Epic virtual LAN, so every target is
// reported contacted with a good connection; the real join follows.
// XNQOS: count, count pending, then XNQOSINFO (24 bytes) per target: flags,
// reserved, probes sent / received, data length, data*, RTT min / median,
// up / down bits per second.
u32 XNetQosLookup(u32 caller, u32 cxna, u32 apxna, u32 apxnkid, u32 apxnkey, u32 cina, u32 aina, u32 service_ids,
                  u32 probes, u32 bits_per_sec, u32 flags, u32 event_handle, u32 ppqos) {
  const uint32_t count = std::min<uint32_t>(cxna + cina, 64);
  static constexpr uint32_t kDataRoom = 128;  // per target: the host's QoS data (XNetQosListen)
  const uint32_t size = 8 + (24 + kDataRoom) * std::max<uint32_t>(count, 1);
  const uint32_t qos_guest = REX_RUNTIME()->GetGuestHeap().SystemHeapAlloc(size);
  if (!qos_guest) return X_ERROR_FUNCTION_FAILED;
  std::memset(Guest(qos_guest), 0, size);
  Write32(qos_guest + 0, count);
  Write32(qos_guest + 4, 0);
  const uint16_t n_probes = uint16_t(std::clamp<uint32_t>(probes, 1, 64));
  // Session ids of the address targets (apxnkid[i] -> XNKID), for the data.
  std::vector<std::array<uint8_t, 8>> kids(count);
  std::vector<bool> has_kid(count, false);
  for (uint32_t i = 0; i < count && i < cxna; ++i) {
    if (!apxnkid) break;
    const uint32_t kid_ptr = Read32(apxnkid + i * 4);
    if (!kid_ptr) continue;
    std::memcpy(kids[i].data(), Guest(kid_ptr), 8);
    has_kid[i] = true;
  }
  // Fills one target; false = no data yet.
  auto fill = [qos_guest, count, n_probes, kids, has_kid](uint32_t i, bool last_chance) {
    uint8_t* info = Guest(qos_guest + 8 + i * 24);
    std::vector<uint8_t> data;
    const bool got = has_kid[i] && eoslan::QosData(kids[i].data(), data);
    if (!got && !last_chance && has_kid[i]) return false;
    // The host's data never arrived: make it up from its advert. Byte 0 bit 0
    // is what the joiner goes by (sub_8236CBD0): 1 = join a public slot, 0 =
    // a private (invite) slot. Always 0 before 2026-10-17, so a join to a
    // public lobby whose data was late asked the host for a private slot,
    // the host refused, and the player got "Host Disconnected" until a
    // later try (by then the data was there).
    int pub = -1;
    if (!got) {
      pub = has_kid[i] ? LiveSessionPublic(kids[i].data()) : -1;
      data.assign(1, pub == 1 ? 1 : 0);
    }
    const uint32_t n = std::min<uint32_t>(uint32_t(data.size()), kDataRoom);
    const uint32_t data_guest = qos_guest + 8 + 24 * std::max<uint32_t>(count, 1) + i * kDataRoom;
    std::memcpy(Guest(data_guest), data.data(), n);
    info[0] = 0x01 | 0x02 | 0x08;  // COMPLETE | TARGET_CONTACTED | DATA_RECEIVED
    Store16(info + 2, n_probes);
    Store16(info + 4, n_probes);
    Store16(info + 6, uint16_t(n));
    Store32(info + 8, data_guest);
    Store16(info + 12, 30);
    Store16(info + 14, 40);
    Store32(info + 16, 4000000);
    Store32(info + 20, 4000000);
    ONLINE_INFO("NET XNetQosLookup target {}: {} byte(s) of QoS data{}", i, n,
                got ? " from the host"
                    : pub == 1 ? " (host's data not found: public lobby by its advert)"
                    : pub == 0 ? " (host's data not found: Private Party by its advert)"
                               : " (host's data not found, no advert: default)");
    return true;
  };
  uint32_t pending = 0;
  std::vector<bool> done(count, false);
  for (uint32_t i = 0; i < count; ++i) {
    done[i] = fill(i, false);
    if (!done[i]) ++pending;
  }
  Write32(qos_guest + 4, pending);
  if (ppqos) Write32(ppqos, qos_guest);
  if (pending) {
    auto async = std::make_shared<QosAsyncLookup>();
    {
      auto& lookups = GetQosAsyncLookups();
      std::lock_guard<std::mutex> lock(lookups.mutex);
      lookups.by_address[qos_guest] = async;
    }
    // The host's data can still be on its way over Epic (member attributes):
    // answer the rest within 4 s, like a probe that takes a moment.
    std::thread([qos_guest, count, done, fill, event_handle, async]() mutable {
      for (int tick = 0; tick <= 40; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (async->released.load(std::memory_order_acquire)) break;
        uint32_t left = 0;
        for (uint32_t i = 0; i < count; ++i) {
          if (!done[i]) done[i] = fill(i, tick == 40);
          if (!done[i]) ++left;
        }
        Write32(qos_guest + 4, left);
        if (!left) break;
      }
      if (!async->released.load(std::memory_order_acquire)) SetEvent(event_handle);
      bool free_released = false;
      {
        auto& lookups = GetQosAsyncLookups();
        std::lock_guard<std::mutex> lock(lookups.mutex);
        auto it = lookups.by_address.find(qos_guest);
        if (it != lookups.by_address.end() && it->second == async) {
          free_released = async->released.load(std::memory_order_acquire);
          lookups.by_address.erase(it);
        }
      }
      if (free_released) {
        REX_RUNTIME()->GetGuestHeap().SystemHeapFree(qos_guest);
        ONLINE_INFO("NET XNetQosLookup cancelled and freed {:08X}", qos_guest);
      }
    }).detach();
  } else {
    SetEvent(event_handle);
  }
  if (NetLogOnce("XNetQosLookup", 20))
    ONLINE_INFO("NET XNetQosLookup {} address(es) + {} IP(s), {} probes, flags {:X}: all reported contacted", cxna,
                cina, probes, flags);
  return 0;  // (targets without the host's data yet are answered by the thread above)
}

}  // namespace

// Xbox Live session (XSessionCreate as host, xgi_live.cpp): the console
// fills XSESSION_INFO {XNKID id, XNADDR host, XNKEY key} (60 bytes, big
// endian). Id marked "online peer" (0x80 in the first byte); the address is
// this PC's System Link / EOS LAN address, so joining uses the same transport.
void LiveFillSessionInfo(uint8_t* info) {
  static uint64_t counter = 0x11FE0000u;
  const uint32_t ip = LanAddress();
  const uint64_t v = (uint64_t(ip) << 24) ^ (++counter) ^ GetTickCount64();
  for (int i = 0; i < 8; ++i) info[i] = uint8_t(v >> (56 - i * 8));
  info[0] = uint8_t((info[0] & 0x0F) | 0x80);
  // inaOnline exactly as XNetGetTitleXnAddr reports it: after a match the
  // game compares its own XNADDR with the party session's host address (all
  // 36 bytes, sub_8237FD48) to decide whether it hosts the lobby again.
  FillXnAddr(info + 8, ip);
  for (int i = 0; i < 16; ++i) info[44 + i] = uint8_t((v * 2654435761u) >> (i * 3));
  eoslan::Activate("Xbox Live session created");
  RememberKid(info, "live session");
}

}  // namespace sr::online

REX_EXPORT(__imp__NetDll_XNetRandom, sr::online::XNetRandom)
REX_EXPORT(__imp__NetDll_XNetGetTitleXnAddr, sr::online::XNetGetTitleXnAddr)
REX_EXPORT(__imp__NetDll_XNetXnAddrToInAddr, sr::online::XNetXnAddrToInAddr)
REX_EXPORT(__imp__NetDll_XNetInAddrToXnAddr, sr::online::XNetInAddrToXnAddr)
REX_EXPORT(__imp__NetDll_XNetSetSystemLinkPort, sr::online::XNetSetSystemLinkPort)
REX_EXPORT(__imp__NetDll_XNetGetSystemLinkPort, sr::online::XNetGetSystemLinkPort)
REX_EXPORT(__imp__NetDll_XNetCreateKey, sr::online::XNetCreateKey)
REX_EXPORT(__imp__NetDll_XNetRegisterKey, sr::online::XNetRegisterKey)
REX_EXPORT(__imp__NetDll_XNetUnregisterKey, sr::online::XNetUnregisterKey)
REX_EXPORT(__imp__NetDll_XNetUnregisterInAddr, sr::online::XNetUnregisterInAddr)
REX_EXPORT(__imp__NetDll_XNetGetConnectStatus, sr::online::XNetGetConnectStatus)
REX_EXPORT(__imp__NetDll_XNetConnect, sr::online::XNetConnect)
REX_EXPORT(__imp__NetDll_XNetGetEthernetLinkStatus, sr::online::XNetGetEthernetLinkStatus)
REX_EXPORT(__imp__NetDll_XNetQosRelease, sr::online::XNetQosRelease)
REX_EXPORT(__imp__NetDll_XNetQosListen, sr::online::XNetQosListen)
REX_EXPORT(__imp__NetDll_XNetQosLookup, sr::online::XNetQosLookup)
