// Saints Reborn online layer: notification listeners hear that Xbox Live is
// connected. The console tells Live listeners the connection is up after
// sign-in; games keep that as their "connected to Live" flag (Saints Row:
// sub_8235DEB8 -> +2771). Without it lobbies close with "Connection to Xbox
// Live lost".

#include <rex/kernel/object/notify_listener_object.h>
#include <rex/kernel/object/object_table.h>
#include <rex/ppc/hook.h>

#include "online_internal.h"

namespace sr::online {

namespace {

constexpr uint32_t kLiveConnectionChanged = 0x02000001;  // XN_LIVE_CONNECTION_CHANGED
constexpr uint32_t kLogonConnectionEstablished = 0x001510F0;

uint32_t TellLiveConnected(uint32_t handle, uint64_t mask) {
  if (!handle || !SignedInToLive()) return handle;
  if (auto listener = REX_RUNTIME()->GetObjectTable().Get<rex::kernel::NotifyListenerObject>(handle)) {
    listener->Enqueue(rex::kernel::XNotificationID(kLiveConnectionChanged), kLogonConnectionEstablished);
    ONLINE_INFO("LIVE listener mask {:X}: Live connection established notification queued", mask);
  }
  return handle;
}

u32 XamNotifyCreateListener(u64 mask, u32 max_version) {
  static const ExportFn sdk = SdkExport("__imp__XamNotifyCreateListener");
  return TellLiveConnected(uint32_t(CallSdkExport(sdk, {mask, max_version})), mask);
}

u32 XamNotifyCreateListenerInternal(u64 mask, u32 is_system, u32 max_version) {
  static const ExportFn sdk = SdkExport("__imp__XamNotifyCreateListenerInternal");
  return TellLiveConnected(uint32_t(CallSdkExport(sdk, {mask, is_system, max_version})), mask);
}

}  // namespace

}  // namespace sr::online

REX_EXPORT(__imp__XamNotifyCreateListener, sr::online::XamNotifyCreateListener)
REX_EXPORT(__imp__XamNotifyCreateListenerInternal, sr::online::XamNotifyCreateListenerInternal)
