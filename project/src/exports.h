// exports.h - the port's replacements of kernel and XAM exports.
//
// The generated code calls every export through its __imp__ symbol, which
// the SDK defines in rexkernel (for XAM exports a forwarder to rexxam). The
// project replaces one by defining the same symbol in an OBJECT library; the
// linker then takes the project's definition and the SDK's body is only
// reached through the SDK's export table.
#pragma once

#include <string_view>

#include <rex/kernel/export.h>
#include <rex/ppc/hook.h>

namespace sr {

// The SDK's own body of an export (from the SDK's export table), for a
// replacement that runs it and changes what it did. Null when the SDK has no
// export of that name.
PPCFunc* SdkExport(rex::kernel::ExportModule module, std::string_view name);

}  // namespace sr

// Defines the replacement of an export that works on the guest's registers
// (ctx, base), as REX_EXPORT does for a host function: a wrapper hands them
// to the SDK's body (sr::SdkExport) and changes the result.
#define SR_EXPORT_RAW(name) extern "C" REX_FUNC(name)
