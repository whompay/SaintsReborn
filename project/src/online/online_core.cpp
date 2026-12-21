// Saints Reborn online layer: settings, the values shared with the UI, and
// what the replaced XAM exports need from the SDK (its own export bodies,
// overlapped completion, enumerator handles).

#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <rex/kernel/object/notification_broadcaster.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/thread_registry.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/types/status.h>
#include <rex/logging/logger.h>
#include <rex/module.h>
#include <rex/ppc/hook.h>
#include <rex/settings_registry.h>

#include "online_internal.h"

REXLOG_TABLE(kOnlineLog, online)

namespace sr::online {

using namespace rex::kernel;

// Kept for the whole run: the settings registry may outlive static objects.
OnlineSettings& Settings() {
  static auto* settings = new OnlineSettings();
  return *settings;
}

rex::Result<void> Configure(rex::SettingsRegistry& settings) {
  REX_TRY_VOID(REX_LOGGER().AddCategories(rex::log::kOnlineLog));
  REX_TRY_VOID(settings.Register(Settings()));
  InstallNetHooks();
  return rex::Ok();
}

bool SignedInToLive() { return Settings().signed_in_to_live.Get(); }

std::string PlayerNameSetting() { return Settings().player_name.Get(); }

// The name other players, Epic and the stats server see: the player's own
// (CO-OP tab > Player Name, player_name.txt; reserved names only with the
// owner key, online_identity.cpp), else "Player-" and four hex digits of this
// install's multiplayer XUID. Never the Windows account name, which is often a
// real name.
std::string PlayerName() {
  std::string safe = SafeName(PlayerNameSetting());
  if (!safe.empty()) return safe;
  char fallback[16];
  std::snprintf(fallback, sizeof(fallback), "Player-%04X", unsigned(OnlineXuid() & 0xFFFF));
  return fallback;
}

namespace {
std::mutex g_values_mutex;
std::map<std::string, std::string, std::less<>> g_values;
}  // namespace

std::string GetValue(std::string_view name) {
  std::lock_guard<std::mutex> lock(g_values_mutex);
  auto it = g_values.find(name);
  return it == g_values.end() ? std::string() : it->second;
}

void SetValue(std::string_view name, std::string value) {
  std::lock_guard<std::mutex> lock(g_values_mutex);
  g_values[std::string(name)] = std::move(value);
}

std::string TakeValue(std::string_view name, std::string_view cleared) {
  std::lock_guard<std::mutex> lock(g_values_mutex);
  auto it = g_values.find(name);
  if (it == g_values.end()) return std::string();
  std::string value = std::move(it->second);
  it->second = std::string(cleared);
  return value;
}

void BroadcastNotification(uint32_t id, uint32_t data) {
  if (auto* runtime = REX_RUNTIME()) runtime->GetNotificationBroadcaster().BroadcastNotification(XNotificationID(id), data);
}

ExportFn SdkExport(const char* name) {
  for (const wchar_t* module : {L"rexkernel.dll", L"rexkerneld.dll"}) {
    if (HMODULE m = GetModuleHandleW(module)) {
      if (auto fn = reinterpret_cast<ExportFn>(GetProcAddress(m, name))) return fn;
    }
  }
  ONLINE_ERROR("Online: the SDK export {} was not found in rexkernel", name);
  return nullptr;
}

uint64_t CallSdkExport(ExportFn fn, std::initializer_list<uint64_t> args) {
  ThreadState* state = ThreadState::Get();
  if (!fn || !state || !state->GetContext()) return uint64_t(X_ERROR_FUNCTION_FAILED);
  PPCContext ctx = *state->GetContext();
  PPCRegister* regs[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
  size_t i = 0;
  for (uint64_t value : args) {
    if (i < std::size(regs)) regs[i++]->u64 = value;
  }
  fn(ctx, Guest(0));
  return ctx.r3.u64;
}

void SetLastError(uint32_t error) {
  if (auto* runtime = REX_RUNTIME()) {
    if (ICallingThread* thread = runtime->GetThreadRegistry().GetCallingThread()) thread->SetLastError(error);
  }
}

uint32_t CompleteOverlapped(uint32_t overlapped_ptr, uint32_t result) {
  if (auto* dispatcher = REX_INTERFACE(IOverlappedDispatcher)) dispatcher->Complete(overlapped_ptr, {.result = result});
  return X_ERROR_IO_PENDING;
}

// ------------------------------------------------------------ enumerators --
// Handles for the lists this layer serves (leaderboards, friends). XamEnumerate
// fills them; other handles go to the SDK's XamEnumerate.
namespace {

struct LiveEnumObject final : IXAMObject {
  static constexpr u32 kTag = 0x53524C45;  // 'SRLE'
  explicit LiveEnumObject(std::unique_ptr<LiveEnumerator> e) : enumerator(std::move(e)) {}
  u32 GetTag() const override { return kTag; }
  std::unique_ptr<LiveEnumerator> enumerator;
  std::mutex mutex;
};

uint32_t EnumerateLive(uint32_t handle, uint32_t buffer_ptr, uint32_t buffer_length, uint32_t items_ptr,
                       uint32_t overlapped_ptr) {
  auto object = REX_RUNTIME()->GetObjectTable().Get<LiveEnumObject>(handle);
  uint32_t written = 0;
  uint32_t result;
  {
    std::lock_guard<std::mutex> lock(object->mutex);
    result = buffer_ptr ? object->enumerator->Fill(buffer_ptr, buffer_length, written) : X_ERROR_INVALID_PARAMETER;
  }
  if (overlapped_ptr) {
    auto* dispatcher = REX_INTERFACE(IOverlappedDispatcher);
    if (!dispatcher) return X_ERROR_FUNCTION_FAILED;
    dispatcher->Complete(overlapped_ptr, {.result = result == X_ERROR_SUCCESS ? result : X_ERROR_FUNCTION_FAILED,
                                          .extended_error = XHRESULTFromWin32(result),
                                          .length = written});
    return X_ERROR_IO_PENDING;
  }
  if (items_ptr) Write32(items_ptr, result == X_ERROR_SUCCESS ? written : 0);
  return result;
}

uint32_t XamEnumerate_online(u32 handle, u32 flags, u32 buffer_ptr, u32 buffer_length, u32 items_ptr,
                             u32 overlapped_ptr) {
  if (REX_RUNTIME()->GetObjectTable().Get<LiveEnumObject>(handle)) {
    return EnumerateLive(handle, buffer_ptr, buffer_length, items_ptr, overlapped_ptr);
  }
  static const ExportFn sdk = SdkExport("__imp__XamEnumerate");
  return uint32_t(CallSdkExport(sdk, {handle, flags, buffer_ptr, buffer_length, items_ptr, overlapped_ptr}));
}

}  // namespace

uint32_t AddEnumerator(std::unique_ptr<LiveEnumerator> enumerator) {
  auto added = REX_RUNTIME()->GetObjectTable().Emplace<LiveEnumObject>(AddOptions{}, std::move(enumerator));
  return added ? uint32_t(*added) : 0;
}

}  // namespace sr::online

REX_EXPORT(__imp__XamEnumerate, sr::online::XamEnumerate_online)
