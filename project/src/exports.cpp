// exports.cpp - see exports.h.

#include "exports.h"

#include <rex/logging/log_category.h>

namespace sr {

PPCFunc* SdkExport(rex::kernel::ExportModule module, std::string_view name) {
    for (const rex::kernel::ExportEntry& entry : rex::kernel::GetExports(module)) {
        if (entry.type == rex::kernel::ExportType::kFunction && entry.name == name && entry.fn) return entry.fn;
    }
    REXLOG_ERROR("Export {} not found in the SDK's export table", name);
    return nullptr;
}

}  // namespace sr
