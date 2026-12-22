// Saints Reborn online layer: System Link addresses and the hooks on the
// title's sockets (rex::xam::INetHooks, SDK patch 30-online). On v0.10 this
// was part of the SDK's xsocket.cpp.
//
// - The address this game presents (XNADDR): the EOS virtual LAN address when
//   Epic is available (eos_lan.cpp; lan_mode.txt = "lan" turns it off), else
//   lan_ip.txt next to the exe, else a Radmin VPN 26.x / Hamachi 25.x address,
//   else the first private one.
// - Datagrams for a 10.77.x.y player (or a broadcast) go over EOS P2P; a
//   broadcast still goes out on the real LAN too, also to every adapter's own
//   subnet broadcast (Windows sends 255.255.255.255 out of one adapter only;
//   VPN LANs such as Radmin need their directed broadcast).
// - Packets from EOS arrive over loopback from the EOS helper socket with a
//   12-byte header ("SRLI", source virtual IP, source port), which is
//   stripped here, and that player is reported as the sender.
// - System link uses ports 1000 and 1001. Below 1024 a port is privileged on
//   Linux and macOS (also under Proton/Wine, where bind() goes to the host),
//   so every title port 1..1023 lives on the host at +31000 (1000 -> 32000).
//   Every copy of the game does the same, so peers find each other on any OS;
//   the title only ever sees its own port numbers.

#include <cstdio>
#include <span>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>

#include <rex/xam/net_hooks.h>

#include "online_internal.h"

namespace sr::online {

std::vector<uint32_t> LocalIPv4s() {
  std::vector<uint32_t> out;
  char name[256] = {};
  if (gethostname(name, sizeof(name)) != 0) return out;
  addrinfo hints{};
  hints.ai_family = AF_INET;
  addrinfo* res = nullptr;
  if (getaddrinfo(name, nullptr, &hints, &res) != 0) return out;
  for (addrinfo* a = res; a; a = a->ai_next) {
    const uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr.s_addr);
    if ((ip >> 24) == 127 || (ip >> 16) == 0xA9FE) continue;  // loopback, link-local
    bool dup = false;
    for (uint32_t o : out) dup |= o == ip;
    if (!dup) out.push_back(ip);
  }
  freeaddrinfo(res);
  return out;
}

uint32_t LanAddress() {
  static uint32_t chosen = [] {
    if (eoslan::Start() && eoslan::VirtualIp()) return eoslan::VirtualIp();
    if (FILE* f = std::fopen("lan_ip.txt", "rb")) {
      char text[64] = {};
      const size_t n = std::fread(text, 1, sizeof(text) - 1, f);
      std::fclose(f);
      text[n] = 0;
      in_addr a{};
      if (inet_pton(AF_INET, text, &a) == 1) return uint32_t(ntohl(a.s_addr));
    }
    const auto ips = LocalIPv4s();
    for (uint32_t ip : ips) if ((ip >> 24) == 26) return ip;  // Radmin VPN
    for (uint32_t ip : ips) if ((ip >> 24) == 25) return ip;  // Hamachi
    for (uint32_t ip : ips)
      if ((ip >> 24) == 10 || (ip >> 16) == 0xC0A8 || (ip >> 20) == 0xAC1) return ip;  // private LANs
    return ips.empty() ? 0x7F000001u : ips.front();
  }();
  return chosen;
}

std::vector<uint32_t> LanBroadcasts() {
  static const std::vector<uint32_t> list = [] {
    std::vector<uint32_t> out;
    for (uint32_t ip : LocalIPv4s()) {
      uint32_t b;
      if ((ip >> 24) == 26 || (ip >> 24) == 25 || (ip >> 24) == 10) b = ip | 0x00FFFFFFu;
      else if ((ip >> 20) == 0xAC1) b = ip | 0x0000FFFFu;
      else b = ip | 0x000000FFu;
      bool dup = false;
      for (uint32_t o : out) dup |= o == b;
      if (!dup) out.push_back(b);
    }
    return out;
  }();
  return list;
}

constexpr uint16_t kHostPortOffset = 31000;

uint16_t HostPort(uint16_t title_port) {
  return title_port && title_port < 1024 ? uint16_t(title_port + kHostPortOffset) : title_port;
}

uint16_t TitlePort(uint16_t host_port) {
  return host_port > kHostPortOffset && host_port < kHostPortOffset + 1024 ? uint16_t(host_port - kHostPortOffset)
                                                                           : host_port;
}

namespace {

constexpr uint32_t kInjectedHeader = 12;  // "SRLI", source virtual IP, source port, 2 spare

class SystemLinkHooks final : public rex::xam::INetHooks {
 public:
  // UDP sockets may always broadcast (system link discovery), as on the console.
  bool BroadcastByDefault() override { return true; }

  u16 HostPort(u16 title_port) override { return sr::online::HostPort(title_port); }

  u16 TitlePort(u16 host_port) override { return sr::online::TitlePort(host_port); }

  // A bind to the EOS virtual address (not a real adapter) binds to any address.
  u32 BindAddress(u32 address) override {
    return eoslan::Enabled() && eoslan::IsVirtual(address) && address != 0xFFFFFFFFu ? 0u : address;
  }

  bool SendDatagram(u32 to_address, u16 to_port, u16 from_port, std::span<const u8> data) override {
    if (!eoslan::Enabled() || !eoslan::IsVirtual(to_address)) return false;
    eoslan::Send(to_address, to_port, from_port, data.data(), data.size());
    return to_address != 0xFFFFFFFFu;  // a broadcast still goes out on the real LAN
  }

  std::vector<u32> BroadcastAddresses() override { return LanBroadcasts(); }

  u32 ReceiveHeaderRoom() override { return kInjectedHeader; }

  u32 Receive(std::span<const u8> data, u32& from_address, u16& from_port) override {
    if (data.size() < kInjectedHeader || from_address != 0x7F000001u || !eoslan::Enabled() ||
        from_port != sr::online::TitlePort(eoslan::HelperPort()) || std::memcmp(data.data(), "SRLI", 4) != 0) {
      return 0;
    }
    std::memcpy(&from_address, data.data() + 4, 4);
    std::memcpy(&from_port, data.data() + 8, 2);
    return kInjectedHeader;
  }

  // The game's system link thread waits on its game socket only and then
  // reads all its sockets, broadcasts included.
  bool WakeSelectOnAnyDatagram() override { return true; }
};

}  // namespace

void InstallNetHooks() {
  static SystemLinkHooks hooks;
  rex::xam::SetNetHooks(&hooks);
}

}  // namespace sr::online
