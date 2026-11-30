// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>

namespace mkit::detail {
enum class Op : uint8_t {
    Illegal,
    LineA,
    LineF,
    Move,
    MoveA,
    MoveQ,
    Ori,
    Andi,
    Subi,
    Addi,
    Eori,
    Cmpi,
    ImmCcr,
    ImmSr,
    Bit,
    Movep,
    Negx,
    Clr,
    Neg,
    Not,
    Tst,
    Tas,
    MoveFromSr,
    MoveToCcr,
    MoveToSr,
    Nbcd,
    Swap,
    Pea,
    Ext,
    Movem,
    Lea,
    Chk,
    Trap,
    Link,
    Unlk,
    Usp,
    Reset,
    Nop,
    Stop,
    Rte,
    Rts,
    Trapv,
    Rtr,
    Jsr,
    Jmp,
    Quick,
    Scc,
    Dbcc,
    Branch,
    Add,
    Sub,
    Cmp,
    And,
    Or,
    Eor,
    Adda,
    Suba,
    Cmpa,
    Addx,
    Subx,
    Cmpm,
    Abcd,
    Sbcd,
    Exg,
    Mul,
    Div,
    Shift
};
constexpr bool memoryAlterable(unsigned ea)
{
    return ea >= 16 && ea <= 57;
}
constexpr bool alterable(unsigned ea)
{
    return ea < 8 || memoryAlterable(ea);
}
constexpr bool control(unsigned ea)
{
    return (ea >= 16 && ea < 24) || (ea >= 40 && ea <= 59);
}
constexpr bool data(unsigned ea)
{
    return ea <= 60 && (ea < 8 || ea >= 16);
}

constexpr Op decode(uint16_t op)
{
    using enum Op;
    unsigned ea = op & 63, mode = (op >> 6) & 7, size = mode & 3, group = op >> 12;
    switch (group) {
    case 0: {
        if ((op & 0xf138) == 0x0108)
            return Movep;
        if ((op & 0x0100) || (op & 0xff00) == 0x0800) {
            bool test = size == 0;
            return (test ? data(ea) && (ea != 60 || (op & 0x0100)) : alterable(ea)) ? Bit : Illegal;
        }
        unsigned kind = op >> 8;
        if ((kind == 0 || kind == 2 || kind == 10) && (op & 0xbf) == 0x3c)
            return size == 0 ? ImmCcr : ImmSr;
        if (!alterable(ea) || size == 3)
            return Illegal;
        switch (kind) {
        case 0:
            return Ori;
        case 2:
            return Andi;
        case 4:
            return Subi;
        case 6:
            return Addi;
        case 10:
            return Eori;
        case 12:
            return Cmpi;
        default:
            return Illegal;
        }
    }
    case 1:
    case 2:
    case 3: {
        unsigned dest = ((op >> 3) & 56) | ((op >> 9) & 7);
        if (ea > 60 || (group == 1 && ea >= 8 && ea < 16))
            return Illegal;
        if (dest >= 8 && dest < 16)
            return group == 1 ? Illegal : MoveA;
        return alterable(dest) ? Move : Illegal;
    }
    case 4:
        if ((op & 0xf1c0) == 0x41c0)
            return control(ea) ? Lea : Illegal;
        if ((op & 0xf1c0) == 0x4180)
            return data(ea) ? Chk : Illegal;
        if ((op & 0xfff0) == 0x4e40)
            return Trap;
        if ((op & 0xfff8) == 0x4e50)
            return Link;
        if ((op & 0xfff8) == 0x4e58)
            return Unlk;
        if ((op & 0xfff0) == 0x4e60)
            return Usp;
        switch (op) {
        case 0x4e70:
            return Reset;
        case 0x4e71:
            return Nop;
        case 0x4e72:
            return Stop;
        case 0x4e73:
            return Rte;
        case 0x4e75:
            return Rts;
        case 0x4e76:
            return Trapv;
        case 0x4e77:
            return Rtr;
        }
        if ((op & 0xffc0) == 0x4e80)
            return control(ea) ? Jsr : Illegal;
        if ((op & 0xffc0) == 0x4ec0)
            return control(ea) ? Jmp : Illegal;
        if ((op & 0xfff8) == 0x4840)
            return Swap;
        if ((op & 0xffb8) == 0x4880)
            return Ext;
        if ((op & 0xfb80) == 0x4880) {
            bool fromMem = op & 0x0400;
            bool valid = fromMem ? (control(ea) || ea / 8 == 3)
                                 : ((control(ea) && ea <= 57) || ea / 8 == 4);
            return valid ? Movem : Illegal;
        }
        switch (op & 0xffc0) {
        case 0x40c0:
            return alterable(ea) ? MoveFromSr : Illegal;
        case 0x44c0:
            return data(ea) ? MoveToCcr : Illegal;
        case 0x46c0:
            return data(ea) ? MoveToSr : Illegal;
        case 0x4800:
            return alterable(ea) ? Nbcd : Illegal;
        case 0x4840:
            return control(ea) ? Pea : Illegal;
        case 0x4ac0:
            return alterable(ea) ? Tas : Illegal;
        }
        if (!alterable(ea) || size == 3)
            return Illegal;
        switch ((op >> 8) & 15) {
        case 0:
            return Negx;
        case 2:
            return Clr;
        case 4:
            return Neg;
        case 6:
            return Not;
        case 10:
            return Tst;
        default:
            return Illegal;
        }
    case 5:
        if (size == 3)
            return ea / 8 == 1 ? Dbcc : alterable(ea) ? Scc : Illegal;
        return alterable(ea) || (ea / 8 == 1 && size != 0) ? Quick : Illegal;
    case 6:
        return Branch;
    case 7:
        return (op & 0x100) ? Illegal : MoveQ;
    case 8:
    case 9:
    case 11:
    case 12:
    case 13:
        if (size == 3) {
            if (group == 8 || group == 12)
                return data(ea) ? (group == 8 ? Div : Mul) : Illegal;
            return ea > 60 ? Illegal : group == 9 ? Suba : group == 11 ? Cmpa : Adda;
        }
        if (mode >= 4 && ea < 16) {
            if (group == 9)
                return Subx;
            if (group == 13)
                return Addx;
            if (group == 11 && ea >= 8)
                return Cmpm;
            if (group == 8 && size == 0)
                return Sbcd;
            if (group == 12 && size == 0)
                return Abcd;
            if (group == 12 && (size == 1 || (size == 2 && ea >= 8)))
                return Exg;
        }
        if (mode >= 4) {
            if (!(group == 11 ? alterable(ea) : memoryAlterable(ea)))
                return Illegal;
        } else if (!data(ea)
                   && !((group == 9 || group == 11 || group == 13) && size && ea / 8 == 1))
            return Illegal;
        return group == 8     ? Or
                : group == 9  ? Sub
                : group == 12 ? And
                : group == 13 ? Add
                : mode >= 4   ? Eor
                              : Cmp;
    case 10:
        return LineA;
    case 14:
        return size != 3 || (!(op & 0x0800) && memoryAlterable(ea)) ? Shift : Illegal;
    default:
        return LineF;
    }
}

// Decode once for all machines. Disassembly uses the same legality rules.
inline constexpr auto opcodes = [] {
    std::array<Op, 65536> table{};
    for (unsigned i = 0; i < table.size(); ++i)
        table[i] = decode(i);
    return table;
}();

constexpr unsigned width(uint16_t op)
{
    return 1u << ((op >> 6) & 3);
}
constexpr unsigned moveWidth(uint16_t op)
{
    return op >> 12 == 1 ? 1 : op >> 12 == 2 ? 4 : 2;
}
constexpr int32_t signedWord(uint32_t value)
{
    return static_cast<int16_t>(value);
}
constexpr int32_t signedByte(uint32_t value)
{
    return static_cast<int8_t>(value);
}
} // namespace mkit::detail
