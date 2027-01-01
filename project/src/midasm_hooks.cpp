// Mid-function hooks, wired up by the [[entrypoint.midasm_hook]] entries in
// project/saintsrow_manifest.toml (codegen declares them in the generated
// headers).

#include "saintsrow_init.h"

#include <rex/logging/log_category.h>

// sub_82105FE8 @ 0x821061BC: per-voice virtual call. Slots whose voice failed
// to be created are null; skip the dispatch (jumps to 0x821061D8) for those.
bool SrSkipNullVoiceDispatch(PPCRegister& r28) {
    if (r28.u32 != 0) return false;
    // How many of the 128 filter voices failed (once at boot): their sounds play
    // without the game's filter. Logged so a report can say why.
    static int failed = 0;
    ++failed;
    if (failed == 1 || failed % 16 == 0) REXLOG_INFO("Audio: {} filter voice(s) could not be created; their sounds play unfiltered", failed);
    return true;
}

// sub_8265F4F0 @ 0x8265F50C / 0x8265F554 / 0x8265F660: byte loads that bound
// the following loops, whose 8-bit counters could otherwise never reach a
// value above 255 left behind by a recovered fault. Keep them 8-bit.
void SrClampByteR10(PPCRegister& r10) { r10.u64 &= 0xFFu; }
void SrClampByteR7(PPCRegister& r7) { r7.u64 &= 0xFFu; }
void SrClampByteR8(PPCRegister& r8) { r8.u64 &= 0xFFu; }

// sub_82392758 @ 0x82392970: BEGIN GAME in a gang lobby. The game wants 2
// players (r6) of the gang there; here 1 is enough, so gangs can play 1 v 1.
// The checks after it (everyone in the same gang, the mode's limits) stay.
bool SrGangMatchMinPlayers(PPCRegister& r6) { return r6.s32 >= 1; }
