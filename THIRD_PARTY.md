# Third-party software

This repository holds sources only. The `.nro` is built by each player from their own copy of the game, with the
components below in it. An `.nro` also holds the game's code, so it must not be shared.

## Code this port starts from

| Project | What comes from it | License text |
|---|---|---|
| [Red Three](https://github.com/TypingTurtle/red_three) by TypingTurtle, commit `ecd5b92`, itself made from [Red Two](https://github.com/gminustwo/red_two) by gminustwo | The recompiler (`src/recompiler/`), the runtime (`src/runtime/`), `config/`, `patches/aurora/`, `tools/`, `android/`, `res/`, and the documents about them. It was imported in one commit; its own history is in its repository. Later fixes come from its release 0.3.2 (`8e4bf49`), each commit naming the one it takes, and so do 3,739 rows of the pipeline list `config/GLRE64/pipelines.db.xz` | MIT, [`LICENSE.red_three`](LICENSE.red_three) |
| [RogueLeaderNX](https://github.com/digdat0/RogueLeaderNX) by digdat0, commit `ef8450d` | The Switch code (`switch/`) and the changes it needs in `src/`, imported in one commit. Later changes come from its v1.0.3, one commit each: [docs/rogueleader-nx-1.0.3.md](docs/rogueleader-nx-1.0.3.md) | GPL-3.0 for the Switch code, [`LICENSE`](LICENSE); the parts below keep their own |

Inside `switch/`, RogueLeaderNX itself takes from:

| Project | What comes from it | License text |
|---|---|---|
| [SFA-NX](https://github.com/digdat0/sfa-nx) by digdat0 | `switch/src/` (log, threads, menu, profiler, file access), `switch/builder/`, `switch/cmake/`, `switch/tools/` | GPL-3.0, [`LICENSE.SFA-NX`](switch/licenses/LICENSE.SFA-NX) |
| [SwitchWaker](https://github.com/centollOS/SwitchWaker), through [KartPadNX](https://github.com/KawaiiBunga/KartPadNX) and [Melee-NX](https://github.com/KawaiiBunga/Melee-NX) | `switch/deko/`, the renderer | MIT, [`LICENSE.SwitchWaker`](switch/licenses/LICENSE.SwitchWaker), except the files whose first lines name the MPL-2.0, [`LICENSE.MPL-2.0`](switch/licenses/LICENSE.MPL-2.0). Details in [`switch/deko/THIRD_PARTY.md`](switch/deko/THIRD_PARTY.md) |
| [uam](https://github.com/devkitPro/uam) by fincs | `switch/uam/`, the shader compiler, with the changes listed in [`PATCHES.md`](switch/uam/PATCHES.md) | zlib, and MIT for the files from Mesa, [`switch/uam/LICENSE`](switch/uam/LICENSE) |
| [deko3d](https://github.com/devkitPro/deko3d) by fincs | `switch/third_party/deko3d/`, the graphics library, with the changes listed in [`PATCHES.md`](switch/third_party/deko3d/PATCHES.md) | zlib, [`switch/third_party/deko3d/LICENSE`](switch/third_party/deko3d/LICENSE) |
| [dlmalloc](https://gee.cs.oswego.edu/dl/html/malloc.html) by Doug Lea | `switch/src/dlmalloc/`, the memory allocator | Public domain (CC0) |

This port's own code is under the GPL-3.0 too, and the history shows it: every commit after the two imports.

Comments in the code cite documents by name that are not in this repository: `PERF_HANDOFF`, `PERF_PLAN`,
`SWITCH_PORT.md` and `README.PORT.md`. They are RogueLeaderNX's, and can be read in
[its repository at the imported commit](https://github.com/digdat0/RogueLeaderNX/tree/ef8450d).

## Downloaded and linked into the `.nro`

| Component | Used for | License |
|---|---|---|
| [Aurora](https://github.com/encounter/aurora) by encounter | Turns the GameCube's graphics commands into modern ones | MIT |
| [Dawn and Tint](https://github.com/encounter/dawn) | Translate the shaders | BSD-3-Clause |
| [Abseil](https://github.com/abseil/abseil-cpp) | Used by Dawn | Apache-2.0 |
| [SDL](https://github.com/libsdl-org/SDL) | Sound and controllers | zlib |
| [Dear ImGui](https://github.com/ocornut/imgui), [{fmt}](https://github.com/fmtlib/fmt), [JSON for Modern C++](https://github.com/nlohmann/json) | Used by Aurora | MIT |
| [xxHash](https://github.com/Cyan4973/xxHash) | Recognises textures and palettes | BSD-2-Clause |
| [SQLite](https://sqlite.org) | The list of shaders | Public domain |
| [Tracy](https://github.com/wolfpld/tracy) | Profiling hooks, off | BSD-3-Clause |
| [libnx](https://github.com/switchbrew/libnx) | Nintendo Switch homebrew library | ISC |
| [zlib](https://zlib.net), [Zstandard](https://github.com/facebook/zstd), [bzip2](https://sourceware.org/bzip2/), [libpng](http://www.libpng.org), [libjpeg-turbo](https://libjpeg-turbo.org), [FreeType](https://freetype.org), [HarfBuzz](https://harfbuzz.github.io), [curl](https://curl.se) | Compressed disc images, pictures, fonts, network | Each under its own permissive license, in devkitPro's packages |
| [newlib](https://sourceware.org/newlib/) (devkitA64) | C library | BSD-style, several authors |
| GCC runtime (libstdc++, libgcc; devkitA64) | C++ runtime | GPL-3.0 with the GCC Runtime Library Exception |

None of these is in the repository. Aurora is a git submodule. libnx, the libraries on the line after it, newlib and the
GCC runtime come with [devkitPro](https://devkitpro.org)'s Docker image, and the build downloads the rest.
`extern/rcheevos` is only for Red Three's desktop version; the Switch build does not need it.
