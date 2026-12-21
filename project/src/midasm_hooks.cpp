// Mid-function hooks, wired up by the [[entrypoint.midasm_hook]] entries in
// project/saintsrow_manifest.toml (codegen declares them in the generated
// headers).

#include "saintsrow_init.h"

// sub_82105FE8 @ 0x821061BC: per-voice virtual call. Slots whose voice failed
// to be created are null; skip the dispatch (jumps to 0x821061D8) for those.
bool SrSkipNullVoiceDispatch(PPCRegister& r28) {
    return r28.u32 == 0;
}

// sub_8265F4F0 @ 0x8265F50C / 0x8265F554 / 0x8265F660: byte loads that bound
// the following loops, whose 8-bit counters could otherwise never reach a
// value above 255 left behind by a recovered fault. Keep them 8-bit.
void SrClampByteR10(PPCRegister& r10) { r10.u64 &= 0xFFu; }
void SrClampByteR7(PPCRegister& r7) { r7.u64 &= 0xFFu; }
void SrClampByteR8(PPCRegister& r8) { r8.u64 &= 0xFFu; }
