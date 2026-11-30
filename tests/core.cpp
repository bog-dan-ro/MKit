// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include "Vdp.h"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace mkit;
namespace {
void check(bool ok, const char *message)
{
    if (!ok)
        throw std::runtime_error(message);
}
class Bus final : public M68kBus
{
public:
    std::array<uint8_t, 65536> low{}, high{};
    unsigned reads{};
    Bus()
    {
        mapRam(0, low);
        mapRam(1, high);
    }
    uint8_t ioRead8(uint32_t) override
    {
        ++reads;
        return 0xff;
    }
    void ioWrite8(uint32_t, uint8_t) override { }
    uint8_t ioPeek8(uint32_t) const override
    {
        return 0xff;
    }
};
void cpuTest()
{
    Bus b;
    b.write32(0xfffe, 0x01234567);
    check(b.low[0xfffe] == 1 && b.low.back() == 0x23 && b.high[0] == 0x45 && b.high[1] == 0x67,
          "68k big-endian page crossing");
    check(b.read32(0xff00fffe) == 0x01234567, "24-bit bus alias");
    b.write32(0, 0x8000);
    b.write32(4, 0x200);
    b.write32(26 * 4, 0x300);
    b.write16(0x300, 0x4e73); // level 2 autovector, RTE
    b.write32(8 * 4, 0x310);
    b.write32(3 * 4, 0x320);
    b.write16(0x200, 0x707f);
    b.write16(0x202, 0x5200); // MOVEQ #127,D0 / ADDQ.B #1,D0
    b.write16(0x204, 0x4e72);
    b.write16(0x206, 0x2000);
    M68000 cpu(b);
    cpu.reset();
    check(cpu.disassemble(0x202).text == "addq.b #1,d0", "68000 disassembly");
    cpu.step();
    cpu.step();
    check(cpu.registers().d[0] == 0x80 && (cpu.registers().sr & 31) == 10, "arithmetic flags");
    cpu.step();
    cpu.runUntil(100);
    check(cpu.pc() == 0x208 && cpu.registers().stopped && cpu.cycles() == 100, "STOP clock");
    cpu.setInterruptLevel(2);
    cpu.step();
    check(cpu.pc() == 0x300 && b.read16(0x7ffa) == 0x2000 && b.read32(0x7ffc) == 0x208,
          "interrupt stack frame");
    cpu.setInterruptLevel(0);
    cpu.step();
    check(cpu.pc() == 0x208 && cpu.registers().a[7] == 0x8000, "RTE");
    auto r = cpu.registers();
    r.sr = 0;
    r.a[7] = r.usp = 0x9000;
    r.pc = 0x204;
    cpu.setRegisters(r);
    cpu.step();
    check(cpu.pc() == 0x310 && cpu.registers().usp == 0x9000 && cpu.registers().a[7] == 0x7ffa,
          "privilege exception and supervisor stack");
    b.write16(0x220, 0x3010);
    r.pc = 0x220;
    r.a[0] = 0x101;
    cpu.setRegisters(r);
    cpu.step();
    check(cpu.pc() == 0x320 && b.read32(0x8000 - 12) == 0x101,
          "unaligned word address-error frame");
    (void)cpu.disassemble(0x20000);
    check(b.reads == 0, "debugger reads have no I/O side effects");
}
void vdpTest()
{
    Bus b;
    Vdp v(b);
    v.reset(false);
    auto reg = [&](unsigned n, uint8_t value) { v.control(0x8000 | n << 8 | value); };
    auto port = [&](unsigned code, uint16_t a) {
        v.control((code & 3) << 14 | (a & 0x3fff));
        v.control((a >> 14) | (code & 0x3c) << 2);
    };
    reg(1, 0x50);
    reg(15, 2);
    reg(7, 1);
    port(3, 2);
    v.data(0x000e);
    v.render(0);
    check(v.pixels[0] == 0xffff0000, "CRAM backdrop");
    port(3, 2);
    v.data(0x00e0);
    v.render(0);
    check(v.pixels[0] == 0xff00ff00, "cached line sees palette writes");
    port(1, 0x1001);
    v.data(0xabcd);
    port(0, 0x1000);
    check(v.readData() == 0xcdab, "odd VRAM word lanes");
    reg(12, 1);
    reg(2, 0x30);
    reg(5, 0x6c);
    reg(16, 0x31);
    auto tables = v.videoState(7, 11);
    check(tables.planeA == 0xc000 && tables.sprites == 0xd800 && tables.columns == 64
                  && tables.rows == 128 && tables.scanline == 7 && tables.tick == 11,
          "VDP table geometry");
    port(1, 0xd800);
    for (uint16_t word : { 125, 0x0602, 0xd823, 130 })
        v.data(word);
    port(1, 0xd810);
    for (uint16_t word : { 128, 0x0002, 0, 128 })
        v.data(word);
    auto sprites = v.videoSprites();
    check(sprites.size() == 2 && sprites[1].index == 2 && sprites[0].x == 2 && sprites[0].y == -3
                  && sprites[0].columns == 2 && sprites[0].rows == 3 && sprites[0].flipX
                  && sprites[0].flipY && sprites[0].tile == 0x23 && sprites[0].palette == 2
                  && sprites[0].priority,
          "linked sprite decode and cycle termination");
    b.write16(0x200, 0x1234);
    b.write16(0x202, 0x5678);
    reg(19, 2);
    reg(20, 0);
    reg(21, 0);
    reg(22, 1);
    reg(23, 0);
    port(33, 0x3000);
    port(0, 0x3000);
    check(v.readData() == 0x1234 && v.readData() == 0x5678, "68k to VRAM DMA");
    reg(15, 1);
    reg(19, 3);
    reg(23, 0x80);
    port(33, 0x3210);
    v.data(0x7777);
    port(0, 0x3212);
    check(v.readData() == 0x7777, "VRAM fill DMA");
    reg(19, 2);
    reg(21, 0);
    reg(22, 0x30);
    reg(23, 0xc0);
    port(33, 0x3400);
    port(0, 0x3400);
    check(v.readData() == 0x1234, "VRAM copy DMA");
    reg(1, 0x60);
    v.beginLine(224);
    check(v.irq() == 6, "vertical interrupt");
    v.acknowledge(6);
    check(v.irq() == 0, "vertical acknowledge");
}
std::vector<uint8_t> testCartridge()
{
    std::vector<uint8_t> rom(0x8200, 0);
    auto w = [&](unsigned a, unsigned v) {
        rom[a] = v >> 8;
        rom[a + 1] = v;
    };
    auto l = [&](unsigned a, unsigned v) {
        w(a, v >> 16);
        w(a + 2, v);
    };
    l(0, 0xfff000);
    l(4, 0x200);
    std::ranges::copy(std::string_view("Europe"), rom.begin() + 0x1f0);
    rom[0x8123] = 0x5a;
    unsigned pc = 0x200;
    auto emit = [&](unsigned v) {
        w(pc, v);
        pc += 2;
    };
    auto store = [&](unsigned opcode, unsigned v, unsigned addr) {
        emit(opcode);
        emit(v);
        emit(addr >> 16);
        emit(addr);
    };
    store(0x33fc, 0x100, 0xa11100);
    // Store a little-endian word, shift bank 1 into the serial bank register,
    // then copy the cartridge byte at $008123 through the Z80 bank window.
    constexpr auto zprog = std::to_array<uint8_t>({
            0x21, 0x34, 0x12, 0x22, 0x00, 0x01, // LD HL,$1234 / LD ($0100),HL
            0x3e, 0x01, 0x32, 0x00, 0x60, // LD A,1 / LD ($6000),A
            0xaf, 0x06, 0x08, // XOR A / LD B,8
            0x32, 0x00, 0x60, 0x10, 0xfb, // LD ($6000),A / DJNZ loop
            0x3a, 0x23, 0x81, 0x32, 0x02, 0x01, // LD A,($8123) / LD ($0102),A
            0x76 // HALT
    });
    for (unsigned i = 0; i < zprog.size(); ++i)
        store(0x13fc, zprog[i], 0xa00000 + i);
    store(0x33fc, 0x100, 0xa11200);
    store(0x33fc, 0, 0xa11100);
    emit(0x303c);
    emit(500);
    emit(0x51c8);
    emit(0xfffe); // DBF D0,self
    store(0x33fc, 0x100, 0xa11100);
    store(0x13fc, 0x80 | 12, 0xc00011);
    store(0x13fc, 0x08, 0xc00011);
    store(0x13fc, 0x90, 0xc00011);
    store(0x13fc, 0x40, 0xa10009); // TH configured as an output
    store(0x13fc, 0, 0xa10003); // select A/Start
    emit(0x60fe);
    return rom;
}
void machineTest()
{
    MegaDrive md(testCartridge());
    check(md.registers().pc == 0x200 && md.region() == Region::Europe, "reset vectors and region");
    md.addBreakpoint(0x208);
    check(!md.runFrame() && md.registers().pc == 0x208 && md.frames() == 0,
          "break before instruction");
    check(md.runFrame() && md.frames() == 1, "resume from breakpoint across devices");
    check(md.peek(0xa00100) == 0x34 && md.peek(0xa02101) == 0x12,
          "ZxKit executes little-endian Z80 code in mirrored sound RAM");
    check(md.peek(0xa00102) == 0x5a, "Z80 serial bank selects the cartridge window");
    check(md.z80Pc() == 25 || md.z80Pc() == 26, "Z80 reached HALT");
    auto pcm = md.audio();
    check(pcm.size() > 2000 && pcm.size() % 2 == 0
                  && *std::ranges::max_element(pcm) > *std::ranges::min_element(pcm),
          "mixed stereo PSG samples");
    md.setButton(Button::A, true);
    md.setButton(Button::Start, true);
    check(!(md.peek(0xa10003) & 0x30), "active-low controller");
    md.pokeRam(0xff1234, 0xef);
    check(md.peek(0xe01234) == 0xef, "68k work RAM mirror");
    md.reset();
    check(md.peek(0xff1234) == 0 && md.audio().empty() && md.frames() == 0, "cold reset");
    check(!md.runFrame(), "reset preserves debugger breakpoints");
    md.removeBreakpoint(0x208);
    md.runFrame();
    MegaDrive other(testCartridge(), Region::USA);
    other.runFrame();
    check(md.audio().size() > other.audio().size() && other.frameRate() > 59,
          "region clocks and independent machines");
}
} // namespace
int main()
{
    try {
        cpuTest();
        vdpTest();
        machineTest();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
