# Debugging Red Three (Rebel Strike)

Notes for finding the cause of a bug: where the evidence is, how to read it, and the game
structures that keep coming up.

## Headless runs

- `tools/headless/run.sh <name> <wall seconds> [ENV=...]` runs the Linux build with the software
  GPU; `tools/headless/mission.sh <name> <secs> <dantooine|destrillion|dubrillion> [ENV=...]` goes
  from boot straight into a mission. Log: `$R2_GAME/runs/<name>.log`; frame dumps and other files
  in `runs/<name>.user/logs/`.
- On this port, `docker build -t rebelstrike-linux tools/docker` makes an image with all the Linux build needs
  (`tools/build_linux.sh --config Release -DR2_GAME=GLRE64 -DR2_GEN_OPT=-O1 -DR2_EXTRA_CODE=<folder>`, the folder written by
  `tools/extract_resource_code.py <disc> <folder>`; `-O1` compiles the game's code in minutes). With `/dev/dri` in the container
  it draws on an Intel or AMD GPU.
- `R2_DETERMINISTIC=1`: the guest's clock follows its own code, not the host's. Two runs of a script give the same pictures,
  byte for byte, as fast as the machine allows, and no draw waits for its shader. `R2_QUIT_AFTER=<s>` ends the run,
  `R2_WIN=<s>;<s>...` wins each part of a mission after so many seconds of play, `R2_DET_STEP` makes a slower processor.
- Automated runs ignore `settings.ini`: they play at 4:3 with default settings. Override with
  `R2_SET="aspect=1;wide_culling=0"` and the like.
- Log timestamps are wall-clock seconds and stretch when the machine is busy; `R2_INPUT` times are
  retraces (59.94 Hz), so the same input lands at different log times from run to run. Allow for
  that when timing frame dumps (`R2_GX_DUMP=t<emulated seconds>;...,1`).
- Each run needs about 3 GB of RAM. Run builds and headless runs one at a time
  (`flock /tmp/red3-heavy.lock <command>`) on a small machine.
- Memory cards: `user2` has the first three missions; `user3` is a copy of Sam's card (most
  missions; the mission select opens on the last one played, and early presses there are dropped
  while it loads).
- Useful switches: `R2_DETERMINISTIC=1`, `R2_DVD_LOG=1` (every disc read and its file),
  `R2_AUDIO_DUMP=<wav>` with `R2_NO_AUDIO=0`, `R2_WATCH=<addr>[,len]` with `R2_WATCH_BT=<n>`
  (who stores there), `R2_GX_LOG=1`, `R2_FINISH_NOW=1` (draw-done interrupts at once, the old
  timing), `R2_NO_HOLD_SKIP=1`.
- Frame dumps: `gx_frame_<n>.png` is the game's picture as rendered, `_screen.png` the same
  stretched as the screen shows it, `_efb<i>.png` each whole EFB read back, `.txt` every command.

- `R2_WIN=<s>[;<s>...]` / `R2_LOSE` end the first, second, ... mission part that long into its play, with the command the
  mission scripts use (0x7F4F0DF8). The end cutscene, score screen, next part or mission and save follow as usual. Not
  proven by it: that the objectives can be met, and whatever the script plays between the last objective and that
  command. The score screen counts what was really done. In versus it sets the score, or the clock, and the match's own
  check ends it; a race with neither goes on. The scripted end needs `R2_DETERMINISTIC=1` only to be repeatable.
- `OFF` in `R2_INPUT` / `R2_INPUT2` is a controller that goes away: the game does not pause or say anything, the craft
  flies straight on and answers again once the controller is back.

## Game speed

The game runs in real time down to 30 frames a second and slows down below that. A frame's step is FrameSeconds
(0x80009D00, asked for by 0x7F3A8DA4 in LevelFrame 0x7F200620): `1 / (59.94 - missed)`, `missed` being the retraces a
second that had no new frame to show, from the time between the last two misses (display object at r13 - 0x7FE8, +0x9C,
RetraceFrame 0x80009300). It is cut at half the rate, so a step is never over 1/30 s. The step reaches the level's update
(vtable +0x7C) and the player manager (0x7F4B4B20), whose clock is at +0x4E44.

Measured on the deterministic clock, the same inputs with a slower processor (`R2_DET_STEP=1;<s>:<n>`, frames counted at
0x7F814EF8). Game time is what the game's clock advanced in one second; distance is the player's (+0x334 of his object).

| | n | frames/s | game time | distance/s |
|---|---|---|---|---|
| Flight, Defenders of Ralltiir, 2.75 s | 1 | 59.9 | 1.00 | 129 |
| | 11 | 39.6 | 1.09 | 140 |
| | 17 | 21.8 | 0.72 | 93 |
| | 20 | 17.4 | 0.58 | 75 |
| On foot, Tatooine Training, 1 s | 1 | 59.9 | 1.00 | 5.7 |
| | 11 | 46.0 | 0.96 | 5.4 |
| | 18 | 20.0 | 0.65 | 3.3 |
| | 24 | 15.0 | 0.47 | 2.3 |

At 40 frames a second the speed is right within about 10% (the step follows an irregular pace with a delay; 1.04 over
10 s of that flight, at 45). At 20 it is two thirds of the real speed: 20 x 1/30.

## On the Switch

- Scripted input: `R2_INPUT` and `R2_INPUT2` (`src/runtime/input.cpp`) in `config/settings.cfg` inject presses into
  the game itself, past SDL and Aurora: they prove nothing about real controllers. Times count polls, so they follow
  the game's own pace. `R2_UNLOCKS=<s>:2` opens every mission. A script that creates or erases a profile
  writes to the memory card on the SD: copy `saves/GLRE64_A.raw` first and put it back after.
- sys-botbase's virtual controller goes through Horizon's `hid` service, SDL and Aurora like a real one. The console in handheld
  mode is player 1, so it is player 2: the title menu, which listens to player 1, ignores it. `configure controllerType`
  makes it a Pro Controller (3), a left Joy-Con (2) or a right one (1), `detachController` turns it off, and the press
  that brings it back does not count. **sys-botbase takes a button name it does not know, `SL` and `SR` included, for `A`**
  (`parseStringToButton` in its `util.c`): check names before sending them.
- `R2_PAD_LOG=1` logs twice a second each of Horizon's controller slots as the system gives it, and what the game gets of ports
  1 and 2. `R2_MENU_PAD=1` lets a controller open the − menu during a run scripted by `R2_INPUT`.
- SDL picks a controller's button layout from its GUID, made here from a name: byte 14 of "Nintendo Switch Controller" is a `w`,
  SDL's mark for a controller of Windows (`SDL_IsJoystickWGI`), and byte 15 is the player. From 27 to 28 December player 2, 1 there,
  got the Windows layout: stick turned a quarter, D-pad shifted, no + or −. `switch/patches/sdl-dusklight-players.patch` clears byte 14.
- RL-NX's ABI-only write-back (`src/recompiler/emit.cpp`, `abiLive`) assumes every function follows the
  EABI. Rebel Strike has hand-written routines that hand volatile registers back (the display-list walkers
  0x8003C5C4-0x8003CD14: `findNonAbi` now catches those). Any strange crash or wrong data on the Switch is
  first tried with a generation under `R2RECOMP_ABI=0`. The menu movie's green and magenta came from a
  volatile register that passes through a caller untouched: `f_7F6051DC` sets `r11`, its caller
  `f_8000C40C` never reads it, the next callee does. `findNonAbi` now counts the later calls' reads (second
  pass on the solved read sets) and follows a slot through a callee that never writes it.
- Disc reads run on a worker (`switch/src/host_switch.cpp`): the DI interrupt comes when the command's latency
  ends or, if later, when the worker has the bytes (`dc_async` / `dc_late` in `[pm]`). A read not finished after a
  second logs `disc: waiting <n> s: DVD read ...` every second (taken but not finished: stuck in the SD read; not
  taken: the worker is not running); freeze captures list it under the disc commands. perf.cfg `disc_async 0`
  reads on the game thread again.
- `hidSetNpadJoyAssignmentModeSingleByDefault` outlives the program that calls it: the next ones see a pair of Joy-Cons as two
  controllers. SDL's driver asks for pairs at each start.
- An SD card can stall: on 28 December one read of 4 KB took 16 s, and another run spent a minute and a half on reads and writes
  of up to 10 s, `write_ms` and `flush_ms` of the `LOGIO` lines included. The game gives a disc command ten seconds, then shows
  its "turn the console off" screen, so from eight seconds on `discAsyncWatch` holds the game until the bytes come.
  `R2_DISC_STALL=<seconds>:<n>` makes one read take n seconds more. The log's second line gives the card's free space.
- The start reads every pipeline the console has ever met, `cache/aurora/pipeline_cache.db`, 25 MB after every mission. Aurora asks for
  them in the order they were first drawn, scattered over the file: at 32 KB and 8 ms a read, the time between "Creating WebGPU
  instance" and "Aurora up" grew from 9 to 17 seconds on 28 December, longer after each new mission. `switch/src/sqlite_vfs.cpp`
  now reads the file whole for the start, 1.5 seconds. Its `SQLVFS` lines give the reads and their time.
- A picture that is wrong on the Switch and right on Linux with the same script: make the shader return one of its own values
  (`prev = vec4f(...)` at the end of `build_shader_source`, `lib/gx/shader.cpp`) and compare the two captures, value after value.
  Dantooine's water was found so: its relief is computed with 1,024 passes as the mission loads (`patches/aurora/0208`).
- Finding the function the write-back breaks: give every function in an address range the full store
  (temporary, in `findNonAbi`: insert the `g_ir` entries of `lo-hi` into `g_nonAbi`), build, look at the
  screen, halve the range. About 10 minutes a build; 13 builds went from the whole game to four
  functions. Then diff the generated code with and without the full store on those: the caller that
  reloads a slot only with the full store is the one that relies on it.
- hbmenu's netloader keeps every NRO it receives as `sdmc:/switch/<file name>.nro`. A day of test builds
  filled a 512 GB card: writes then failed with `ftruncate: err=5 I/O error` at the netloader, FTP uploads
  stalled, and a memory card put back by FTP was half written (two reads, two different files).
  `fsck_msdos -n` on the card shows the free space. Delete the received copy after each run, and the
  `logs/profile-*.txt` once fetched.
- When sys-botbase's presses stop reaching the HOME menu or hbmenu (the cursor does not move),
  `detachController` and one more press bring them back. Closing the game through the HOME modal: check on a
  screenshot that the focus is on "Quitter" before sending A.
- `switch/build.sh` copies each build's .elf to `debug/RL-NX-HHMM.elf` (about 400 MB each): keep only the
  ones a profile or a census still needs.
- A freeze where the game still presents the same picture (no draws, frames still counted) writes
  `logs/freeze_*.txt` at the first "guest still quiet" (`switch/src/host_switch.cpp`): the GP FIFO, its
  breakpoint, the PE and the guest threads.

## Sam's PC

- Logs: `Testing\Playtesting\user\logs` (`redthree_<date>_<time>.log`; `freeze_<t>.txt` written
  10 s into a freeze: events, PI, GP FIFO, PE and guest threads). The first line has the build
  time; Sam's build uses pre-generated code from `Testing\gen_rs` (R2_GEN_FROM).
- A change to `config/GLRE64/hooks.txt` changes the generated code: regenerate here and copy the
  changed files into `Testing\gen_rs` in the same delivery.

## Performance on the Switch

- Measure the way the player starts the game. A forwarder's tile allows four cores (mask 0xf), hbmenu's netloader three
  (0x7), and the thread placement of `switch/src/perf_switch.cpp` differs: on December 26 the bench ran at 25 fps where
  the player's tile gave 22, with the third core empty. The `THREAD` lines of the log say which core each thread got.
- Look at the seconds, not at the mean of a whole flight: the start of Yavin costs a third more than the rest of it.
- Which thread limits: `[pm-thr]`. When `idle` of `[pm]` grows, the game thread waits for the others. `prof_report.py`
  with `RL_NX_ROLE_TOP=20` lists every thread's functions (role 1 FIFO, 2 render, 5 bridge).
- A first visit to a mission is another measurement: `uber=` and `skipped=` of `[pm-gx]` and `shaders_waiting=` of `[pm-dk]`
  count the draws whose shader is missing. `switch/builder/make-shaderpack.py` builds the pack that fills them.
- `R2_FIFO_FAST` in `config/settings.cfg` picks the shorter paths of the FIFO thread, all on by default: 0 for none, or the
  sum of 2 (the render target's key), 4 (uniform blocks), 8 (index lists), 16 (z-freeze reference), 32 (texture groups) and
  64 (pipelines). They are in `patches/aurora/0200` to `0205`; `switch/tools/fifo_fast_test.sh` compares each with the path it
  replaces. To see on the console what they give: the same mission with `R2_FIFO_FAST=0` and without, then `fifo=` of
  `[pm-thr]`.
- Memory: a heap that runs out stops the program in `operator new` (`brk`, `switch/src/malloc_switch_new.cpp`), often far
  from what filled it. `heap never used` and `image heap` of the `[dk] frames` line tell how close it is: 504 MiB and 220 MiB
  in co-op on Hoth. Loading a mission is the peak.
- `COS_DK_SHADER_JOURNAL=1` writes the shaders a session used under `cache/deko/sessions/` and `sources/`, for offline analysis.
  It is off because those writes held up the disc reads on a slow SD card.
- The first start after a large copy to the SD card reads it ten times slower (15 s more before the first frame), which
  also shifts a scripted input. Throw that run away.

## Minidumps

Sam's dumps (`Testing\Delete\*.DMP`) are 6-7 GB. Extract on the PC, stage only the pieces:
memory list stream (type 9) regions at host 0x20080000000 (guest MEM1, 32 MB view, the first
24 MB real), 0x200C0000000 (its mirror), 0x200E0000000 (locked cache), 0x21000000000 (fiber
stacks); the exe image at 0x140000000-0x14A000000 holds the runtime's state.

Game virtual memory (0x7E000000-0x7FFFFFFF) is paged through the hashed page table: SDR1 has been
0x000D0000 (HTAB at MEM1 0xD0000, 64 KB) with VSID 0 for that segment. A PTE's word 0 is
V | VSID | H | API; the page index is API << 10 | (PTEG index ^ VSID), and word 1 holds the frame.

## Game structures

- GP fence queue at 0x7E0001E8 (a small-data global; r13 itself is 0x800A88A0 in play): read index byte +0, write
  index +1, 128 entries of 24 bytes from +4 (FIFO position, callback, sequence, flag, arg2, arg),
  breakpoint-active byte +0xC04, sequence +0xC08. Registration 0x80008E7C writes a draw done,
  flushes and records the FIFO position; the draw-done callback 0x80008D1C runs the oldest entry
  and moves the GP breakpoint to the next. A lost draw-done interrupt leaves an entry unreleased
  and the GP stopped at its breakpoint: the soft freeze signature.
- The SDK's PE handlers acknowledge with a read-modify-write of PE_CTRL (token 0x7F637E??,
  finish 0x7F637F30): each also acknowledges the other interrupt if it is up (hw.cpp keeps only
  one up at a time).
- Camera: CameraUpdate 0x7F3AA460 (aspect +0x90, horizontal / vertical tangents +0x6C / +0x70),
  culling volume 0x7F3AA824, ViewportAspect 0x7F3AF42C.
- HUD: pieces are drawn by HudElementDraw 0x7F59E2D4 with the 2D transform 0x7F59E200 sets at
  0x8009EEAC (x, y NDC, pixel scales 1/320 and 1/225 in play); vertices are mostly transformed on
  the CPU (identity matrices in the dump). TargetingHud 0x7F5B4298 draws the aim reticles at
  points projected with the scene's camera (the AT-ST's: 32x48 I8, from 0x7F5B52A8).
- Movies: `.vid` files (header "VID1"; VIDH at +0x2C: width, height, frame count at +0x3E),
  streamed by the async loader thread (0x7F205520). A movie is drawn as one textured quad.

## Generated code

`gen/code_*.cpp` holds every function as `void f_XXXXXXXX(Ctx& c)`, each instruction after a
`// ADDR: HEX` comment; hooked functions keep their body as `f_XXXXXXXX_orig`. To find the
function holding an address, grep its comment and take the last `^void f_` above it.
- Loops that sleep (hooks.txt `nopoll`, from Red Two's freeze after Strike at the Core): Red Two's
  game waits for its frames in flight with interrupts on, `OSSleepThread; if (frames > 0) goto`,
  and an interrupt taken at the back-edge woke nobody. Rebel Strike has no such loop (checked
  November 26): OSSleepThread (0x800269E8) is called only by the SDK - OSSendMessage,
  OSReceiveMessage, OSJamMessage, OSLockMutex, 0x80025860, 0x8002A20C, 0x8002A2DC, 0x8002C5E4,
  0x800374F0 - each with interrupts off around its loop, so no loop needs listing.
- Indirectly called functions (callbacks) can be hooked without regenerating: `replaceFn` in
  `hleInit` (hle_game_glre64.cpp) swaps the table entry (the loader's read callback 0x7F3E80A0).
