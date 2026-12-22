// Saints Reborn online layer: XAM app messages. The game's XOnline library
// sends Xbox Live calls (sessions, stats, friends, invites, presence, storage)
// as messages to the XGI (0xFB) and XLiveBase (0xFC) apps. The Live layer
// (xgi_live.cpp, xlivebase_live.cpp) answers the ones it serves; every other
// message goes to the SDK's own export, as before.

#include <rex/kernel/types/status.h>
#include <rex/ppc/hook.h>

#include "online_internal.h"

namespace sr::online {

using namespace rex::kernel;

namespace {

u32 XMsgInProcessCall(u32 app, u32 message, u32 arg1, u32 arg2) {
  uint32_t result;
  if (LiveMessage(app, message, arg1, arg2, result)) return result;
  static const ExportFn sdk = SdkExport("__imp__XMsgInProcessCall");
  return u32(CallSdkExport(sdk, {app, message, arg1, arg2}));
}

u32 XMsgSystemProcessCall(u32 app, u32 message, u32 buffer, u32 buffer_length) {
  uint32_t result;
  if (LiveMessage(app, message, buffer, buffer_length, result)) return result;
  static const ExportFn sdk = SdkExport("__imp__XMsgSystemProcessCall");
  return u32(CallSdkExport(sdk, {app, message, buffer, buffer_length}));
}

// As the SDK's XMsgStartIORequestEx: the result goes into the XOVERLAPPED when
// there is one.
uint32_t Answered(uint32_t result, uint32_t overlapped_ptr) {
  if (overlapped_ptr) result = CompleteOverlapped(overlapped_ptr, result);
  if (result == X_ERROR_SUCCESS || result == X_ERROR_IO_PENDING) SetLastError(0);
  return result;
}

u32 XMsgStartIORequestEx(u32 app, u32 message, u32 overlapped_ptr, u32 buffer, u32 buffer_length, u32 unknown) {
  uint32_t result;
  if (LiveMessage(app, message, buffer, buffer_length, result)) return Answered(result, overlapped_ptr);
  static const ExportFn sdk = SdkExport("__imp__XMsgStartIORequestEx");
  return u32(CallSdkExport(sdk, {app, message, overlapped_ptr, buffer, buffer_length, unknown}));
}

u32 XMsgStartIORequest(u32 app, u32 message, u32 overlapped_ptr, u32 buffer, u32 buffer_length) {
  uint32_t result;
  if (LiveMessage(app, message, buffer, buffer_length, result)) return Answered(result, overlapped_ptr);
  static const ExportFn sdk = SdkExport("__imp__XMsgStartIORequest");
  return u32(CallSdkExport(sdk, {app, message, overlapped_ptr, buffer, buffer_length}));
}

}  // namespace

}  // namespace sr::online

REX_EXPORT(__imp__XMsgInProcessCall, sr::online::XMsgInProcessCall)
REX_EXPORT(__imp__XMsgSystemProcessCall, sr::online::XMsgSystemProcessCall)
REX_EXPORT(__imp__XMsgStartIORequestEx, sr::online::XMsgStartIORequestEx)
REX_EXPORT(__imp__XMsgStartIORequest, sr::online::XMsgStartIORequest)
