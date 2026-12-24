// sr_call_frame.h - a register file for calling a guest function from a hook.
#pragma once

#include <rex/ppc/context.h>

namespace sr {

// A fresh register file that shares the caller's stack pointer (r1), its
// thread block pointer (r13) and floating point mode; every other register
// starts at zero, and it belongs to no guest thread (a host-built context).
// Set the arguments in frame.ctx and call the guest function with it. The
// floating point mode goes back to the caller afterwards.
struct CallFrame {
    PPCContext ctx{};
    PPCContext& parent_;

    explicit CallFrame(PPCContext& parent) : parent_(parent) {
        ctx.r1 = parent.r1;
        ctx.r13 = parent.r13;
        ctx.fpscr = parent.fpscr;
    }
    ~CallFrame() { parent_.fpscr = ctx.fpscr; }

    operator PPCContext&() { return ctx; }

    CallFrame(const CallFrame&) = delete;
    CallFrame& operator=(const CallFrame&) = delete;
};

}  // namespace sr
