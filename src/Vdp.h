// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "mkit/MegaDrive.h"
#include <array>

namespace zxkit {
class StateWriter;
class StateReader;
} // namespace zxkit

namespace mkit {
class Vdp
{
public:
    explicit Vdp(M68kBus &bus) : bus_(bus) { }
    void reset(bool pal);
    void control(uint16_t value);
    void data(uint16_t value);
    uint16_t readData();
    uint16_t peekData() const;
    uint16_t status(unsigned line, unsigned tick) const;
    uint16_t readStatus(unsigned line, unsigned tick);
    uint16_t counter(unsigned line, unsigned tick) const;
    void beginLine(unsigned line);
    void render(unsigned line);
    void acknowledge(unsigned level);
    unsigned irq() const;
    VideoState videoState(unsigned scanline, unsigned tick) const;
    std::vector<VideoSprite> videoSprites() const;
    std::span<const uint8_t> vram() const
    {
        return vram_;
    }
    std::span<const uint16_t> cram() const
    {
        return cram_;
    }
    std::span<const uint16_t> vsram() const
    {
        return std::span(vsram_).first<40>();
    }
    unsigned width() const
    {
        return regs_[12] & 1 ? 320 : 256;
    }
    unsigned height() const
    {
        return regs_[1] & 8 ? 240 : 224;
    }
    std::array<uint32_t, 320 * 240> pixels{};
    void saveState(zxkit::StateWriter &writer) const;
    void loadState(zxkit::StateReader &reader);

private:
    void transfer(uint16_t value);
    void dma();
    void vramByte(uint16_t address, uint8_t value);
    uint16_t word(uint16_t address) const;
    unsigned planeBase(unsigned index, bool window) const;
    unsigned spriteBase() const;
    unsigned planeSize(unsigned bits) const;
    void plane(uint8_t *line, unsigned y, unsigned start, unsigned end, unsigned planeIndex,
               bool window);
    void sprites(uint8_t *line, unsigned y);
    struct CachedLine
    {
        std::array<uint8_t, 320> colors{};
        uint64_t graphics{}, palette{};
        bool collision{}, overflow{};
    };
    std::array<CachedLine, 240> cache_{};
    uint64_t graphicsVersion_{ 1 }, paletteVersion_{ 1 };
    std::array<uint8_t, 65536> vram_{};
    std::array<uint16_t, 64> cram_{}, vsram_{};
    std::array<uint32_t, 64> palette_{};
    std::array<uint8_t, 32> regs_{};
    M68kBus &bus_;
    uint16_t address_{};
    uint8_t code_{}, hintCount_{};
    bool second_{}, fillPending_{}, vint_{}, hint_{}, collision_{}, overflow_{}, odd_{}, pal_{};
};
} // namespace mkit
