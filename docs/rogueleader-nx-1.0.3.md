# What RogueLeaderNX 1.0.3 has that this port can use

This port's Switch code comes from [RogueLeaderNX](https://github.com/digdat0/RogueLeaderNX) by digdat0, commit `ef8450d`
(v0.1.0). Its v1.0.3 (`a1bff94`, 26 December 2026) is 25 commits further and runs Rogue Leader at 59 to 60 fps in real
16:9. This page lists what changed there, whether it applies to Rebel Strike, and what was taken.

No gain on this page has been measured on the console with Rebel Strike. Each is estimated, with its calculation. File names without a repository are RogueLeaderNX's; "stage" is the name its author gives a step.

## Where the time goes here

From the `[pm]` lines of the console logs of 26 December, CPU at 1785 MHz. In heavy flight over Yavin (42.5 fps, one frame
is 23.5 ms) the FIFO thread is busy 93 % of the time, 21.9 ms a frame. The game thread waits for it. The render worker is
at 57 %, the bridge worker at 50 %.

A least-squares fit of the FIFO thread's time on 1,033 one-second windows of seven logs (R² 0.85; 0.95 to 0.97 inside one
flight) gives its price list:

| Per frame | FIFO time | In heavy flight |
|---|---|---|
| An Aurora draw (a draw that could not be merged) | 4.5 to 5.3 µs | about 2,400, so 11 to 13 ms |
| A merged draw | 0.3 to 1.3 µs | about 7,000, so 2 to 9 ms |
| A MiB of vertex arrays | 0.5 to 1.3 ms | 2.7 MiB, so 1.4 to 3.5 ms |
| A copy to a texture | 0.2 to 0.35 ms | 11 to 16, so 2 to 5 ms |

The columns move together in a flight, so each line has a wide range. One thing is clear in every log: the draw that is not
merged is the expensive one. Rogue Leader's figures are at 1020 MHz and cannot be copied; its order of costs can.

The sampling profiler's files of these runs are not used here, only the logs.

## Ideas, by expected gain on the FIFO thread

"In" means taken here, each as one commit, after the version measured above. The setting is the bit of `R2_FIFO_FAST` in
`config/settings.cfg`: all are on by default, `R2_FIFO_FAST=0` brings every old path back. Gains add up at best; they are
estimated for the heavy flight above.

| # | Idea there | Here | Aims at | Proof without the console | Gain, estimated |
|---|---|---|---|---|---|
| 1 | Terrain tiles as records: one packet for a list of tiles, one draw per texture (`tile_packet.hpp`, stage 173, `2129ff0`) | **Not started.** Probably applies: Rebel Strike's `0x8003F6F4`, `0x8003F804`, `0x8003F8B4` and `0x8003F934` write the same kind of grid, strips whose vertices are `first + row * step + column` | Merged and unmerged draws of missions with ground | Pictures on Linux. It needs new shaders, so a new shader pack too | Not calculated: how many tiles a frame holds is not known. The author put 1.5 to 2 ms on his own |
| 2 | A pipeline already built is found by one hash (stages 101, 120, 124, 165; `pipeline_cache.cpp`) | **In**, 64 | A change of material hashed a 2,776-byte state twice and copied it four times, once into an allocated function object; then all of it again for the ubershader's | Same references and same cache contents while a worker builds, 400,000 random states | 2 to 5 ms: on the build machine a change falls from 5.5 to 1.1 µs under a halved clock quota. Taken as 3 µs here, for 800 to 1,700 of the 2,400 draws |
| 3 | Uniform blocks: lights normalized once, no growth checks, an unchanged block used again (stages 38, 64, 131, 132; `shader_info.cpp`) | **In**, 4 | `fill_uniform`, first in the FIFO profile of 26 December: eight square roots and 24 divisions in double precision for each lit draw | Same bytes on 300,000 random states | 0.5 to 2 ms: up to 0.9 µs for each of 2,400 draws |
| 4 | Texture and sampler sets found without hashing their descriptors (stages 122, 126; `resource_cache.cpp`) | **In**, 32, within one frame. Not their retention of groups for 240 frames: groups keep their textures alive, a film would fill the memory | `build_bind_groups`, `sampler_ref` | Same group as asked for in full, 370,000 random binds, with expiry and textures freed | 0.3 to 1 ms |
| 5 | The render target's key is not hashed for each draw (stage 122; `frame_packet.hpp`) | **In**, 2 | One streaming XXH3 for each unmerged draw | Same key on 400,000 layouts | 0.3 to 0.6 ms: 0.15 to 0.25 µs for each of 2,400 draws |
| 6 | Index lists written in one pass (stages 29, 107) | **In**, 8 | A capacity check for each index of the merged draws | Same draws and indices from a random command stream | 0.2 to 0.4 ms: about 60,000 vertices, 6 cycles less each |
| 7 | The z-freeze reference is not copied whole for each draw (stages 152, 167, 168) | **In**, 16. Theirs marks draws in the bridge; here the FIFO thread sees that nothing changed since the last draw | Every draw with triangles | Same planes from the same stream | 0.2 to 0.4 ms: 1.0 ms there at 1020 MHz with the NBT cache |
| 8 | Register writes that change nothing are dropped before the FIFO thread (stages 175, 190; `native_translator.hpp`) | **Not started.** The code sits on their own queue between bridge and FIFO, which this port does not have | Command decoding | Same state after a recorded stream | 0.3 to 0.8 ms |
| 9 | Matrices in a pool, two views of the uniform block (stages 137, 148, 156; `shader.cpp`) | **Not started.** Every shader changes, so every shader pack too. One of his GPU faults points at this pool | Uniform copies | Pictures on Linux | About 1 ms on top of 3 |
| 10 | A pass's list of draws keeps its memory (stages 121, 127, 134) | **Not taken**: small, and the largest pass is only sometimes over the 2,048 draws reserved | `memmove` | | 0.1 to 0.3 ms |
| 11 | An array already sent in this frame is not sent again (stage 121, `push_storage_dedup`) | **Not taken**: it compares three samples of 8 bytes, and Rebel Strike moves vertices on the CPU. A wrong hit draws old geometry | Array bytes | Cannot be proven exact | |
| 12 | An array is sent once at the size it needed before (stages 121, 137, 167; `gx_bridge.cpp`, `sendArray`) | **Tried, taken out.** Sizes double from 256 bytes here, and each growth sends the array again and ends the current merge | Array bytes, unmerged draws | Counted on Linux over Yavin, 54 windows of 60 frames: 26 fewer unmerged draws of 2,575, but 18 % more bytes (3.1 MiB a frame instead of 2.6), because many models share an array and need different parts of it. The same pictures | A loss: about -0.1 ms of draws, +0.2 to +0.6 ms of bytes |
| 13 | A display copy that clears hands over the frame's image (`R2_EFB_SWAP`, stage 173) | **Not taken**: the GPU is not the limit | GPU | Pictures on Linux | None on the FIFO thread |
| 14 | Aurora and the deko3d layer at `-O3 -fno-semantic-interposition`, then Clang with a profile (stages 168, 173) | **Not taken.** The flags gave him "no measurable frame gain"; the profile needs a console or his PC program | Everything in Aurora | The program links | |

2 to 7 together were also flown on Linux, on a clock that makes two runs alike, against `R2_FIFO_FAST=0`:

- Defenders of Ralltiir, ubershaders on as on the console: 20 pictures of 20 identical to the byte. The FIFO thread used
  22.9 s of processor instead of 27.3 over the whole run, 16 % less (one run each, Intel processor, menus included).
- Revenge of the Empire: 10 pictures of 20 identical. The other 10 differ by a few pixels to two thousand, and so do the same
  10 between two runs of the old paths.

16 % of the 21.9 ms above is 3.5 ms, the sum of the low ends of the table.

Measured on the console on 28 December, Defenders of Ralltiir in 16:9 at 720 lines, 68 s of the same scripted flight, one run
each: the FIFO thread takes 19.1 ms a frame instead of 25.0 with `R2_FIFO_FAST=0`, and the flight runs at 37.8 fps instead of
32.4. Yavin has not been measured again.

What does not help the limit of this port:

- **Render worker** (`direct.cpp`, `backend_commands.cpp`, stages 91 to 166: flat list of draws, state sent only when it
  changes, handles cached). It is 57 % busy here. The object maps' lock that these stages remove is already a spin lock
  per map here.
- **Game thread** (`hle_hot_*.cpp`, `hle_model_spine.cpp`, `hle_terrain*.cpp`, `hle_yavin181.cpp`). These replace functions
  of Rogue Leader at Rogue Leader's addresses. Rebel Strike's terrain strips (`0x8003FA74`, `0x8003FB34`, `0x8003FDD0`),
  grids, matrices, quaternions and register writers already have native forms in `src/runtime/hle_hot.cpp`; its ground
  points are 6 bytes, not 7, so the strip code cannot be shared. Trails, scattered objects, collision tree and soldier
  shadows were not looked for: the game thread waits for the FIFO thread.
- **Fastmem and 2 MiB pages** (`fastmem_switch.cpp`, `pages_switch.c`). Rebel Strike keeps its virtual memory flat, which
  removes what fastmem is for. 2 MiB pages could help every thread, but the start copies the program and forwards
  exceptions: nothing of that can be tried without a console.
- **Disc and DSP on their own threads** (stages 13, 119, 135, 187). This port has its own versions.

## Crashes and freezes fixed there

| Fault | Fix there | Here |
|---|---|---|
| The GPU driver does not take a submission in time (2348-0006) and deko3d ends the program. Seen at a level start; the next version logged 49 such timeouts in 16 minutes, all taken after 1 to 9 tries | Stage 177, `submit_retry.h`, `2129ff0` | Existed. **In**: the kickoff is made again for up to ten seconds, unless the channel reports an error. `switch/tools/submit_retry_test.cpp` |
| Shader memory full, never freed. The present shaders load last, and failing to load them ends the program | Stage 157: 64 MiB, present shaders first, `bc57ee0` | Existed, but far: 48 MiB here, of which a pack of 5,023 shaders takes 28.4. **In**: the present shaders first. A full memory then only costs draws |
| Image memory grows by blocks of 32 MiB; deko3d ends the program when one does not fit | Stages 171 and 177: smaller blocks, 48 MiB kept free, texture caches emptied, `2129ff0` | Existed. The logs show 191 to 276 MiB never used after a few minutes, so it is far too, until something larger is drawn. **In**: `switch/deko/image_chunk.h`, with its test. Not taken: the 16 MiB kept back for `operator new` |
| A pixel capture that times out frees its buffer twice | `ce23569`, `device.cpp` | Existed, only with the capture options. **In** |
| A stored pipeline with a texture coordinate source of 21 ends the program in the shader worker | `cache_validation.hpp`, `ce23569` | Exists. Not taken: every pipeline of our lists has been compiled, and a check that refuses a good one costs a shader |
| An 18 ms stop every 30 s: the heap report visits every block with the heap locked | Stage 190, `d9d299d` | Existed. **In**: every five minutes |
| A GPU that stops for 10 s: the frame's memory was reused while the GPU still read it. Now the program ends with a message | `ce23569`, `memory.cpp` | Exists. **Not taken**: it turns a possible wrong picture into a certain stop |
| Upload memory reused after 2 ms while the GPU reads it | Stage 172 waits 250 ms | Already fixed here, with a wait for the fence |
| `abort` ended the program as if the player had quit, without a report | `ce23569`, `clang_tls_switch.c` | Exists. **Not taken**: it can only be tried on a console |
| Two draw dones between two looks of the game thread become one; the game waits for ever when leaving a level | Stage 134, `peFinishPending`, `0f8997b` | `src/runtime/hw/hw.cpp` already raises them one at a time, but `gxGpPoll` still counts several as one. **Not taken**: delivering each was tried on the console on 1 December, for another freeze, and changed nothing. It is the first thing to look at if a level freezes when it is left |
| The list of texture sets moved while the render worker read it (`StableList`, stage 173) | `2129ff0` | Does not exist here: the list came with stage 133. The lists this port shares between the two threads are `std::deque`, whose elements stay in place |
| Flashing ground: matrix copies of 12 words when the game sent 4 or 8 | Stage 175 | Does not exist here: the fault came with stage 103 |
| Level files damaged in memory | Stage 182, `resource_repair.h` | Seen there only with fastmem's paged memory. Rebel Strike's memory is flat |
| Five upload buffers with two generations each, 939 MiB here, the largest use of memory | Stage 177: four, 214 MiB less | Exists. **Not taken**: only a console shows whether the GPU has finished with a buffer when its turn comes |
| Pictures of films kept for minutes in the texture cache | Stages 170 and 171, own 24 MiB cache | Same code, but the logs show image memory steady at 208 MiB |
| The game never sees that the console was docked or undocked: `appletGetOperationMode` is only renewed by `appletMainLoop` | Stage 192, `rlnxDockedPoll`, `a1bff94` | Exists, see below. **Not taken**: the port always gives the console a 720p picture, and another branch works on that |

## Traps for 16:9 and 720p

- `appletGetOperationMode()` keeps its value from the start of the program. Ask the system (`ICommonStateGetter`, command 5).
- `R2_RESOLUTION` there takes a name such as `1280x720`; an unknown value falls back to 960x720 without a word.
- In 16:9 their menus took a full-screen copy for each seam, about 20 a frame, and never gave them back: 157 MiB at
  1280x720 (stage 171). `resolve_pass` then reused one copy for each frame.
- Bind groups own their textures. A pass that goes through WebGPU instead of the direct path must not leave its groups in a
  cache that keeps them for hundreds of frames.
- Their fast paths skipped the call that ends Aurora's 2D mode: the HUD stayed stretched after the reticle.
- Shaders: 16:9 adds pipelines. The shader memory has room for about 3,400 more of them after a pack of 5,023.
- GPU time there at 1280x720: 10 to 12 ms on average in heavy scenes, 15.7 ms at worst, at 460 MHz.
- A test that takes a picture every 60 frames always sees the same one of three buffers. Use 61.
