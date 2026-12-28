<div align="center">

# rebelstrike-nx

**Star Wars Rogue Squadron III: Rebel Strike (GameCube, 2003) running natively on the Nintendo Switch.**

The game's own code, translated from PowerPC to C++ ahead of time and compiled for the Switch.
No CPU is emulated; the GameCube's system, sound and graphics are rebuilt around that code.

![Switch](https://img.shields.io/badge/Nintendo%20Switch-homebrew-E60012?logo=nintendoswitch&logoColor=white)
![deko3d](https://img.shields.io/badge/graphics-deko3d-5586A4)
![Status](https://img.shields.io/badge/status-early%2C%20playable-yellow)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)

<img src="docs/images/yavin.webp" alt="An X-wing flying towards the temple on Yavin, at 50 frames per second" width="640">

[Status](#status) · [Performance](#performance) · [Build it](#build-it) · [Install](#install-on-the-switch) · [Controls](#controls) · [Settings](#settings) · [Credits](#credits)

</div>

> [!IMPORTANT]
> **No game data is included, and no ready-made `.nro` either.** An `.nro` holds code made from the game, so you
> build it from your own GameCube disc. Please don't ask for game files or built files in the issues.

| Choosing a mission | The X-wing | Over Ralltiir |
|:---:|:---:|:---:|
| ![Mission selection screen, in French](docs/images/mission-select.webp) | ![The X-wing in its hangar](docs/images/x-wing.webp) | ![Flying over the plains of Ralltiir](docs/images/ralltiir.webp) |

All pictures are captures from the console, frame counter included, from before the 16:9 view: they are stretched.

Looking for the game before this one, Rogue Leader? digdat0's
[RogueLeaderNX](https://github.com/digdat0/RogueLeaderNX) runs it on the Switch, and this port is built on its Switch code.

## Status

| | |
|---|---|
| Title, menus, movies | ✅ |
| Revenge of the Empire, the first mission | ✅ played to its end on the console |
| The other nineteen single-player missions | ✅ each played on the console for half a minute or more by a script, [with its frame rate](docs/CONSOLE_RUNS.md); their ends not reached there |
| Co-op (13 missions) and versus (23 arenas), split screen | ✅ each played on the console for half a minute or more by a script, [with its frame rate](docs/CONSOLE_RUNS.md); none played to its end there. A second controller tried with virtual ones only |
| True 16:9 at 720 lines, or 4:3 with bars | ✅ both on the console, and from one to the other during the game |
| Saves: create, load after a restart | ✅ |
| Text and voices in French | ✅ |
| Text in German, Spanish or Italian | ✅ looked at on the console: title, options, mission selection, messages of a mission and pause menu. Of the 948 texts read, out of 1,037, none is missing; in Spanish the disc itself left two in English. In the Heroes list the ranks lose their accented letters, on Linux too |
| Sound | 🟡 heard on the console, with cuts in the slow battles. On 26 December their cause was fixed and the decoder of the music and voices replaced; a program found its output identical to the old one's, nobody has listened to it yet |
| Docked mode | ❔ not tried. The port always gives the Switch a 720p picture |

Known problems:

- **Below 30 fps the game slows down** instead of skipping: at 20 fps it runs at about two thirds of its speed. Above 30
  fps it keeps its real speed.
- Two single-player missions stay under 30 fps for much of the time, so in slow motion: Triumph of the Rebellion, at 21 to 26 all
  along, and the battle in Defenders of Ralltiir, down to 17. In 4:3 at 480 lines the lowest second of Defenders is 24.
- With two players the heaviest scenes stay under 30 fps for much of the time, so in slow motion: Hoth, the Imperial Academy and
  Strike at the Core in co-op; the walkers on Endor, both races on bikes and Hoth's two ground arenas in versus.
- 16:9 shows more of the world, so it costs more: 14 % more draws a frame over Ralltiir on Linux. Two players cost more still, up to
  13,800 draws a frame against 10,200 in the heaviest single-player flight measured. The menu can go back to 4:3 and to 480 lines.
- The first visit to a mission can run at 10 to 25 fps while the Switch compiles its shaders, with parts of the scenery
  missing until they are ready. They are kept on the SD
  card, so the next visits are not affected. A [shader pack](#4-optional-the-shader-pack) makes part of them ahead.
- The game stands still when the SD card does. Twice in some fifty runs a card stopped answering, for 16 seconds and for a
  minute and a half. The game goes on afterwards; it used to stop on an error screen.
- The first start after copying large files to the SD card takes much longer than the next ones: each read from the card
  then takes ten times longer for a while. Nothing in the port was found to cause it.

This port starts from Red Three, a desktop port, and may share its own problems: they are in
[docs/KNOWN_ISSUES.md](docs/KNOWN_ISSUES.md).

## Performance

Measured on a Switch in handheld mode on 28 December 2026, in 16:9 at 720 lines, by scripts, the game started from the HOME menu
with the shader pack in place. [sys-clk](https://github.com/retronx-team/sys-clk), a tool that sets the console's clocks, was at
CPU 1785 MHz; the port itself asks for GPU 460 MHz. **At the console's stock CPU clock the game has not been measured**, and is
certainly slower.

| Average fps | Missions |
|---|---|
| 60 | Raid at Bakura, Death Star Rescue, Flight from Bespin, Fondor Shipyard Assault, Rebel Endurance |
| 50 to 59 | Relics of Geonosis (59), Tatooine Training (58), Escape from Hoth (55), Attack on the Executor (52), Defiance on Dantooine (51), Trials of a Jedi (50) |
| 40 to 49 | Revenge of the Empire (48), Guns of Dubrillion (47), Speeder Bike Pursuit (46), Extraction from Ralltiir (45), Battlefield Hoth (40) |
| 30 to 39 | The Sarlacc Pit (39), Deception at Destrillion (32) |
| under 30 | Defenders of Ralltiir (28), Triumph of the Rebellion (24) |

The lowest second of each, co-op and versus are in [docs/CONSOLE_RUNS.md](docs/CONSOLE_RUNS.md).

Defenders of Ralltiir again, with an earlier script: its flight and its 68 seconds are not those of the table above, so the averages
differ. The four lines are one and the same flight, once each:

| Version, picture | Average fps | Lowest second | Graphics thread, ms a frame |
|---|---|---|---|
| 26 December, 4:3 at 480 lines | 40.5 | 19 | 18.4 |
| 28 December, 4:3 at 480 lines | 45.0 | 24 | 14.6 |
| 28 December, 16:9 at 720 lines (the default) | 37.8 | 19 | 19.1 |
| 28 December, 16:9 at 720 lines, `R2_FIFO_FAST=0` | 32.4 | 15 | 25.0 |

One thread sets the pace: the one that turns the GameCube's graphics commands into the Switch's.

## Build it

You need:

- your **American** GameCube disc of Rebel Strike as an image: `.iso`, `.gcm`, `.rvz` or `.wia`. Its ID is `GLRE64`,
  which the Dolphin emulator shows in the game's properties. The European and Japanese discs do not work;
- Docker, on Linux or macOS, with 10 GB of free space besides the disc image. The build has been made on a Mac with an
  Apple processor, where it takes about ten minutes, and on Linux with a six-core Intel one, where it takes an hour.

### 1. The tools

```sh
git clone https://github.com/thcolin/rebelstrike-nx.git && cd rebelstrike-nx
git submodule update --init extern/aurora

docker build -t rebelstrike-nx switch/docker
run() { docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:$PWD" -w "$PWD" rebelstrike-nx "$@"; }

run bash switch/tools/prepare-refs.sh    # downloads Dawn and SDL, and patches them
run bash switch/build-dawn.sh            # the shader translator
run bash switch/build-sdl.sh             # sound and controllers
```

`run` lasts as long as the terminal: define it again in a new one.

### 2. Translate the game to C++, into `build-switch/gen/`

```sh
cp /path/to/your/disc.rvz game.rvz
run bash switch/tools/gen-game.sh game.rvz
```

For an `.iso`, `.gcm` or `.wia`, write that extension instead of `.rvz` on both lines.

### 3. Compile it for the Switch

```sh
run env RL_NX_DEKO=1 bash switch/build.sh
```

The result is `build-switch/sdcard/switch/RebelStrike-NX/RebelStrike-NX.nro`. The build runs 8 jobs at once; if the
compiler is killed for lack of memory, run it with 4: `run env RL_NX_DEKO=1 bash switch/build.sh 4`.

### 4. Optional: the shader pack

The Switch compiles a shader, a small program for its GPU, the first time a scene needs it. That slows the first visit
to each mission. The pack holds shaders compiled ahead, on your computer, from the list this repository carries. After
step 3:

```sh
run python3 switch/builder/make-shaderpack.py pack
```

This writes `pack/initial_dksh_cache.bin`, to copy to `sdmc:/switch/RebelStrike-NX/cache/deko/` on the SD card; create
that folder if the game has not been started yet. The pack holds 6,940 shaders: those met in every mission, co-op mission
and versus arena flown for a minute or so, not every one they can need. The Switch compiles the others when it meets them.

The list, `config/GLRE64/pipelines.db.xz`, holds render settings only, nothing from the disc. 3,739 of its 9,098 rows come
from Red Three 0.3.2, the rest from flights of this port.

## Install on the Switch

You need custom firmware ([Atmosphère](https://github.com/Atmosphere-NX/Atmosphere)).

1. Copy the `.nro` to the SD card, and your disc image beside it. The image can have any name, as long as it is the only
   one there. The port creates the other folders at its first start:

   ```
   sdmc:/switch/RebelStrike-NX/
   ├── RebelStrike-NX.nro
   ├── game.rvz                      your disc
   ├── cache/deko/
   │   └── initial_dksh_cache.bin    the shader pack, if you built it
   ├── config/settings.cfg           optional, see below
   ├── saves/                        the memory card
   └── logs/log.txt                  the log of the last run
   ```

2. Add the game to the HOME menu with a **forwarder**: a small program that starts a homebrew as if it were a game, with
   all the console's memory and four processor cores. [Sphaira](https://github.com/NaGaa95/sphaira), a homebrew,
   can do it: select `RebelStrike-NX` in its list of homebrew, open the options and choose to install a forwarder. This has
   not been tried with this port, which was tested with a forwarder made on a computer.
3. Start the game from the HOME menu.

Without a forwarder, open the Homebrew Menu by holding **R** while starting any game, and start the port from there. It
then gets three cores and runs slower. From the Album there is not enough memory.

## Controls

| GameCube | Switch |
|---|---|
| A, B, X, Y | A, B, X, Y |
| Control stick, C stick | left stick, right stick |
| L, R | ZL, ZR |
| Z | R |
| D-pad, Start | D-pad, + |

For two players, turn on the second controller before choosing co-op or versus: the game only offers them with two. The
first player is the console in handheld mode, or else the first controller. A player whose controller turns off during a
game keeps his place, but the game does not pause.

A lone Joy-Con is held sideways, rail up. Its four buttons are A on the right, B at the bottom, X at the top and Y on the
left, whatever is printed on them. SL is L, SR is R, pressing the stick is Z, and its − or + is Start.

**−** opens the port's own menu over the game, and closes it. Up and down move, A switches a row:

| Row | Effect |
|---|---|
| FRAME RATE | shows the frame counter, on by default |
| WIDESCREEN | true 16:9, on by default. Off: the game's own 4:3 view, with black bars at the sides |
| 720P PICTURE | the game drawn at 720 lines, on by default. Off: its own 480 lines, less work for the Switch's GPU |
| INVERT FLIGHT | swaps up and down on the stick while flying |
| RUMBLE | vibration, on by default |
| GAME LOGGING | writes more in the log |
| HD TEXTURES | texture packs, as in RogueLeaderNX. Not tried with this game |
| UPDATE | does nothing here: this port publishes no ready-made version |

## Settings

The menu writes `config/settings.cfg`, one `NAME=VALUE` a line. You can add lines of your own, the port keeps them:

| Line | Effect |
|---|---|
| `R2_LANGUAGE=fr` | text and voices in French. `de`, `es` and `it` change the text; the disc only has English and French voices, chosen in the game's Options |
| `R2_FIFO_FAST=0` | the graphics thread's work done the old way, to compare: [what came from RogueLeaderNX 1.0.3](docs/rogueleader-nx-1.0.3.md) |

If something breaks, copy `logs/log.txt` **before starting the game again**, since each start replaces it, and open an
[issue](../../issues) with it.

## How it works

1. The recompiler in `src/recompiler/` reads the game's program and writes its functions as C++ (`build-switch/gen/`,
   never committed). `config/GLRE64/` tells it where the functions are and which ones to replace.
2. The runtime in `src/runtime/` stands in for the GameCube: memory, disc, memory card, sound, controllers, and the
   command stream of its graphics chip.
3. [Aurora](https://github.com/encounter/aurora) turns those graphics commands into modern ones, and `switch/deko/` runs
   them on the Switch's GPU through deko3d.
4. `switch/src/` is what is specific to Horizon, the Switch's system: start-up, threads, disc reads, menu, log.

Steps 1 and 2 come from [Red Three](https://github.com/TypingTurtle/red_three), the desktop port of the same disc, and the
Switch parts from [RogueLeaderNX](https://github.com/digdat0/RogueLeaderNX). This repository joins the two for Rebel Strike
and makes the result fast enough. The largest gains: the game's virtual memory kept in one block instead of looked up
page by page, its busiest functions and its sound decoder rewritten by hand, and the work spread over the console's four
cores.

| Path | What |
|---|---|
| `src/runtime/hle_hot.cpp` | the game's busiest functions, rewritten with the Switch processor's vector instructions (NEON) |
| `src/runtime/vorbis_native.cpp` | the decoder of the music and voices |
| `switch/tools/hot_test.sh`, `vorbis_test.py`, `vm_flat_test.cpp` | check that the rewritten parts give what the game's own code gives |
| `switch/tools/gen-diff.sh` | runs two translations of the game against each other |
| `switch/tools/prof_report.py` | reads the console's sampling profiler (`R2_PROFILE=<seconds>`) |

In [docs/DEBUGGING.md](docs/DEBUGGING.md), the sections "On the Switch" and "Performance on the Switch" are about this
port; the rest is Red Three's own notes. The desktop version is not maintained here: use Red Three, whose README is in
[docs/RED_THREE_README.md](docs/RED_THREE_README.md).

## Credits

- [Red Three](https://github.com/TypingTurtle/red_three) by TypingTurtle, the desktop port of Rebel Strike, and
  [Red Two](https://github.com/gminustwo/red_two) by gminustwo, the recompiler and the runtime it comes from.
- [RogueLeaderNX](https://github.com/digdat0/RogueLeaderNX) by digdat0, the Switch port of Red Two: its Switch code is the
  base of this one.
- [Aurora](https://github.com/encounter/aurora) by encounter, for the graphics.
- [SwitchWaker](https://github.com/centollOS/SwitchWaker), [KartPadNX](https://github.com/KawaiiBunga/KartPadNX) and
  [Melee-NX](https://github.com/KawaiiBunga/Melee-NX), where the deko3d renderer comes from.
- [devkitPro](https://devkitpro.org) for the compiler and libnx, and fincs for
  [deko3d](https://github.com/devkitPro/deko3d) and its shader compiler.

## Legal

This is an unofficial fan project, not affiliated with Lucasfilm, Disney, Factor 5 or Nintendo. Star Wars, Rebel Strike and
their characters belong to their owners. The repository holds no game file and no code generated from the game.

The whole is under the [GPL-3.0](LICENSE), because RogueLeaderNX's Switch code is. What comes from Red Two and Red Three
keeps [its MIT license](LICENSE.red_three), and the renderer [its own](switch/licenses). [THIRD_PARTY.md](THIRD_PARTY.md)
lists everything that goes into the `.nro`.
