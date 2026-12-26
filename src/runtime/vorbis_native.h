// Rebel Strike's streamed audio (music .vsp, voices .vdy, movies .vid) is Vorbis I, decoded by a C++ libvorbis 1.0
// linked into the VM text at 0x7F605000-0x7F616200, most of it compiled without optimisation. The two functions
// where its time goes, native, on the game's own decoder state in guest memory and with the same bits.
#pragma once
#include "ctx.h"

namespace rt {
// Both take the guest function's arguments from c and set r3; false: nothing done, run the guest's.
bool vorbisInverse(Ctx& c);  // 0x7F610EC0 mapping0_inverse(decoder r3, vorbis_block r4, vorbis_info_mapping0 r5)
bool vorbisBlockin(Ctx& c);  // 0x7F60B080 vorbis_synthesis_blockin(vorbis_dsp_state r3, vorbis_block r4)
// 0x7F6092E0 (decoder r3, headers r4, size r5, the block's heap r6): guest runs the first time a set of headers comes,
// then its result is copied (the disc's 3,450 voice lines of a language share three sets); true: copied
bool vorbisHeaders(Ctx& c, GuestFn guest);
}  // namespace rt
