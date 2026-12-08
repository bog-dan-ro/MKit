// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include "Sound.h"
#include "Vdp.h"
#include <zxkit/core/StateStream.h>
#include <zxkit/cpu/Z80Cpu.h>
#include <zxkit/media/Compression.h>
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
constexpr size_t copierHeader = 512;
constexpr size_t smdBlock = 16384;
constexpr std::string_view snapshotTag = "MKSN";
constexpr uint32_t snapshotVersion = 1;
uint64_t fnv1a(std::span<const uint8_t> bytes)
{
    uint64_t hash = 0xcbf29ce484222325;
    for (auto byte : bytes)
        hash = (hash ^ byte) * 0x100000001b3;
    return hash;
}
std::vector<uint8_t> readRom(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Cannot open cartridge: " + path.string());
    auto length = file.tellg();
    if (length < 0 || length > std::streamoff(cartridgeFileLimit))
        throw std::invalid_argument("Cartridge files are limited to 8 MiB");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char *>(bytes.data()), length))
        throw std::runtime_error("Could not read entire cartridge");
    return bytes;
}
bool matches(std::span<const uint8_t> bytes, size_t at, std::string_view tag)
{
    return at <= bytes.size() && tag.size() <= bytes.size() - at
            && std::equal(tag.begin(), tag.end(), bytes.begin() + at,
                          [](char a, uint8_t b) { return uint8_t(a) == b; });
}
uint32_t readLittle(std::span<const uint8_t> bytes, size_t at, unsigned size)
{
    uint32_t value = 0;
    for (unsigned i = size; i--;)
        value = value << 8 | bytes[at + i];
    return value;
}
// Inflates the largest file in a ZIP archive, so a bundled readme never becomes the cartridge.
// Sizes and CRC come from the central directory. zxkit reads them from the local header, where
// archives that stream their entries leave them zero, so they are copied there first.
std::vector<uint8_t> unzip(std::vector<uint8_t> zip)
{
    const std::span<uint8_t> bytes(zip);
    const auto damaged = [] { return std::invalid_argument("Damaged ZIP archive"); };
    // The end record is 22 bytes long and may be followed by a comment of up to 64 KiB.
    std::optional<size_t> end;
    for (size_t back = 0; !end && back <= 0xffff && back + 22 <= bytes.size(); ++back)
        if (matches(bytes, bytes.size() - 22 - back, "PK\5\6"))
            end = bytes.size() - 22 - back;
    if (!end)
        throw damaged();
    size_t at = readLittle(bytes, *end + 16, 4);
    const size_t directorySize = readLittle(bytes, *end + 12, 4);
    if (at > *end || directorySize > *end - at)
        throw damaged();
    struct Entry
    {
        size_t local;
        uint32_t packed, size, crc, flags;
    };
    std::optional<Entry> best;
    for (const size_t stop = at + directorySize; at < stop;) {
        if (stop - at < 46 || !matches(bytes, at, "PK\1\2"))
            throw damaged();
        const size_t nameLength = readLittle(bytes, at + 28, 2);
        const size_t next = at + 46 + nameLength + readLittle(bytes, at + 30, 2)
                + readLittle(bytes, at + 32, 2);
        if (next > stop)
            throw damaged();
        const Entry entry{ readLittle(bytes, at + 42, 4), readLittle(bytes, at + 20, 4),
                           readLittle(bytes, at + 24, 4), readLittle(bytes, at + 16, 4),
                           readLittle(bytes, at + 8, 2) };
        const bool folder = nameLength && bytes[at + 46 + nameLength - 1] == '/';
        if (!folder && (!best || entry.size > best->size))
            best = entry;
        at = next;
    }
    if (!best)
        throw std::invalid_argument("The ZIP archive holds no files");
    if (best->size > cartridgeLimit + copierHeader)
        throw std::invalid_argument("Expected a cartridge between 8 bytes and 4 MiB");
    if (best->flags & 1)
        throw std::invalid_argument("Encrypted ZIP archives are not supported");
    if (!matches(bytes, best->local, "PK\3\4") || bytes.size() - best->local < 30)
        throw damaged();
    for (unsigned i = 0; i < 4; ++i) {
        bytes[best->local + 18 + i] = uint8_t(best->packed >> 8 * i);
        bytes[best->local + 22 + i] = uint8_t(best->size >> 8 * i);
    }
    auto rom = zxkit::extractFirstFromZip(bytes.subspan(best->local)).data;
    if (rom.size() != best->size || zxkit::computeCrc32(rom) != best->crc)
        throw std::invalid_argument("Damaged ZIP archive: the cartridge fails its CRC check");
    return rom;
}
// The header at 0x100 names the console, "SEGA MEGA DRIVE" or "SEGA GENESIS", sometimes after
// a space.
bool hasConsoleName(std::span<const uint8_t> rom)
{
    return matches(rom, 0x100, "SEGA") || matches(rom, 0x101, "SEGA");
}
// Super Magic Drive blocks hold the odd bytes of their 16 KiB, then the even bytes.
std::vector<uint8_t> deinterleave(std::span<const uint8_t> blocks)
{
    std::vector<uint8_t> rom(blocks.size());
    for (size_t base = 0; base < rom.size(); base += smdBlock) {
        auto odd = blocks.subspan(base, smdBlock / 2);
        auto even = blocks.subspan(base + smdBlock / 2, smdBlock / 2);
        for (size_t i = 0; i < smdBlock / 2; ++i) {
            rom[base + 2 * i] = even[i];
            rom[base + 2 * i + 1] = odd[i];
        }
    }
    return rom;
}
// Copier dumps lead with a 512-byte header and keep whole 16 KiB blocks. The console name tells
// whether the ROM behind the header is plain or Super Magic Drive interleaved. A ROM without one
// counts as interleaved only when the header carries the SMD marker 0xAA 0xBB at offset 8.
std::vector<uint8_t> stripCopierHeader(std::vector<uint8_t> image)
{
    if (image.size() < copierHeader + smdBlock || image.size() % smdBlock != copierHeader
        || hasConsoleName(image))
        return image;
    const auto body = std::span(image).subspan(copierHeader);
    if (hasConsoleName(body))
        return { body.begin(), body.end() };
    auto rom = deinterleave(body);
    if (hasConsoleName(rom) || (image[8] == 0xaa && image[9] == 0xbb))
        return rom;
    return image;
}
// Turns a supported cartridge file into the raw ROM the 68000 sees.
std::vector<uint8_t> decodeCartridge(std::vector<uint8_t> image)
{
    if (matches(image, 0, "PK\3\4"))
        image = unzip(std::move(image));
    image = stripCopierHeader(std::move(image));
    // Dumps with each word stored little-endian read "ESAG" where the console is named.
    if (matches(image, 0x100, "ESAG"))
        for (size_t i = 0; i + 1 < image.size(); i += 2)
            std::swap(image[i], image[i + 1]);
    return image;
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
            throw std::invalid_argument("Expected a cartridge between 8 bytes and 4 MiB");
        cartridgeHash = fnv1a(rom);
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
    static constexpr size_t snapshotHeader = snapshotTag.size() + 4 + 1 + 4 + 8;
    std::vector<uint8_t> save()
    {
        zxkit::StateWriter w(512 * 1024);
        w.writeTag(snapshotTag);
        w.write(snapshotVersion);
        w.write<uint8_t>(uint8_t(region));
        w.write<uint32_t>(uint32_t(cartridgeBytes));
        w.write(cartridgeHash);
        w.writeBytes(ram);
        mmu.saveState(w);
        zclock.saveState(w);
        im2.saveState(w);
        zcpu.saveState(w);
        w.writeBool(zreset);
        w.writeBool(busreq);
        w.write(bank);
        w.writeBytes(portData);
        w.writeBytes(portDir);
        w.write<uint32_t>(line);
        w.write(frame);
        w.write(nextLine);
        cpu.saveState(w);
        vdp.saveState(w);
        sound.saveState(w);
        return w.takeBuffer();
    }
    void loadBody(zxkit::StateReader &r)
    {
        r.readBytes(ram);
        mmu.loadState(r);
        zclock.loadState(r);
        im2.loadState(r);
        zcpu.loadState(r);
        zreset = r.readBool();
        busreq = r.readBool();
        bank = r.read<uint32_t>();
        r.readBytes(portData);
        r.readBytes(portDir);
        line = r.read<uint32_t>();
        frame = r.read<uint64_t>();
        nextLine = r.read<uint64_t>();
        cpu.loadState(r);
        vdp.loadState(r);
        sound.loadState(r);
    }
    void restore(std::span<const uint8_t> data)
    {
        if (data.size() < snapshotHeader
            || std::string_view(reinterpret_cast<const char *>(data.data()), snapshotTag.size())
                    != snapshotTag)
            throw std::invalid_argument("Not an MKit snapshot");
        zxkit::StateReader r(data);
        r.readSpan(snapshotTag.size());
        if (r.read<uint32_t>() != snapshotVersion)
            throw std::invalid_argument("Unsupported snapshot version");
        if (r.read<uint8_t>() != uint8_t(region) || r.read<uint32_t>() != cartridgeBytes
            || r.read<uint64_t>() != cartridgeHash)
            throw std::invalid_argument("The snapshot belongs to another cartridge");
        // A failure part way through must not leave a half-restored machine behind.
        const auto backup = save();
        try {
            loadBody(r);
            if (!r.eof() || line >= lines)
                throw std::invalid_argument("Corrupt snapshot");
        } catch (...) {
            zxkit::StateReader original(backup);
            original.readSpan(snapshotHeader);
            loadBody(original);
            throw;
        }
        hit.reset();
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
    uint64_t cartridgeHash{};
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
    : impl_(std::make_unique<Impl>(decodeCartridge(std::move(rom)), region))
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
std::vector<uint8_t> MegaDrive::saveSnapshot()
{
    return impl_->save();
}
void MegaDrive::loadSnapshot(std::span<const uint8_t> snapshot)
{
    impl_->restore(snapshot);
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
