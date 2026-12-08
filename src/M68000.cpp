// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/M68000.h"
#include "Decode.h"
#include "Endian.h"
#include <zxkit/core/StateStream.h>
#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

namespace mkit {
using namespace detail;
namespace {
constexpr uint16_t C = 1, V = 2, Z = 4, N = 8, X = 16, S = 0x2000, T = 0x8000;
constexpr uint32_t mask(unsigned size)
{
    return size == 4 ? UINT32_MAX : (1u << (size * 8)) - 1;
}
constexpr uint32_t sign(unsigned size)
{
    return 1u << (size * 8 - 1);
}
constexpr uint32_t increment(unsigned reg, unsigned size)
{
    return reg == 7 && size == 1 ? 2 : size;
}
constexpr unsigned eaTime(unsigned ea, unsigned size)
{
    constexpr unsigned times[] = { 0, 0, 4, 4, 6, 8, 10, 0 };
    constexpr unsigned ext[] = { 8, 12, 8, 10, 4 };
    return (ea < 56 ? times[ea >> 3] : ext[ea - 56]) + (size == 4 && ea >= 16 ? 4 : 0);
}
constexpr unsigned addressTime(unsigned ea)
{
    if (ea < 40)
        return 0;
    if (ea < 48 || ea == 56 || ea == 58)
        return 4;
    return 8;
}
struct AddressFault
{
    uint32_t address;
    bool reading, fetch;
    unsigned size;
    uint32_t stackedPc{};
    unsigned clocks{};
};
void checkTarget(uint32_t address, uint32_t stackedPc, unsigned clocks)
{
    if (address & 1) [[unlikely]]
        throw AddressFault{ address, true, true, 2, stackedPc, clocks };
}
unsigned divisionCycles(uint32_t dividend, uint16_t divisor, bool isSigned)
{
    // The 68000 uses a bit-serial divider. Each successful subtraction takes a
    // different microcode path, so one constant overcharges most divisions.
    if (!isSigned) {
        if ((dividend >> 16) >= divisor)
            return 10;
        auto shiftedDivisor = uint32_t(divisor) << 16;
        unsigned cycles = 76;
        for (unsigned i = 0; i < 15; ++i) {
            bool high = dividend >> 31;
            dividend <<= 1;
            if (high)
                dividend -= shiftedDivisor;
            else if (dividend >= shiftedDivisor) {
                dividend -= shiftedDivisor;
                cycles += 2;
            } else
                cycles += 4;
        }
        return cycles;
    }
    bool negative = int32_t(dividend) < 0, negativeDivisor = int16_t(divisor) < 0;
    uint32_t magnitude = negative ? -dividend : dividend;
    uint32_t denominator = negativeDivisor ? -int32_t(int16_t(divisor)) : divisor;
    unsigned cycles = 12 + 2 * negative;
    if ((magnitude >> 16) >= denominator)
        return cycles + 4;
    unsigned quotient = magnitude / denominator;
    cycles += 110;
    if (!negativeDivisor)
        cycles = negative ? cycles + 2 : cycles - 2;
    for (unsigned i = 0; i < 15; ++i, quotient <<= 1)
        if (!(quotient & 0x8000))
            cycles += 2;
    return cycles;
}
} // namespace

void M68kBus::mapRom(uint8_t page, std::span<const uint8_t, 65536> bytes)
{
    reads_[page] = bytes.data();
    writes_[page] = nullptr;
}
void M68kBus::mapRam(uint8_t page, std::span<uint8_t, 65536> bytes)
{
    reads_[page] = writes_[page] = bytes.data();
}
uint8_t M68kBus::read8(uint32_t a)
{
    if (auto p = reads_[uint8_t(a >> 16)])
        return p[uint16_t(a)];
    return ioRead8(a & 0xffffff);
}
inline uint16_t M68kBus::readPage16(uint32_t a)
{
    if (auto page = reads_[uint8_t(a >> 16)])
        return readBig<uint16_t>(page + uint16_t(a));
    return ioRead16(a & 0xffffff);
}
uint16_t M68kBus::read16(uint32_t a)
{
    // Any two bytes in one mapped page can be loaded together, even when
    // the host disallows unaligned word accesses.
    if (uint16_t(a) != 0xffff)
        return readPage16(a);
    return M68kBus::ioRead16(a & 0xffffff);
}
uint32_t M68kBus::read32(uint32_t a)
{
    if (auto p = reads_[uint8_t(a >> 16)]; p && uint16_t(a) <= 0xfffc)
        return readBig<uint32_t>(p + uint16_t(a));
    uint32_t hi = read16(a);
    return (hi << 16) | read16(a + 2);
}
void M68kBus::write32(uint32_t a, uint32_t v)
{
    if (auto p = writes_[uint8_t(a >> 16)]; p && uint16_t(a) <= 0xfffc) {
        writeBig(p + uint16_t(a), v);
        return;
    }
    write16(a, v >> 16);
    write16(a + 2, v);
}
uint8_t M68kBus::peek8(uint32_t a) const
{
    if (auto p = reads_[uint8_t(a >> 16)])
        return p[uint16_t(a)];
    return ioPeek8(a & 0xffffff);
}
void M68kBus::write8(uint32_t a, uint8_t value)
{
    if (auto p = writes_[uint8_t(a >> 16)])
        p[uint16_t(a)] = value;
    else
        ioWrite8(a & 0xffffff, value);
}
void M68kBus::write16(uint32_t a, uint16_t value)
{
    if (auto p = writes_[uint8_t(a >> 16)]; p && uint16_t(a) != 0xffff) {
        p += uint16_t(a);
        writeBig(p, value);
    } else
        ioWrite16(a & 0xffffff, value);
}
uint16_t M68kBus::ioRead16(uint32_t a)
{
    unsigned hi = read8(a);
    return uint16_t(hi << 8 | read8(a + 1));
}
void M68kBus::ioWrite16(uint32_t a, uint16_t v)
{
    write8(a, v >> 8);
    write8(a + 1, v);
}
void M68000::reset()
{
    r_ = {};
    irq_ = 0;
    nmi_ = tracePending_ = false;
    cycles_ = 0;
    r_.ssp = r_.a[7] = load(0, 4);
    r_.pc = load(4, 4);
}
M68kRegisters M68000::registers() const
{
    auto result = r_;
    (result.sr & S ? result.ssp : result.usp) = result.a[7];
    return result;
}
void M68000::setRegisters(const M68kRegisters &registers)
{
    r_ = registers;
    tracePending_ = false;
    r_.sr &= 0xa71f;
}
void M68000::saveState(zxkit::StateWriter &w) const
{
    for (auto v : r_.d)
        w.write(v);
    for (auto v : r_.a)
        w.write(v);
    w.write(r_.pc);
    w.write(r_.usp);
    w.write(r_.ssp);
    w.write(r_.sr);
    w.writeBool(r_.stopped);
    w.writeBool(r_.halted);
    w.write(cycles_);
    w.write(instructionPc_);
    w.write(opcode_);
    w.write<uint8_t>(uint8_t(irq_));
    w.writeBool(nmi_);
    w.writeBool(tracePending_);
}
void M68000::loadState(zxkit::StateReader &r)
{
    M68kRegisters regs;
    for (auto &v : regs.d)
        v = r.read<uint32_t>();
    for (auto &v : regs.a)
        v = r.read<uint32_t>();
    regs.pc = r.read<uint32_t>();
    regs.usp = r.read<uint32_t>();
    regs.ssp = r.read<uint32_t>();
    regs.sr = r.read<uint16_t>();
    regs.stopped = r.readBool();
    regs.halted = r.readBool();
    auto cycles = r.read<uint64_t>();
    auto instructionPc = r.read<uint32_t>();
    auto opcode = r.read<uint16_t>();
    auto irq = r.read<uint8_t>();
    if (irq > 7)
        throw std::invalid_argument("Invalid interrupt level in snapshot");
    r_ = regs;
    cycles_ = cycles;
    instructionPc_ = instructionPc;
    opcode_ = opcode;
    irq_ = irq;
    nmi_ = r.readBool();
    tracePending_ = r.readBool();
}
void M68000::setInterruptLevel(unsigned level)
{
    level &= 7;
    if (level == 7 && irq_ != 7)
        nmi_ = true;
    irq_ = level;
}
void M68000::status(uint16_t sr)
{
    if ((sr ^ r_.sr) & S) {
        (r_.sr & S ? r_.ssp : r_.usp) = r_.a[7];
        r_.a[7] = sr & S ? r_.ssp : r_.usp;
    }
    r_.sr = sr & 0xa71f;
}
uint32_t M68000::load(uint32_t a, unsigned size)
{
    if (size == 1)
        return bus_.read8(a);
    if (a & 1) [[unlikely]]
        throw AddressFault{ a, true, false, size };
    return size == 2 ? bus_.readPage16(a) : bus_.read32(a);
}
void M68000::store(uint32_t a, unsigned size, uint32_t v)
{
    if (size == 1) {
        bus_.write8(a, v);
        return;
    }
    if (a & 1) [[unlikely]]
        throw AddressFault{ a, false, false, size };
    if (size == 4)
        bus_.write32(a, v);
    else
        bus_.write16(a, v);
}
uint16_t M68000::nextWord()
{
    uint32_t a = r_.pc;
    if (a & 1) [[unlikely]]
        throw AddressFault{ a, true, true, 2 };
    auto value = bus_.readPage16(a);
    r_.pc += 2;
    return value;
}
uint32_t M68000::nextLong()
{
    uint32_t hi = nextWord();
    return (hi << 16) | nextWord();
}
void M68000::push(unsigned size, uint32_t v)
{
    r_.a[7] -= size;
    store(r_.a[7], size, v);
}
uint32_t M68000::pop(unsigned size)
{
    auto v = load(r_.a[7], size);
    r_.a[7] += size;
    return v;
}
M68000::Operand M68000::resolve(unsigned ea, unsigned size)
{
    unsigned n = ea & 7;
    switch (ea >> 3) {
    case 0:
        return { 0, n };
    case 1:
        return { 1, n };
    case 2:
        return { 2, r_.a[n] };
    case 3: {
        auto a = r_.a[n];
        r_.a[n] += increment(n, size);
        return { 2, a };
    }
    case 4:
        r_.a[n] -= increment(n, size);
        return { 2, r_.a[n] };
    case 5:
        return { 2, r_.a[n] + signedWord(nextWord()) };
    case 6:
        break;
    default:
        switch (n) {
        case 0:
            return { 2, uint32_t(signedWord(nextWord())) };
        case 1:
            return { 2, nextLong() };
        case 2: {
            auto base = r_.pc;
            return { 2, base + signedWord(nextWord()) };
        }
        case 4:
            return { 3, size == 4 ? nextLong() : uint32_t(nextWord()) & mask(size) };
        }
    }
    auto base = ea == 59 ? r_.pc : r_.a[n];
    auto ext = nextWord();
    auto index = (ext & 0x8000 ? r_.a : r_.d)[(ext >> 12) & 7];
    if (!(ext & 0x0800))
        index = signedWord(index);
    return { 2, base + index + signedByte(ext) };
}
uint32_t M68000::read(Operand e, unsigned size)
{
    if (e.kind == 2)
        return load(e.value, size);
    if (e.kind == 3)
        return e.value;
    return (e.kind == 0 ? r_.d : r_.a)[e.value] & mask(size);
}
void M68000::write(Operand e, unsigned size, uint32_t value)
{
    if (e.kind == 2) {
        store(e.value, size, value);
        return;
    }
    auto &reg = (e.kind == 0 ? r_.d : r_.a)[e.value];
    reg = (reg & ~mask(size)) | (value & mask(size));
}
void M68000::logical(uint32_t result, unsigned size)
{
    result &= mask(size);
    r_.sr = (r_.sr & ~15) | (result == 0 ? Z : 0) | (result & sign(size) ? N : 0);
}
uint32_t M68000::arithmetic(uint32_t dst, uint32_t src, unsigned size, bool sub, bool extend,
                            bool compare)
{
    auto bits = mask(size), top = sign(size);
    dst &= bits;
    src &= bits;
    bool oldZ = r_.sr & Z;
    unsigned x = extend && (r_.sr & X);
    uint32_t result = (sub ? dst - src - x : dst + src + x) & bits;
    bool carry = sub ? (src > dst || (x && src == dst)) : (result < dst || (x && result == dst));
    bool overflow = (sub ? ((dst ^ src) & (dst ^ result)) : (~(dst ^ src) & (dst ^ result))) & top;
    logical(result, size);
    if (extend && !oldZ)
        r_.sr &= ~Z;
    if (overflow)
        r_.sr |= V;
    if (carry)
        r_.sr |= C;
    if (!compare)
        r_.sr = (r_.sr & ~X) | (carry ? X : 0);
    return result;
}
uint32_t M68000::decimal(uint32_t dst, uint32_t src, bool sub)
{
    unsigned x = bool(r_.sr & X);
    int raw = sub ? int(dst) - int(src) - int(x) : int(dst + src + x);
    int result = raw;
    int lo = sub ? int(dst & 15) - int(src & 15) - int(x) : int((dst & 15) + (src & 15) + x);
    if (sub ? lo < 0 : lo > 9)
        result += sub ? -6 : 6;
    bool carry = sub ? result < 0 : result > 0x9f;
    if (sub ? raw < 0 : carry)
        result += sub ? -0x60 : 0x60;
    bool oldZ = r_.sr & Z;
    logical(result, 1);
    if (!oldZ)
        r_.sr &= ~Z;
    r_.sr = (r_.sr & ~X) | (carry ? X | C : 0)
            | (((sub ? raw & ~result : ~raw & result) & 0x80) ? V : 0);
    return uint8_t(result);
}
bool M68000::condition(unsigned cc) const
{
    unsigned f = r_.sr;
    bool less = bool(f & N) != bool(f & V);
    switch (cc) {
    case 0:
        return true;
    case 1:
        return false;
    case 2:
        return !(f & (C | Z));
    case 3:
        return f & (C | Z);
    case 4:
        return !(f & C);
    case 5:
        return f & C;
    case 6:
        return !(f & Z);
    case 7:
        return f & Z;
    case 8:
        return !(f & V);
    case 9:
        return f & V;
    case 10:
        return !(f & N);
    case 11:
        return f & N;
    case 12:
        return !less;
    case 13:
        return less;
    case 14:
        return !less && !(f & Z);
    default:
        return less || (f & Z);
    }
}
unsigned M68000::exception(unsigned vector, uint32_t returnPc, unsigned level)
{
    auto old = r_.sr;
    tracePending_ = false;
    status((old | S) & ~T);
    if (level)
        r_.sr = (r_.sr & ~0x0700) | uint16_t(level << 8);
    push(4, returnPc);
    push(2, old);
    r_.pc = load(vector * 4, 4);
    r_.stopped = false;
    return level ? 44 : 34;
}
unsigned M68000::step()
{
    unsigned elapsed = 4;
    if (r_.halted) {
        cycles_ += elapsed;
        return elapsed;
    }
    try {
        if (tracePending_)
            elapsed = exception(9, r_.pc);
        else if (nmi_ || irq_ > ((r_.sr >> 8) & 7)) {
            unsigned level = nmi_ ? 7 : irq_;
            nmi_ = false;
            elapsed = exception(bus_.acknowledge(level), r_.pc, level);
        } else if (!r_.stopped) {
            instructionPc_ = r_.pc;
            tracePending_ = r_.sr & T;
            opcode_ = nextWord();
            elapsed = execute(opcode_);
        }
    } catch (AddressFault fault) {
        tracePending_ = false;
        auto old = r_.sr;
        unsigned fc = (old & S ? 4 : 0) | (fault.fetch ? 2 : 1);
        auto kind = opcodes[opcode_];
        unsigned ea = opcode_ & 63, mode = ea >> 3;
        // Group-0 frames save the internal instruction-stream position at the
        // failed bus cycle. An indexed/displacement extension may still be
        // in the prefetch queue at this point.
        if (!fault.clocks) {
            auto extra = mode == 4          ? 2u
                    : ea == 57              ? 8u
                    : mode == 6 || ea == 59 ? 6u
                    : ea >= 40              ? 4u
                                            : 0u;
            fault.clocks = 58 + extra;
            fault.stackedPc = r_.pc;
            if (!fault.fetch && (ea == 58 || ea == 59))
                ++fc;
            if (kind == Op::Movem) {
                fault.stackedPc += 2;
                fault.clocks += mode == 4 ? 2 : 4;
                if (mode == 4 && fault.size == 4)
                    fault.address += 2;
            } else if (fault.reading) {
                if (mode == 5 || mode == 6 || ea == 58 || ea == 59)
                    fault.stackedPc -= 2;
                if (mode == 4 && fault.size == 2)
                    fault.stackedPc += 2;
                if (mode == 3 && fault.size == 4)
                    r_.a[ea & 7] -= 4;
                if (kind == Op::Ori || kind == Op::Andi || kind == Op::Subi || kind == Op::Addi
                    || kind == Op::Eori || kind == Op::Cmpi)
                    fault.clocks += fault.size == 4 ? 8 : 4;
            }
        }
        status((old | S) & ~T);
        if (r_.a[7] & 1)
            r_.halted = true;
        else {
            push(4, fault.stackedPc);
            push(2, old);
            push(2, opcode_);
            push(4, fault.address);
            push(2, (opcode_ & 0xffe0) | (fault.reading ? 16 : 0) | fc);
            r_.pc = load(12, 4);
            r_.halted = (r_.pc & 1) != 0;
        }
        elapsed = fault.clocks;
    }
    cycles_ += elapsed;
    return elapsed;
}
void M68000::runUntil(uint64_t deadline)
{
    while (cycles_ < deadline) {
        if (r_.halted || (r_.stopped && !nmi_ && !tracePending_ && irq_ <= ((r_.sr >> 8) & 7))) {
            cycles_ = deadline;
            return;
        }
        step();
    }
}

void M68000::moveWriteFault(unsigned src, unsigned dst, unsigned w, uint32_t address,
                            uint32_t value)
{
    const unsigned mode = dst >> 3;
    const bool registerSource = src < 16 || src == 60;
    auto stackedPc = r_.pc + (mode <= 4 ? 2 : 0);
    unsigned time = 58 + eaTime(src, w);
    if (mode == 4)
        time += 4;
    else if (mode >= 5)
        time += (mode == 6 ? 6 : dst == 57 ? 8 : 4);
    if (dst == 57 && !registerSource) {
        stackedPc -= 2;
        time -= 4;
    }

    // Postincrement commits after the first destination write. Predecrement
    // long writes put the low word on the bus before committing An.
    if (mode == 3)
        r_.a[dst & 7] -= w;
    if (mode == 4 && w == 4) {
        r_.a[dst & 7] += 4;
        address += 2;
    }
    if (mode == 4 && w == 2)
        opcode_ = bus_.read16(r_.pc);

    // On a failed first word transfer the ALU may only have latched part
    // of the condition codes. Register sources bypass the operand read cycle.
    auto old = r_.sr;
    if (w == 2 || mode == 4)
        logical(value, w);
    else if (mode == 2 || mode == 3) {
        if (!registerSource)
            logical(value, 2);
    } else {
        logical(value, dst == 57 && !registerSource ? 2 : 4);
        if ((mode == 5 || mode == 6) && registerSource)
            r_.sr |= old & (C | V);
    }
    throw AddressFault{ address, false, false, w, stackedPc, time };
}

unsigned M68000::execute(uint16_t op)
{
    using enum Op;
    const Op kind = opcodes[op];
    const unsigned ea = op & 63, n = op & 7, dn = (op >> 9) & 7, cc = (op >> 8) & 15;
    const unsigned size = width(op);
    auto &d = r_.d[dn];
    switch (kind) {
    case Illegal:
        return exception(4, instructionPc_);
    case LineA:
        return exception(10, instructionPc_);
    case LineF:
        return exception(11, instructionPc_);
    case Move:
    case MoveA: {
        auto w = moveWidth(op);
        auto value = read(resolve(ea, w), w);
        unsigned dst = ((op >> 3) & 56) | dn;
        if (kind == MoveA)
            r_.a[dn] = w == 2 ? uint32_t(signedWord(value)) : value;
        else {
            auto dest = resolve(dst, w);
            if (dest.kind == 2 && w > 1 && (dest.value & 1)) [[unlikely]]
                moveWriteFault(ea, dst, w, dest.value, value);
            logical(value, w);
            if (dst / 8 == 4 && w == 4) {
                bus_.write16(dest.value + 2, value);
                bus_.write16(dest.value, value >> 16);
            } else
                write(dest, w, value);
        }
        return 4 + eaTime(ea, w) + eaTime(dst, w) - (dst / 8 == 4 ? 2 : 0);
    }
    case MoveQ:
        d = signedByte(op);
        logical(d, 4);
        return 4;
    case ImmCcr:
    case ImmSr: {
        if (kind == ImmSr && !(r_.sr & S))
            return exception(8, instructionPc_);
        unsigned v = nextWord();
        if (kind == ImmCcr)
            v = (v & 31) | ((op >> 8) == 2 ? 0xffe0 : 0);
        status((op >> 8) == 0 ? r_.sr | v : (op >> 8) == 2 ? r_.sr & v : r_.sr ^ v);
        return 20;
    }
    case Ori:
    case Andi:
    case Subi:
    case Addi:
    case Eori:
    case Cmpi: {
        uint32_t imm = size == 4 ? nextLong() : nextWord();
        auto dest = resolve(ea, size);
        auto v = read(dest, size);
        if (kind == Addi || kind == Subi || kind == Cmpi)
            v = arithmetic(v, imm, size, kind != Addi, false, kind == Cmpi);
        else {
            v = kind == Ori ? v | imm : kind == Andi ? v & imm : v ^ imm;
            logical(v, size);
        }
        if (kind != Cmpi)
            write(dest, size, v);
        if (kind == Cmpi)
            return (size == 4 ? (ea < 8 ? 14 : 12) : 8) + eaTime(ea, size);
        return (ea < 8 ? (size == 4 ? 16 : 8) : size == 4 ? 20 : 12) + eaTime(ea, size);
    }
    case Bit: {
        bool dynamic = op & 0x100;
        auto bit = dynamic ? d : nextWord();
        unsigned w = ea < 8 ? 4 : 1;
        bit &= w * 8 - 1;
        auto e = resolve(ea, w);
        auto value = read(e, w), bitMask = 1u << bit;
        r_.sr = (r_.sr & ~Z) | (value & bitMask ? 0 : Z);
        unsigned action = (op >> 6) & 3;
        if (action)
            write(e, w,
                  action == 1           ? value ^ bitMask
                          : action == 2 ? value & ~bitMask
                                        : value | bitMask);
        unsigned cost = ea < 8 ? (!action ? 6 : action == 2 ? 10 : 8) : !action ? 4 : 8;
        if (action && ea < 8 && bit < 16)
            cost -= 2;
        if (ea == 60)
            cost += 2;
        return cost + (dynamic ? 0 : 4) + eaTime(ea, w);
    }
    case Movep: {
        unsigned count = op & 0x40 ? 4 : 2;
        auto address = r_.a[n] + signedWord(nextWord());
        uint32_t v = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (op & 0x80)
                bus_.write8(address + 2 * i, d >> ((count - i - 1) * 8));
            else
                v = (v << 8) | bus_.read8(address + 2 * i);
        }
        if (!(op & 0x80))
            write({ 0, dn }, count, v);
        return count == 4 ? 24 : 16;
    }
    case MoveFromSr:
    case MoveToCcr:
    case MoveToSr: {
        if (kind == MoveToSr && !(r_.sr & S))
            return exception(8, instructionPc_);
        auto e = resolve(ea, 2);
        if (kind == MoveFromSr) {
            if (e.kind == 2)
                read(e, 2);
            write(e, 2, r_.sr);
        } else {
            auto v = read(e, 2);
            status(kind == MoveToCcr ? (r_.sr & ~31) | (v & 31) : v);
        }
        return (kind == MoveFromSr ? (ea < 8 ? 6 : 8) : 12) + eaTime(ea, 2);
    }
    case Negx:
    case Clr:
    case Neg:
    case Not:
    case Tst:
    case Tas:
    case Nbcd: {
        unsigned w = kind == Tas || kind == Nbcd ? 1 : size;
        auto e = resolve(ea, w);
        auto v = read(e, w);
        switch (kind) {
        case Negx:
        case Neg:
            v = arithmetic(0, v, w, true, kind == Negx);
            break;
        case Nbcd:
            v = decimal(0, v, true);
            break;
        case Tas:
            logical(v, 1);
            v |= 128;
            break;
        case Clr:
            v = 0;
            logical(v, w);
            break;
        case Not:
            v = ~v;
            logical(v, w);
            break;
        default:
            logical(v, w);
            return 4 + eaTime(ea, w);
        }
        write(e, w, v);
        unsigned base = ea < 8 ? (w == 4 || kind == Nbcd ? 6 : 4)
                               : (kind == Tas      ? 10
                                          : w == 4 ? 12
                                                   : 8);
        return base + eaTime(ea, w);
    }
    case Swap:
        r_.d[n] = std::rotl(r_.d[n], 16);
        logical(r_.d[n], 4);
        return 4;
    case Ext: {
        unsigned w = op & 0x40 ? 4 : 2;
        uint32_t v = w == 4 ? signedWord(r_.d[n]) : signedByte(r_.d[n]);
        write({ 0, n }, w, v);
        logical(v, w);
        return 4;
    }
    case Pea:
    case Lea:
    case Jmp:
    case Jsr: {
        auto a = resolve(ea, 4).value;
        if (kind == Lea) {
            r_.a[dn] = a;
            return 4 + addressTime(ea);
        }
        if (kind == Pea) {
            push(4, a);
            return 12 + addressTime(ea);
        }
        unsigned extra = ea < 40 ? 0 : ea == 57 ? 4 : ea / 8 == 6 || ea == 59 ? 6 : 2;
        checkTarget(a, kind == Jsr ? r_.pc : instructionPc_ + 2, 58 + extra);
        if (kind == Jsr)
            push(4, r_.pc);
        r_.pc = a;
        return (kind == Jsr ? 16 : 8) + extra;
    }
    case Movem: {
        unsigned list = nextWord(), w = op & 0x40 ? 4 : 2;
        bool fromMem = op & 0x0400, pre = ea / 8 == 4, post = ea / 8 == 3;
        auto address = pre || post ? r_.a[n] : resolve(ea, w).value;
        unsigned count = std::popcount(list);
        while (list) {
            unsigned bit = std::countr_zero(list), reg = pre ? 15 - bit : bit;
            auto &value = (reg >= 8 ? r_.a : r_.d)[reg & 7];
            if (pre)
                address -= w;
            if (fromMem) {
                auto v = load(address, w);
                value = w == 2 ? uint32_t(signedWord(v)) : v;
            } else
                store(address, w, value);
            if (!pre)
                address += w;
            list &= list - 1;
        }
        if (pre || post)
            r_.a[n] = address;
        unsigned extra = ea / 8 == 6 || ea == 59 ? 6 : addressTime(ea);
        return (fromMem ? 12 : 8) + extra + count * w * 2;
    }
    case Chk: {
        auto limit = signedWord(read(resolve(ea, 2), 2)), val = signedWord(d);
        logical(val, 2);
        if (val < 0 || val > limit) {
            return exception(6, r_.pc) + (val >= 0 || signedWord(limit - val) < 0 ? 4 : 6)
                    + eaTime(ea, 2);
        }
        return 10 + eaTime(ea, 2);
    }
    case Trap:
        return exception(32 + (op & 15), r_.pc);
    case Link: {
        auto disp = signedWord(nextWord());
        push(4, r_.a[n]);
        r_.a[n] = r_.a[7];
        r_.a[7] += disp;
        return 16;
    }
    case Unlk: {
        auto addr = r_.a[n];
        if (addr & 1)
            throw AddressFault{ addr, true, false, 4, r_.pc + 2, 58 };
        auto value = load(addr, 4);
        r_.a[7] = addr + 4;
        r_.a[n] = value;
        return 12;
    }
    case Usp:
    case Reset:
    case Stop:
    case Rte:
        if (!(r_.sr & S))
            return exception(8, instructionPc_);
        if (kind == Usp) {
            if (op & 8)
                r_.a[n] = r_.usp;
            else
                r_.usp = r_.a[n];
            return 4;
        }
        if (kind == Reset) {
            bus_.resetDevices();
            return 132;
        }
        if (kind == Stop) {
            status(nextWord());
            r_.stopped = true;
            return 4;
        }
        {
            unsigned sr = pop(2);
            r_.pc = pop(4);
            status(sr);
            checkTarget(r_.pc, instructionPc_ + 2, 70);
            return 20;
        }
    case Nop:
        return 4;
    case Rts:
        r_.pc = pop(4);
        checkTarget(r_.pc, instructionPc_ + 2, 66);
        return 16;
    case Trapv:
        return r_.sr & V ? exception(7, r_.pc) : 4;
    case Rtr: {
        unsigned sr = pop(2);
        r_.pc = pop(4);
        status((r_.sr & ~31) | (sr & 31));
        checkTarget(r_.pc, instructionPc_ + 2, 70);
        return 20;
    }
    case Quick: {
        unsigned v = dn ? dn : 8;
        bool sub = op & 0x100;
        if (ea / 8 == 1) {
            r_.a[n] += sub ? -v : v;
            return 8;
        }
        auto e = resolve(ea, size);
        write(e, size, arithmetic(read(e, size), v, size, sub));
        return (ea < 8 ? (size == 4 ? 8 : 4) : size == 4 ? 12 : 8) + eaTime(ea, size);
    }
    case Scc: {
        auto e = resolve(ea, 1);
        auto yes = condition(cc);
        if (e.kind == 2)
            read(e, 1);
        write(e, 1, yes ? 255 : 0);
        return (ea < 8 ? (yes ? 6 : 4) : 8) + eaTime(ea, 1);
    }
    case Dbcc: {
        auto base = r_.pc;
        auto disp = signedWord(nextWord());
        if (condition(cc))
            return 12;
        checkTarget(base + disp, r_.pc, 60);
        auto counter = uint16_t(r_.d[n] - 1);
        write({ 0, n }, 2, counter);
        if (counter == 0xffff)
            return 14;
        r_.pc = base + disp;
        return 10;
    }
    case Branch: {
        auto base = r_.pc;
        auto disp = uint8_t(op) ? signedByte(op) : signedWord(nextWord());
        if (cc == 1)
            push(4, r_.pc);
        else if (!condition(cc))
            return uint8_t(op) ? 8 : 12;
        checkTarget(base + disp, cc == 1 ? base + disp : base, cc == 1 ? 68 : 60);
        r_.pc = base + disp;
        return cc == 1 ? 18 : 10;
    }
    case Add:
    case Sub:
    case Cmp:
    case And:
    case Or:
    case Eor: {
        bool reverse = op & 0x100;
        auto e = resolve(ea, size);
        auto val = read(e, size);
        auto src = reverse ? d : val, dst = reverse ? val : d;
        if (kind == Add || kind == Sub || kind == Cmp)
            val = arithmetic(dst, src, size, kind != Add, false, kind == Cmp);
        else {
            val = kind == And ? dst & src : kind == Or ? dst | src : dst ^ src;
            logical(val, size);
        }
        if (kind != Cmp)
            write(reverse ? e : Operand{ 0, dn }, size, val);
        unsigned base = reverse ? (ea < 8              ? (size == 4 ? 8 : 4)
                                           : size == 4 ? 12
                                                       : 8)
                : size == 4     ? ((ea < 16 || ea == 60) && kind != Cmp ? 8 : 6)
                                : 4;
        return base + eaTime(ea, size);
    }
    case Adda:
    case Suba:
    case Cmpa: {
        unsigned w = op & 0x100 ? 4 : 2;
        auto v = read(resolve(ea, w), w);
        if (w == 2)
            v = signedWord(v);
        if (kind == Cmpa)
            arithmetic(r_.a[dn], v, 4, true, false, true);
        else
            r_.a[dn] += kind == Adda ? v : -v;
        return (kind == Cmpa ? 6 : w == 2 || ea < 16 || ea == 60 ? 8 : 6) + eaTime(ea, w);
    }
    case Addx:
    case Subx:
    case Abcd:
    case Sbcd:
    case Cmpm: {
        bool bcd = kind == Abcd || kind == Sbcd, mem = op & 8;
        unsigned w = bcd ? 1 : size, mode = kind == Cmpm ? 24 : mem ? 32 : 0;
        auto operand = [&](unsigned reg, bool second) {
            auto e = resolve(mode | reg, w);
            if (w > 1 && e.kind == 2 && (e.value & 1)) [[unlikely]] {
                unsigned time = (kind == Cmpm ? 58 : 60) + (second ? w * 2 : 0);
                if (kind == Cmpm)
                    r_.a[reg] -= second ? w : w - 2;
                else if (w == 4) {
                    r_.a[reg] += 4;
                    e.value += 2;
                }
                throw AddressFault{ e.value, true, false, w, r_.pc + 2, time };
            }
            return e;
        };
        auto src = read(operand(n, false), w);
        auto dest = operand(dn, true);
        auto dst = read(dest, w);
        uint32_t v = bcd ? decimal(dst, src, kind == Sbcd)
                         : arithmetic(dst, src, w, kind != Addx, kind != Cmpm, kind == Cmpm);
        if (kind != Cmpm)
            write(dest, w, v);
        if (kind == Cmpm)
            return w == 4 ? 20 : 12;
        return mem ? (w == 4 ? 30 : 18) : bcd ? 6 : w == 4 ? 8 : 4;
    }
    case Exg: {
        unsigned mode = (op >> 3) & 31;
        auto &left = (mode == 9 ? r_.a : r_.d)[dn];
        auto &right = (mode == 8 ? r_.d : r_.a)[n];
        std::swap(left, right);
        return 6;
    }
    case Mul: {
        uint16_t v = read(resolve(ea, 2), 2);
        bool s = op & 0x100;
        d = s ? uint32_t(signedWord(v) * signedWord(d)) : uint32_t(v) * uint16_t(d);
        logical(d, 4);
        return 38 + 2 * std::popcount(uint16_t(s ? v ^ (v << 1) : v)) + eaTime(ea, 2);
    }
    case Div: {
        uint16_t divisor = read(resolve(ea, 2), 2);
        if (!divisor)
            return exception(5, r_.pc) + 4 + eaTime(ea, 2);
        bool signedOp = op & 0x100;
        int64_t dividend = signedOp ? int64_t(int32_t(d)) : int64_t(d);
        int64_t div = signedOp ? signedWord(divisor) : int32_t(divisor);
        unsigned timing = divisionCycles(d, divisor, signedOp);
        auto q = dividend / div;
        if (q < (signedOp ? -32768 : 0) || q > (signedOp ? 32767 : 65535))
            r_.sr = (r_.sr & ~15) | N | V;
        else {
            d = (uint32_t(dividend % div) << 16) | uint16_t(q);
            logical(d, 2);
        }
        return timing + eaTime(ea, 2);
    }
    case Shift: {
        bool mem = (op & 0xc0) == 0xc0, left = op & 0x100;
        unsigned w = mem ? 2 : size, type = mem ? (op >> 9) & 3 : (op >> 3) & 3;
        unsigned count = mem ? 1 : op & 32 ? d & 63 : dn ? dn : 8;
        auto e = resolve(mem ? ea : n, w);
        auto v = read(e, w), top = sign(w);
        bool x = r_.sr & X, carry = type == 2 && x, overflow = false;
        for (unsigned i = 0; i < count; ++i) {
            bool out = left ? bool(v & top) : bool(v & 1);
            bool in = type == 3 ? out : type == 2 ? x : !left && type == 0 && (v & top);
            v = left ? ((v << 1) | in) & mask(w) : (v >> 1) | (in ? top : 0);
            if (type == 0 && left && out != bool(v & top))
                overflow = true;
            carry = out;
            if (type != 3)
                x = out;
        }
        logical(v, w);
        r_.sr = (r_.sr & ~X) | (carry ? C : 0) | (x ? X : 0) | (overflow ? V : 0);
        write(e, w, v);
        return mem ? 8 + eaTime(ea, 2) : (w == 4 ? 8 : 6) + 2 * count;
    }
    }
    return exception(4, instructionPc_);
}
} // namespace mkit
