# MKit

MKit is a C++23 Motorola 68000 emulation library. Its first machine is the Sega Mega Drive. MKit implements the 68000 interpreter, disassembler, console bus, video processor and PSG. The sound CPU uses ZxKit's Z80 core. The YM2612 uses ymfm. MKit is licensed under GPL-3.0-or-later. [License](LICENSE) · [Full text](COPYING)

## Build and play

The full build uses CMake 3.30 or newer, a C++26 compiler with reflection for MCP++ (tested with GCC 16.2), SDL3 3.2 or newer, Boost.JSON 1.92, libpng, and Python 3 for frontend tests. CMake fetches pinned revisions of ZxKit, ymfm and MCP++. ZxKit supplies its SafeCpp dependency.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

build/mkit-sdl /path/to/cartridge.gen
```

Open a raw, big-endian cartridge image up to 4 MiB. Region selection uses the cartridge header. The player supports both PAL and NTSC timing. The D-pad maps to the arrow keys, A/B/C to Z/X/C, and Start to Enter. A connected SDL gamepad also works. Space pauses, F10 steps one 68000 instruction, F5 resets, and Escape closes the window.

### Debian packages

Install the build dependencies, including `libzxkit-dev` from the ZxKit
Debian build. Run these commands from the MKit checkout. [Build dependencies](debian/control)

```sh
cmake -P debian/fetch-vendor.cmake
dpkg-buildpackage -us -uc -b
```

The first command downloads and verifies the pinned ymfm and MCP++ sources.
The package build uses those sources locally, links the packaged ZxKit library,
and runs the MKit tests. The resulting `libmkit-dev` and `mkit-tools` packages
are written to the parent directory. Install `mkit-tools` for `mkit-sdl`,
`mkit-run`, and `mkit-mcp`. Install `libmkit-dev` for the public headers and
static library. CMake consumers can then use `find_package(MKit 0.1 CONFIG REQUIRED)`
and link `MKit::MKit`.

For a `3.0 (quilt)` source build, provide the upstream archive
`../mkit_0.1.0.orig.tar.xz` and run `dpkg-buildpackage -us -uc -S` after
preparing the pinned sources. The Debian part of the source package carries the
prepared dependencies.

## Core and debugger

`M68000` runs against an `M68kBus`. A machine can map 64 KiB pages of cartridge or RAM directly and implement its memory-mapped devices through the bus callbacks. Word and long accesses preserve the 68000's high-byte-first ordering on both little- and big-endian hosts. Z80 sound RAM uses ZxKit's native memory interface. Each `MegaDrive` owns its hardware and advances synchronously. `SharedMegaDrive` provides SafeCpp guards when a caller shares it between threads. [CPU interface](include/mkit/M68000.h) · [Mega Drive interface](include/mkit/MegaDrive.h)

```sh
build/mkit-run /path/to/cartridge.gen --debug
build/mkit-run /path/to/cartridge.gen --region E --frames 600 --screenshot build/frame.ppm
```

The terminal debugger accepts `regs`, `step [count]`, `run [frames]`, `break address`, `delete address`, `breaks`, `mem address [bytes]`, `dis [address [count]]`, `reset` and `quit`. Numbers accept decimal, `0x` and `$` hexadecimal notation. A breakpoint stops before its instruction. The next run resumes past that hit. Memory inspection and disassembly preserve device state.

A CMake consumer can add MKit as a subdirectory or through FetchContent and link `MKit::MKit`. The library uses C++23. Top-level builds can disable optional targets with `MKIT_BUILD_MCP`, `MKIT_BUILD_SDL`, `MKIT_BUILD_TOOLS` and `MKIT_BUILD_TESTS`. To use a local ZxKit checkout, pass `-DFETCHCONTENT_SOURCE_DIR_ZXKIT=/absolute/path/to/zxkit` at configure time. MKit consumes ZxKit's existing `ZX::Kit` target and its public CPU, clock and MMU interfaces. [ZxKit](https://github.com/bog-dan-ro/ZxKit) · [SafeCpp](https://github.com/bog-dan-ro/safecpp) · [ymfm](https://github.com/aaronsgiles/ymfm)

## MCP

Launch `build/mkit-mcp` as a stdio MCP server. Each process controls one Mega Drive. Supply a cartridge path at launch or call `loadRom`. A successful load replaces the machine. A failed load preserves the current one. The server accepts the initialize handshake used by ZxKit clients and native MCP++ requests. [MCP++](https://github.com/bog-dan-ro/MCPpp)

Run `build/mkit-mcp --list-tools` to inspect the argument schemas. The machine advances only when a tool requests execution.

| Task | Tools |
| --- | --- |
| Inspect the 68000 | `registers`, `disassemble`, `stepInstructions`, `traceInstructions`, `setBreakpoint` |
| Drive the machine | `loadRom`, `reset`, `runFrames`, `setButton`, `pressButtons`, `setControllerButton` |
| Inspect data | `readMemory`, `writeRam`, `listMemoryRegions`, `readRegion`, `findBytes` |
| Inspect video and sound | `videoState`, `listSprites`, `captureScreen`, `captureAudio` |

`readRegion` returns hex from physical cartridge ROM, 68000 work RAM, Z80 RAM, VRAM, CRAM or VSRAM. CRAM and VSRAM use big-endian byte order. For example, at a gameplay frame, call `videoState` for the plane bases and dimensions, then `readRegion("vram", 0, 65536)` for the tiles and name tables. `listSprites` gives signed screen coordinates, tile numbers, palette, dimensions, flips and priority in hardware link order. These reads preserve the VDP port address and status latches.

`pressButtons("left+b", 3)` holds a chord until the frame budget or a breakpoint, then restores the previous buttons. For two players, set each pad with `setControllerButton` before advancing. `runFrames` and `pressButtons` return the number of complete frames advanced. `captureScreen` returns a PNG. `captureAudio` returns the last completed frame of interleaved stereo PCM and its sampling rate.

## Verification

CTest generates its own test cartridge. It exercises byte lanes on both CPUs, page crossings, exceptions, interrupts, Z80 bus arbitration, VDP transfers, controller input, audio, debugger stops, the SDL3 player and the stdio MCP protocol.

The optional instruction audit reads the upstream v1 binary vectors and checks the 68000's registers, listed memory bytes and total cycles after each instruction. The corpus contains 317,500 cases across 127 files. The audit covers architectural results and instruction duration. Individual bus transactions and prefetch queue contents are outside that comparison. [SingleStepTests/m68000](https://github.com/SingleStepTests/m68000)

```sh
cmake --build build --target mkit-vectors
build/mkit-vectors /path/to/SingleStepTests-m68000/v1
```

Both supplied cartridges were also exercised through controller input into gameplay. For a reproducible CPU comparison, give both emulators the same cartridge, explicit region and frame count. The benchmark runs each emulator once to warm the filesystem, alternates execution order, and reports median user plus system CPU seconds. MKit renders video and generates stereo sound during headless runs. The SDL window and audio device are outside this measurement.

```sh
python3 tools/benchmark.py /path/to/cartridge.gen --region E --frames 3600 --repeats 5
```

On a Ryzen 7 5800H with GCC 16.2 and Debian BlastEm 0.6.3.4-3+b1, both processes were pinned to the same logical CPU. The portable Release build produced these median CPU times for 3,600 frames from reset without controller input.

| Cartridge | Region | MKit | BlastEm | CPU time saved |
| --- | --- | ---: | ---: | ---: |
| Fantastic Dizzy | Europe | 1.329 s | 1.561 s | 14.9% |
| TEDC extended demo | US | 1.536 s | 1.656 s | 7.3% |

Before scanline caching, `perf` attributed about a third of each game's CPU samples to tile-plane drawing. MKit now reuses a scanline when its inputs are unchanged and recolors it when only the palette changes. The portable bus loads use fixed-size `memcpy` and `std::byteswap`. GCC emits `MOVBE` for a suitable x86 target, and forcing that instruction changed whole-game CPU time by about 1% or less in these runs.

## Hardware coverage

The console supports linear cartridges, 64 KiB of mirrored work RAM, the Z80 bus request/reset lines and bank window, three-button input, YM2612 and PSG output, scroll planes A/B, window and sprite composition, VDP memory transfers and DMA, and horizontal and vertical interrupts. Rendering is scanline-based. DMA transfers currently complete immediately, and the VDP FIFO, sub-scanline raster effects, interlaced output and shadow/highlight modes still have accuracy gaps. Cartridge SRAM and special mappers are outside the initial machine. [Sega Genesis software manual](https://nemesis.hacking-cult.org/MegaDrive/Documentation/GenesisSoftwareManual.pdf) · [Motorola programmer's reference](https://www.nxp.com.cn/docs/en/reference-manual/M68000PRM.pdf)
