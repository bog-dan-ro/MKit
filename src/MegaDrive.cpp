// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include "Sound.h"
#include "Vdp.h"
#include <zxkit/cpu/Z80Cpu.h>
#include <algorithm>
#include <bit>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace mkit {
namespace {
constexpr unsigned lineTicks = 3420;
constexpr size_t cartridgeLimit = 4 * 1024 * 1024;
std::vector<uint8_t> readRom(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Cannot open cartridge: " + path.string());
    auto length = file.tellg();
    if (length < 8 || length > std::streamoff(cartridgeLimit))
        throw std::invalid_argument("Expected a raw cartridge between 8 bytes and 4 MiB");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(bytes.data()), length))
        throw std::runtime_error("Could not read entire cartridge");
    return bytes;
}
Region detectRegion(std::span<const uint8_t> rom)
{
    unsigned mask = 0;
    if (rom.size() >= 512) {
        std::array<char, 16> field;
        std::ranges::transform(rom.subspan(0x1f0, 16), field.begin(), [](uint8_t ch) {
            return char(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
        });
        std::string_view code(field.data(), field.size());
        if (code.starts_with("EUR"))
            return Region::Europe;
        if (code.starts_with("JAPAN"))
            return Region::Japan;
        if (code.starts_with("USA"))
            return Region::USA;
        for (char ch : code) {
            if (ch == 'U')
                mask |= 4;
            else if (ch == 'J')
                mask |= 1;
            else if (ch == 'E')
                mask |= 8;
            else if (ch >= '0' && ch <= '9')
                mask |= ch - '0';
            else if (ch >= 'A' && ch <= 'F')
                mask |= ch - 'A' + 10;
        }
    }
    return mask & 4    ? Region::USA
            : mask & 8 ? Region::Europe
            : mask & 1 ? Region::Japan
                       : Region::USA;
}
} // namespace
class MegaDrive::Impl final : public M68kBus
{
public:
    Impl(std::vector<uint8_t> data, Region request)
        : rom(std::move(data)),
          cartridgeBytes(rom.size()),
          cpu(*this),
          vdp(*this),
          zcpu(zclock, mmu, contention, ports, im2)
    {
        if (rom.size() < 8 || rom.size() > cartridgeLimit)
            throw std::invalid_argument("Unsupported cartridge length");
        region = request == Region::Auto ? detectRegion(rom) : request;
        lines = region == Region::Europe ? 313 : 262;
        masterHz = region == Region::Europe ? 53203424 : 53693175;
        rom.resize(std::bit_ceil(std::max(rom.size(), size_t(65536))), 0xff);
        for (unsigned i = 0; i < 64; ++i)
            mapRom(i, std::span(rom).subspan((size_t(i) * 65536) % rom.size()).first<65536>());
        for (unsigned i = 0xe0; i <= 0xff; ++i)
            mapRam(i, ram);
        zbank = mmu.registerBank("Z80 RAM", 8192, true);
        mmu.map8k(0, zbank, 0);
        mmu.map8k(0x2000, zbank, 0);
        for (unsigned slot = 16; slot < 64; ++slot)
            mmu.setCustomSlotHandlers(
                    slot, [this](uint16_t a, uint8_t) { return zread(a); },
                    [this](uint16_t a, uint8_t v) { zwrite(a, v); });
        zxkit::FrameTimings timing;
        timing.baseClockHz = masterHz / 15;
        timing.tstatesPerLine = 228;
        timing.linesPerFrame = lines;
        timing.interruptLength = 228;
        zclock.setTimings(timing);
        reset();
    }
    void reset()
    {
        ram.fill(0);
        std::ranges::fill(mmu.bank(zbank).bytes(), 0);
        zclock.reset();
        im2.reset();
        zcpu.reset();
        zreset = true;
        busreq = false;
        bank = 0;
        buttons.fill(0);
        portData.fill(0x7f);
        portDir.fill(0);
        cpu.reset();
        sound.reset();
        vdp.reset(region == Region::Europe);
        frame = line = 0;
        nextLine = lineTicks;
        hit.reset();
        vdp.beginLine(0);
    }
    uint8_t pad(unsigned port) const
    {
        auto dir = portDir[port], data = portData[port];
        bool th = (data | ~dir) & 0x40;
        unsigned pressed = port < buttons.size() ? buttons[port] : 0;
        unsigned pins = th ? (0x7f ^ ((pressed & 15) | ((pressed >> 1) & 48)))
                           : (0x33 ^ ((pressed & 3) | (pressed & 16) | ((pressed >> 2) & 32)));
        return (data & dir) | (pins & ~dir);
    }
    uint8_t ioRegister(uint32_t a) const
    {
        unsigned reg = (a >> 1) & 15;
        if (!reg)
            return (region == Region::Europe ? 0xc0 : region == Region::USA ? 0x80 : 0) | 0x20;
        if (reg <= 3)
            return pad(reg - 1);
        if (reg <= 6)
            return portDir[reg - 4];
        return 0xff;
    }
    void syncZ80(uint64_t ticks)
    {
        uint64_t target = ticks / 15;
        if (target <= zclock.totalTstates())
            return;
        unsigned delta = static_cast<unsigned>(target - zclock.totalTstates());
        if (zreset || busreq)
            zclock.advance(delta);
        else
            zcpu.runUntil(zclock.frameBaseTstates() + delta);
    }
    uint64_t ztime() const
    {
        return zclock.totalTstates() * 15 / 7;
    }
    uint8_t zread(uint16_t a)
    {
        if (a < 0x6000)
            return sound.readFm(ztime());
        if (a >= 0x8000) {
            uint32_t addr = bank | (a & 0x7fff);
            if ((addr & 0xff0000) != 0xa00000)
                return read8(addr);
        }
        return 0xff;
    }
    void zwrite(uint16_t a, uint8_t value)
    {
        if (a < 0x6000)
            sound.writeFm(a & 3, value, ztime());
        else if ((a & 0xff00) == 0x6000)
            bank = (bank >> 1 & 0x7f8000) | (uint32_t(value & 1) << 23);
        else if ((a & 0xfff9) == 0x7f11)
            sound.writePsg(value, ztime());
        else if (a >= 0x8000) {
            auto addr = bank | (a & 0x7fff);
            if (addr < 0xa00000 || addr >= 0xc00000)
                write8(addr, value);
        }
    }
    bool vdpAddress(uint32_t a) const
    {
        return (a & 0xe700e0) == 0xc00000;
    }
    unsigned tick() const
    {
        uint64_t start = nextLine - lineTicks;
        return unsigned(std::min<uint64_t>(
                lineTicks - 1, cpu.cycles() * 7 >= start ? cpu.cycles() * 7 - start : 0));
    }
    uint16_t vpeek(uint32_t a) const
    {
        switch (a & 0x1c) {
        case 0:
            return vdp.peekData();
        case 4:
            return vdp.status(line, tick());
        case 8:
        case 12:
            return vdp.counter(line, tick());
        default:
            return 0xffff;
        }
    }
    uint16_t vread(uint32_t a)
    {
        switch (a & 0x1c) {
        case 0:
            return vdp.readData();
        case 4:
            return vdp.readStatus(line, tick());
        default:
            return vpeek(a);
        }
    }
    uint8_t ioPeek8(uint32_t a) const override
    {
        if ((a & 0xff0000) == 0xa00000) {
            if ((busreq || zreset) && (a & 0xffff) < 0x4000)
                return mmu.bank(zbank).bytes()[a & 0x1fff];
            return 0xff;
        }
        if ((a & 0xffffe0) == 0xa10000)
            return ioRegister(a);
        if ((a & 0xfffffe) == 0xa11100)
            return !(a & 1) && !busreq;
        if (vdpAddress(a)) {
            uint16_t v = vpeek(a);
            return a & 1 ? uint8_t(v) : uint8_t(v >> 8);
        }
        return 0xff;
    }
    uint8_t ioRead8(uint32_t a) override
    {
        if ((a & 0xff0000) == 0xa00000) {
            if (!(busreq || zreset))
                return 0xff;
            if ((a & 0xffff) >= 0x4000 && (a & 0xffff) < 0x6000)
                return sound.readFm(cpu.cycles());
            if ((a & 0xffff) < 0x8000)
                return mmu.read(uint16_t(a));
            return 0xff;
        }
        if (vdpAddress(a)) {
            auto v = vread(a);
            return a & 1 ? uint8_t(v) : uint8_t(v >> 8);
        }
        return ioPeek8(a);
    }
    uint16_t ioRead16(uint32_t a) override
    {
        if (vdpAddress(a))
            return vread(a);
        if ((a & 0xff0000) == 0xa00000) {
            auto value = ioRead8(a);
            return value * 0x101;
        }
        return M68kBus::ioRead16(a);
    }
    void ioWrite8(uint32_t a, uint8_t v) override
    {
        if ((a & 0xff0000) == 0xa00000) {
            if (busreq || zreset) {
                uint16_t za = a;
                if (za >= 0x4000 && za < 0x6000)
                    sound.writeFm(za & 3, v, cpu.cycles());
                else if (za < 0x8000)
                    mmu.write(za, v);
            }
        } else if (a == 0xa11100) {
            syncZ80(cpu.cycles() * 7);
            busreq = v & 1;
        } else if (a == 0xa11200) {
            syncZ80(cpu.cycles() * 7);
            bool resetLine = !(v & 1);
            if (resetLine && !zreset) {
                zcpu.reset();
                bank = 0;
                sound.resetFm(cpu.cycles());
            }
            zreset = resetLine;
        } else if ((a & 0xffffe0) == 0xa10000 && (a & 1)) {
            unsigned reg = (a >> 1) & 15;
            if (reg >= 1 && reg <= 3)
                portData[reg - 1] = v;
            else if (reg >= 4 && reg <= 6)
                portDir[reg - 4] = v;
        } else if (vdpAddress(a)) {
            if ((a & 0x19) == 0x11)
                sound.writePsg(v, cpu.cycles());
            else if ((a & 0x1c) < 8)
                ioWrite16(a & ~1u, v * 0x101);
        }
    }
    void ioWrite16(uint32_t a, uint16_t v) override
    {
        if (vdpAddress(a)) {
            switch (a & 0x1c) {
            case 0:
                vdp.data(v);
                break;
            case 4:
                vdp.control(v);
                cpu.setInterruptLevel(vdp.irq());
                break;
            case 0x10:
            case 0x14:
                sound.writePsg(v, cpu.cycles());
                break;
            }
        } else if ((a & 0xff0000) == 0xa00000 || a == 0xa11100 || a == 0xa11200)
            ioWrite8(a, v >> 8);
        else
            M68kBus::ioWrite16(a, v);
    }
    unsigned acknowledge(unsigned level) override
    {
        vdp.acknowledge(level);
        cpu.setInterruptLevel(vdp.irq());
        return 24 + level;
    }
    void endLine()
    {
        vdp.render(line);
        syncZ80(nextLine);
        sound.sync(nextLine / 7);
        if (++line == lines) {
            line = 0;
            ++frame;
            sound.finishFrame();
            zclock.beginNewFrame();
        }
        vdp.beginLine(line);
        if (line == vdp.height() && !zreset)
            zcpu.requestInterrupt();
        cpu.setInterruptLevel(vdp.irq());
        nextLine += lineTicks;
    }
    void step()
    {
        hit.reset();
        cpu.step();
        while (cpu.cycles() * 7 >= nextLine)
            endLine();
    }
    bool runFrame()
    {
        auto target = frame + 1;
        while (frame < target) {
            auto deadline = (nextLine + 6) / 7;
            if (breaks.empty())
                cpu.runUntil(deadline);
            else
                while (cpu.cycles() < deadline) {
                    auto pc = cpu.pc() & 0xffffff;
                    if (hit != pc && breaks.contains(pc)) {
                        hit = pc;
                        return false;
                    }
                    hit.reset();
                    cpu.step();
                }
            endLine();
        }
        return true;
    }
    std::vector<uint8_t> rom;
    size_t cartridgeBytes;
    std::array<uint8_t, 65536> ram{};
    M68000 cpu;
    Vdp vdp;
    Sound sound;
    zxkit::Clock zclock;
    zxkit::Mmu mmu;
    zxkit::ContentionModel contention;
    zxkit::IoBus ports;
    zxkit::Im2Controller im2;
    zxkit::Z80Cpu zcpu;
    zxkit::BankId zbank;
    bool zreset{}, busreq{};
    uint32_t bank{};
    std::array<uint8_t, 3> portData{}, portDir{};
    std::array<uint8_t, 2> buttons{};
    Region region;
    unsigned line{}, lines{}, masterHz{};
    uint64_t frame{}, nextLine{};
    std::set<uint32_t> breaks;
    std::optional<uint32_t> hit;
};

MegaDrive::MegaDrive(std::vector<uint8_t> rom, Region region)
    : impl_(std::make_unique<Impl>(std::move(rom), region))
{
}
MegaDrive::MegaDrive(const std::filesystem::path &path, Region region)
    : MegaDrive(readRom(path), region)
{
}
MegaDrive::~MegaDrive() = default;
void MegaDrive::reset()
{
    impl_->reset();
}
void MegaDrive::step()
{
    impl_->step();
}
bool MegaDrive::runFrame()
{
    return impl_->runFrame();
}
void MegaDrive::setButton(Button b, bool pressed, unsigned port)
{
    auto &buttons = impl_->buttons.at(port - 1);
    unsigned mask = 1u << static_cast<unsigned>(b);
    if (pressed)
        buttons |= mask;
    else
        buttons &= ~mask;
}
void MegaDrive::addBreakpoint(uint32_t a)
{
    impl_->breaks.insert(a & 0xffffff);
}
void MegaDrive::removeBreakpoint(uint32_t a)
{
    impl_->breaks.erase(a & 0xffffff);
    impl_->hit.reset();
}
const std::set<uint32_t> &MegaDrive::breakpoints() const
{
    return impl_->breaks;
}
M68kRegisters MegaDrive::registers() const
{
    return impl_->cpu.registers();
}
uint16_t MegaDrive::z80Pc() const
{
    return impl_->zcpu.registers().PC;
}
uint8_t MegaDrive::peek(uint32_t a) const
{
    return impl_->peek8(a);
}
size_t MegaDrive::regionSize(MemoryRegion region) const
{
    switch (region) {
    case MemoryRegion::Cartridge:
        return impl_->cartridgeBytes;
    case MemoryRegion::WorkRam:
        return impl_->ram.size();
    case MemoryRegion::Z80Ram:
        return impl_->mmu.bank(impl_->zbank).bytes().size();
    case MemoryRegion::Vram:
        return impl_->vdp.vram().size();
    case MemoryRegion::Cram:
        return impl_->vdp.cram().size() * 2;
    case MemoryRegion::Vsram:
        return impl_->vdp.vsram().size() * 2;
    }
    throw std::invalid_argument("Unknown memory region");
}
std::vector<uint8_t> MegaDrive::readRegion(MemoryRegion region, size_t offset, size_t length) const
{
    const size_t size = regionSize(region);
    if (offset > size || length > size - offset)
        throw std::out_of_range("Read extends outside the physical memory region");
    std::span<const uint8_t> bytes;
    switch (region) {
    case MemoryRegion::Cartridge:
        bytes = impl_->rom;
        break;
    case MemoryRegion::WorkRam:
        bytes = impl_->ram;
        break;
    case MemoryRegion::Z80Ram:
        bytes = impl_->mmu.bank(impl_->zbank).bytes();
        break;
    case MemoryRegion::Vram:
        bytes = impl_->vdp.vram();
        break;
    case MemoryRegion::Cram:
    case MemoryRegion::Vsram: {
        auto words = region == MemoryRegion::Cram ? impl_->vdp.cram() : impl_->vdp.vsram();
        std::vector<uint8_t> data(length);
        for (size_t i = 0; i < length; ++i) {
            const size_t at = offset + i;
            data[i] = uint8_t(words[at / 2] >> (at % 2 ? 0 : 8));
        }
        return data;
    }
    }
    bytes = bytes.subspan(offset, length);
    return { bytes.begin(), bytes.end() };
}
VideoState MegaDrive::videoState() const
{
    return impl_->vdp.videoState(impl_->line, impl_->tick());
}
std::vector<VideoSprite> MegaDrive::videoSprites() const
{
    return impl_->vdp.videoSprites();
}
uint8_t MegaDrive::buttons(unsigned port) const
{
    return impl_->buttons.at(port - 1);
}
void MegaDrive::pokeRam(uint32_t a, uint8_t v)
{
    if (a < 0xe00000 || a > 0xffffff)
        throw std::invalid_argument("Address must be in work RAM");
    impl_->write8(a, v);
}
Instruction MegaDrive::disassemble(uint32_t a) const
{
    return impl_->cpu.disassemble(a);
}
uint64_t MegaDrive::frames() const
{
    return impl_->frame;
}
uint64_t MegaDrive::cycles() const
{
    return impl_->cpu.cycles();
}
Region MegaDrive::region() const
{
    return impl_->region;
}
double MegaDrive::frameRate() const
{
    return double(impl_->masterHz) / (lineTicks * impl_->lines);
}
unsigned MegaDrive::width() const
{
    return impl_->vdp.width();
}
unsigned MegaDrive::height() const
{
    return impl_->vdp.height();
}
std::span<const uint32_t> MegaDrive::pixels() const
{
    return impl_->vdp.pixels;
}
std::span<const int16_t> MegaDrive::audio() const
{
    return impl_->sound.samples();
}
unsigned MegaDrive::sampleRate() const
{
    return (impl_->masterHz + 504) / 1008;
}
} // namespace mkit
