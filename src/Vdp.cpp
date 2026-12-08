// SPDX-License-Identifier: GPL-3.0-or-later
#include "Vdp.h"
#include "Endian.h"
#include <zxkit/core/StateStream.h>
#include <algorithm>

namespace mkit {
void Vdp::reset(bool pal)
{
    vram_.fill(0);
    cram_.fill(0);
    vsram_.fill(0);
    regs_.fill(0);
    palette_.fill(0xff000000);
    pixels.fill(0xff000000);
    address_ = code_ = hintCount_ = 0;
    second_ = fillPending_ = vint_ = hint_ = collision_ = overflow_ = odd_ = false;
    ++graphicsVersion_;
    ++paletteVersion_;
    pal_ = pal;
}
void Vdp::saveState(zxkit::StateWriter &w) const
{
    w.writeBytes(vram_);
    for (auto v : cram_)
        w.write(v);
    for (auto v : vsram_)
        w.write(v);
    for (auto v : palette_)
        w.write(v);
    w.writeBytes(regs_);
    for (auto v : pixels)
        w.write(v);
    w.write(address_);
    w.write(code_);
    w.write(hintCount_);
    for (bool v : { second_, fillPending_, vint_, hint_, collision_, overflow_, odd_ })
        w.writeBool(v);
}
void Vdp::loadState(zxkit::StateReader &r)
{
    r.readBytes(vram_);
    for (auto &v : cram_)
        v = r.read<uint16_t>();
    for (auto &v : vsram_)
        v = r.read<uint16_t>();
    for (auto &v : palette_)
        v = r.read<uint32_t>();
    r.readBytes(regs_);
    for (auto &v : pixels)
        v = r.read<uint32_t>();
    address_ = r.read<uint16_t>();
    code_ = r.read<uint8_t>();
    hintCount_ = r.read<uint8_t>();
    for (bool *v : { &second_, &fillPending_, &vint_, &hint_, &collision_, &overflow_, &odd_ })
        *v = r.readBool();
    // Cached scanlines were rendered from the previous contents.
    ++graphicsVersion_;
    ++paletteVersion_;
}
uint16_t Vdp::word(uint16_t a) const
{
    return detail::readBig<uint16_t>(vram_.data() + a);
}
void Vdp::control(uint16_t v)
{
    if (!second_) {
        if ((v & 0xc000) == 0x8000) {
            unsigned reg = (v >> 8) & 31;
            constexpr unsigned displayRegs = 0x73bbf; // display, table bases, scroll and window
            if ((displayRegs & (1u << reg)) && regs_[reg] != uint8_t(v))
                ++graphicsVersion_;
            regs_[reg] = uint8_t(v);
            code_ = 0;
            return;
        }
        address_ = (address_ & 0xc000) | (v & 0x3fff);
        code_ = (code_ & 0x3c) | (v >> 14);
        second_ = true;
    } else {
        address_ = (address_ & 0x3fff) | ((v & 3) << 14);
        code_ = (code_ & 3) | ((v >> 2) & 0x3c);
        second_ = false;
        if ((code_ & 32) && (regs_[1] & 0x10))
            dma();
    }
}
void Vdp::vramByte(uint16_t address, uint8_t value)
{
    if (vram_[address] != value) {
        vram_[address] = value;
        ++graphicsVersion_;
    }
}
void Vdp::transfer(uint16_t v)
{
    switch (code_ & 15) {
    case 1:
        vramByte(address_, v >> 8);
        vramByte(address_ ^ 1, v);
        break;
    case 3: {
        unsigned n = (address_ >> 1) & 63;
        if (cram_[n] == (v & 0x0eee))
            break;
        ++paletteVersion_;
        cram_[n] = v & 0x0eee;
        auto channel = [](unsigned c) { return ((c & 7) * 255 + 3) / 7; };
        palette_[n] = 0xff000000 | channel(v >> 1) << 16 | channel(v >> 5) << 8 | channel(v >> 9);
        break;
    }
    case 5:
        if ((address_ & 127) < 80 && vsram_[(address_ >> 1) & 63] != (v & 0x7ff)) {
            vsram_[(address_ >> 1) & 63] = v & 0x7ff;
            ++graphicsVersion_;
        }
        break;
    }
    address_ += regs_[15];
}
void Vdp::data(uint16_t v)
{
    second_ = false;
    transfer(v);
    if (fillPending_) {
        unsigned count = regs_[19] | unsigned(regs_[20]) << 8;
        if (!count)
            count = 65536;
        for (unsigned i = 0; i < count; ++i) {
            if ((code_ & 15) == 1) {
                vramByte(address_ ^ 1, v >> 8);
                address_ += regs_[15];
            } else
                transfer(v);
        }
        regs_[19] = regs_[20] = 0;
        fillPending_ = false;
    }
}
void Vdp::dma()
{
    unsigned type = regs_[23] >> 6;
    if (type == 2) {
        fillPending_ = true;
        return;
    }
    unsigned count = regs_[19] | unsigned(regs_[20]) << 8;
    if (!count)
        count = 65536;
    uint16_t source = regs_[21] | unsigned(regs_[22]) << 8;
    uint32_t bank = uint32_t(regs_[23] & 127) << 17;
    for (unsigned i = 0; i < count; ++i, ++source) {
        if (type == 3) {
            vramByte(address_ ^ 1, vram_[source ^ 1]);
            address_ += regs_[15];
        } else
            transfer(bus_.read16(bank | uint32_t(source) << 1));
    }
    regs_[19] = regs_[20] = 0;
    regs_[21] = source;
    regs_[22] = source >> 8;
}
uint16_t Vdp::peekData() const
{
    switch (code_ & 15) {
    case 0:
        return word(address_ & 0xfffe);
    case 4:
        return vsram_[(address_ >> 1) & 63];
    case 8:
        return cram_[(address_ >> 1) & 63];
    default:
        return 0;
    }
}
uint16_t Vdp::readData()
{
    second_ = false;
    auto v = peekData();
    address_ += regs_[15];
    return v;
}
uint16_t Vdp::status(unsigned line, unsigned tick) const
{
    return 0x3400 | 0x0200 | (vint_ ? 128 : 0) | (overflow_ ? 64 : 0) | (collision_ ? 32 : 0)
            | (odd_ && (regs_[12] & 2) ? 16 : 0) | (line >= height() || !(regs_[1] & 0x40) ? 8 : 0)
            | (tick >= 2560 ? 4 : 0) | pal_;
}
uint16_t Vdp::readStatus(unsigned line, unsigned tick)
{
    auto value = status(line, tick);
    second_ = false;
    collision_ = overflow_ = false;
    return value;
}
uint16_t Vdp::counter(unsigned line, unsigned tick) const
{
    if (pal_ && line > (height() == 240 ? 266u : 258u))
        line -= 57;
    else if (!pal_ && height() == 224 && line > 234)
        line -= 6;
    unsigned h = width() == 320 ? tick * 211 / 3420 : tick / 20;
    if (width() == 320 && h >= 0xb7)
        h += 45;
    if (width() == 256 && h >= 0x94)
        h += 85;
    return uint16_t((uint8_t(line) << 8) | uint8_t(h));
}
void Vdp::beginLine(unsigned y)
{
    if (y == 0)
        odd_ = !odd_;
    if (y == height())
        vint_ = true;
    if (y > height())
        hintCount_ = regs_[10];
    else if (hintCount_-- == 0) {
        hintCount_ = regs_[10];
        hint_ = true;
    }
}
unsigned Vdp::irq() const
{
    return vint_ && (regs_[1] & 32) ? 6 : hint_ && (regs_[0] & 16) ? 4 : 0;
}
void Vdp::acknowledge(unsigned level)
{
    if (level == 6)
        vint_ = false;
    if (level == 4)
        hint_ = false;
}

unsigned Vdp::planeBase(unsigned index, bool window) const
{
    if (window)
        return (regs_[3] & (width() == 320 ? 0x3c : 0x3e)) << 10;
    return index == 0 ? (regs_[2] & 0x38) << 10 : (regs_[4] & 7) << 13;
}
unsigned Vdp::planeSize(unsigned bits) const
{
    constexpr unsigned sizes[] = { 32, 64, 32, 128 };
    return sizes[bits & 3];
}
unsigned Vdp::spriteBase() const
{
    return (regs_[5] & (width() == 320 ? 0x7e : 0x7f)) << 9;
}
VideoState Vdp::videoState(unsigned scanline, unsigned tick) const
{
    return { regs_,
             planeBase(0, false),
             planeBase(1, false),
             planeBase(0, true),
             spriteBase(),
             unsigned(regs_[13] & 63) << 10,
             planeSize(regs_[16]),
             planeSize(regs_[16] >> 4),
             width() == 320 ? 64u : 32u,
             scanline,
             tick };
}
std::vector<VideoSprite> Vdp::videoSprites() const
{
    const unsigned base = spriteBase(), limit = width() == 320 ? 80 : 64;
    std::array<bool, 80> seen{};
    std::vector<VideoSprite> result;
    for (unsigned index = 0; index < limit && !seen[index];) {
        seen[index] = true;
        const uint16_t address = base + index * 8;
        const unsigned size = word(address + 2), link = size & 127, attr = word(address + 4);
        result.push_back({ index, link, attr & 2047, (attr >> 13) & 3, 1 + ((size >> 10) & 3),
                           1 + ((size >> 8) & 3), int(word(address + 6) & 511) - 128,
                           int(word(address) & 511) - 128, bool(attr & 0x800), bool(attr & 0x1000),
                           bool(attr & 0x8000) });
        if (!link)
            break;
        index = link;
    }
    return result;
}
void Vdp::plane(uint8_t *line, unsigned y, unsigned start, unsigned end, unsigned planeIndex,
                bool window)
{
    bool h40 = width() == 320;
    unsigned columns = window ? (h40 ? 64 : 32) : planeSize(regs_[16]);
    unsigned rows = planeSize(regs_[16] >> 4);
    unsigned base = planeBase(planeIndex, window);
    unsigned mode = regs_[11] & 3;
    unsigned scrollRow = mode == 3 ? y : mode == 2 ? (y & ~7u) : mode == 1 ? (y & 7) : 0;
    unsigned hscroll = window ? 0 : word(((regs_[13] & 63) << 10) + scrollRow * 4 + planeIndex * 2);
    bool vColumns = !window && (regs_[11] & 4);
    unsigned x = start;
    while (x < end) {
        unsigned sx = x - hscroll;
        unsigned sy = y + (window ? 0 : vsram_[planeIndex + (vColumns ? (x / 16) * 2 : 0)]);
        auto attr =
                word(base + 2 * (((sy / 8) & (rows - 1)) * columns + ((sx / 8) & (columns - 1))));
        unsigned row = (sy & 7) ^ ((attr & 0x1000) ? 7 : 0);
        uint16_t pattern = ((attr & 0x7ff) << 5) | (row << 2);
        unsigned prefix = ((attr >> 9) & 48) | ((attr >> 8) & 128);
        unsigned part = sx & 7;
        unsigned count = std::min(end - x, 8 - part);
        if (vColumns)
            count = std::min(count, 16 - (x & 15));
        unsigned flip = attr & 0x0800 ? 7 : 0;
        for (unsigned i = 0; i < count; ++i) {
            unsigned dot = (part + i) ^ flip;
            unsigned byte = vram_[pattern + dot / 2];
            unsigned color = (dot & 1) ? byte & 15 : byte >> 4;
            if (color && (planeIndex == 1 || (prefix & 128) || !(line[x + i] & 128)))
                line[x + i] = prefix | color;
        }
        x += count;
    }
}
void Vdp::sprites(uint8_t *line, unsigned y)
{
    bool h40 = width() == 320;
    unsigned base = spriteBase();
    unsigned limit = h40 ? 80 : 64, onLine = 0, dots = 0, index = 0;
    std::array<bool, 320> occupied{};
    bool haveX = false;
    for (unsigned visited = 0; visited < limit && index < limit; ++visited) {
        uint16_t addr = base + index * 8;
        unsigned sy = word(addr) & 0x1ff;
        auto link = word(addr + 2);
        unsigned tall = ((link >> 8) & 3) + 1, wide = ((link >> 10) & 3) + 1;
        unsigned row = y + 128 - sy;
        if (row < tall * 8) {
            if (++onLine > (h40 ? 20u : 16u)) {
                overflow_ = true;
                break;
            }
            auto attr = word(addr + 4);
            unsigned rawX = word(addr + 6) & 0x1ff;
            if (!rawX && haveX)
                break;
            haveX |= rawX != 0;
            if (attr & 0x1000)
                row = tall * 8 - 1 - row;
            unsigned prefix = (attr >> 9) & 48;
            for (unsigned col = 0; col < wide * 8 && dots < width(); ++col, ++dots) {
                unsigned x = rawX + col - 128;
                if (x >= width())
                    continue;
                unsigned sx = (attr & 0x0800) ? wide * 8 - 1 - col : col;
                unsigned tile = (attr & 0x7ff) + (sx / 8) * tall + row / 8;
                unsigned byte = vram_[uint16_t(tile * 32 + (row & 7) * 4 + (sx & 7) / 2)];
                unsigned color = (sx & 1) ? byte & 15 : byte >> 4;
                if (!color)
                    continue;
                if (occupied[x]) {
                    collision_ = true;
                    continue;
                }
                occupied[x] = true;
                if ((attr & 0x8000) || !(line[x] & 128))
                    line[x] = prefix | color;
            }
            if (dots >= width())
                break;
        }
        index = link & 127;
        if (!index)
            break;
    }
}
void Vdp::render(unsigned y)
{
    if (y >= height())
        return;
    auto *out = pixels.data() + y * 320;
    unsigned background = regs_[7] & 63;
    auto &cached = cache_[y];
    auto &line = cached.colors;
    if (cached.graphics == graphicsVersion_) {
        collision_ |= cached.collision;
        overflow_ |= cached.overflow;
        if (cached.palette == paletteVersion_)
            return;
    } else {
        cached.graphics = graphicsVersion_;
        const bool oldCollision = collision_, oldOverflow = overflow_;
        collision_ = overflow_ = false;
        std::fill_n(line.begin(), width(), background);
        if (regs_[1] & 0x40) {
            plane(line.data(), y, 0, width(), 1, false);
            unsigned wy = (regs_[18] & 31) * 8, wx = std::min(width(), (regs_[17] & 31) * 16u);
            bool full = (regs_[18] & 0x80) ? y >= wy : y < wy;
            if (full)
                plane(line.data(), y, 0, width(), 0, true);
            else {
                bool right = regs_[17] & 0x80;
                plane(line.data(), y, 0, wx, 0, !right);
                plane(line.data(), y, wx, width(), 0, right);
            }
            sprites(line.data(), y);
            if (regs_[0] & 0x20)
                std::fill_n(line.begin(), 8, background);
        }
        cached.collision = collision_;
        cached.overflow = overflow_;
        collision_ |= oldCollision;
        overflow_ |= oldOverflow;
    }
    cached.palette = paletteVersion_;
    for (unsigned x = 0; x < width(); ++x)
        out[x] = palette_[line[x] & 63];
}
} // namespace mkit
