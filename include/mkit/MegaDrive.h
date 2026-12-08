// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "M68000.h"
#include <filesystem>
#include <memory>
#include <set>
#include <span>
#include <vector>

namespace mkit {
enum class Region { Auto, Japan, USA, Europe };
enum class Button { Up, Down, Left, Right, A, B, C, Start };
enum class MemoryRegion { Cartridge, WorkRam, Z80Ram, Vram, Cram, Vsram };

struct VideoState
{
    std::array<uint8_t, 32> registers;
    unsigned planeA, planeB, window, sprites, horizontalScroll;
    unsigned columns, rows, windowColumns, scanline, tick;
};

struct VideoSprite
{
    unsigned index, link, tile, palette, columns, rows;
    int x, y;
    bool flipX, flipY, priority;
};

// The largest cartridge file the constructors take: a 4 MiB ROM inside a copier header or ZIP.
inline constexpr size_t cartridgeFileLimit = 8 * 1024 * 1024;

class MegaDrive
{
public:
    // A cartridge is a raw ROM, a byte-swapped ROM, a copier dump with a 512-byte header
    // (Super Magic Drive interleaved or plain), or a ZIP holding one of those; the largest file
    // in the archive is used.
    explicit MegaDrive(std::vector<uint8_t> cartridge, Region region = Region::Auto);
    explicit MegaDrive(const std::filesystem::path &cartridge, Region region = Region::Auto);
    ~MegaDrive();

    void reset();
    void step();
    // Returns false on an execution breakpoint. The next run resumes past that hit.
    bool runFrame();
    void setButton(Button button, bool pressed, unsigned port = 1);
    void addBreakpoint(uint32_t address);
    void removeBreakpoint(uint32_t address);
    const std::set<uint32_t> &breakpoints() const;
    M68kRegisters registers() const;
    uint16_t z80Pc() const;
    uint8_t peek(uint32_t address) const;
    // Physical bytes in device order, independent of bus arbitration and port latches.
    size_t regionSize(MemoryRegion region) const;
    std::vector<uint8_t> readRegion(MemoryRegion region, size_t offset, size_t length) const;
    VideoState videoState() const;
    std::vector<VideoSprite> videoSprites() const;
    uint8_t buttons(unsigned port = 1) const;
    void pokeRam(uint32_t address, uint8_t value);
    Instruction disassemble(uint32_t address) const;
    // Complete machine state, bound to this cartridge and region. Controller buttons are host
    // input and are not part of it. loadSnapshot throws and leaves the machine untouched when the
    // data is truncated, corrupt, or from another cartridge.
    std::vector<uint8_t> saveSnapshot();
    void loadSnapshot(std::span<const uint8_t> snapshot);

    uint64_t frames() const;
    uint64_t cycles() const;
    Region region() const;
    double frameRate() const;
    unsigned width() const;
    unsigned height() const;
    // Packed 0xFFRRGGBB values, 320 pixels per row on every host.
    std::span<const uint32_t> pixels() const;
    // Native int16_t, interleaved left/right, for the last completed frame.
    std::span<const int16_t> audio() const;
    unsigned sampleRate() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace mkit
