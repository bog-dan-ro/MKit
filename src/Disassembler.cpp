// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/M68000.h"
#include "Decode.h"
#include <format>

namespace mkit {
using namespace detail;
Instruction M68000::disassemble(uint32_t start) const
{
    uint32_t pos = start;
    auto word = [&]() -> uint16_t {
        unsigned hi = bus_.peek8(pos++);
        return (hi << 8) | bus_.peek8(pos++);
    };
    auto longword = [&] {
        uint32_t hi = word();
        return (hi << 16) | word();
    };
    auto eaName = [&](unsigned ea, unsigned w) -> std::string {
        unsigned n = ea & 7;
        switch (ea >> 3) {
        case 0:
            return std::format("d{}", n);
        case 1:
            return std::format("a{}", n);
        case 2:
            return std::format("(a{})", n);
        case 3:
            return std::format("(a{})+", n);
        case 4:
            return std::format("-(a{})", n);
        case 5:
            return std::format("{}(a{})", signedWord(word()), n);
        case 6:
            break;
        default:
            switch (n) {
            case 0:
                return std::format("${:04x}.w", word());
            case 1:
                return std::format("${:08x}.l", longword());
            case 2:
                return std::format("{}(pc)", signedWord(word()));
            case 4:
                return std::format("#${:x}",
                                   w == 4 ? longword() : word() & (w == 1 ? 255u : 65535u));
            }
        }
        auto ext = word();
        auto base = ea == 59 ? std::string("pc") : std::format("a{}", n);
        return std::format("{}({},{:c}{}.{:c})", signedByte(ext), base, (ext & 0x8000) ? 'a' : 'd',
                           (ext >> 12) & 7, ext & 0x0800 ? 'l' : 'w');
    };
    auto suffix = [](unsigned w) { return w == 1 ? ".b" : w == 2 ? ".w" : ".l"; };
    constexpr const char *conds[] = { "t",  "f",  "hi", "ls", "cc", "cs", "ne", "eq",
                                      "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le" };
    auto op = word();
    auto kind = opcodes[op];
    unsigned ea = op & 63, n = op & 7, dn = (op >> 9) & 7, cc = (op >> 8) & 15, w = width(op);
    auto dr = std::format("d{}", dn), ar = std::format("a{}", dn);
    std::string text;
    using enum Op;
    switch (kind) {
    case Illegal:
        text = op == 0x4afc ? "illegal" : std::format("dc.w ${:04x}", op);
        break;
    case LineA:
    case LineF:
        text = std::format("line{} ${:03x}", kind == LineA ? 'a' : 'f', op & 0xfff);
        break;
    case Move:
    case MoveA: {
        w = moveWidth(op);
        auto src = eaName(ea, w);
        auto dst = eaName(((op >> 3) & 56) | dn, w);
        text = std::format("{}{} {},{}", kind == MoveA ? "movea" : "move", suffix(w), src, dst);
        break;
    }
    case MoveQ:
        text = std::format("moveq #{},{}", signedByte(op), dr);
        break;
    case ImmCcr:
    case ImmSr:
    case Ori:
    case Andi:
    case Subi:
    case Addi:
    case Eori:
    case Cmpi: {
        const char *name = op >> 8 == 0 ? "ori"
                : op >> 8 == 2          ? "andi"
                : op >> 8 == 4          ? "subi"
                : op >> 8 == 6          ? "addi"
                : op >> 8 == 10         ? "eori"
                                        : "cmpi";
        auto src = eaName(60, w);
        text = std::format("{}{} {},{}", name, suffix(w), src,
                           kind == ImmCcr          ? "ccr"
                                   : kind == ImmSr ? "sr"
                                                   : eaName(ea, w));
        break;
    }
    case Bit: {
        constexpr const char *names[] = { "btst", "bchg", "bclr", "bset" };
        auto src = op & 0x100 ? dr : std::format("#{}", word() & 255);
        text = std::format("{} {},{}", names[(op >> 6) & 3], src, eaName(ea, ea < 8 ? 4 : 1));
        break;
    }
    case Movep: {
        auto mem = std::format("{}(a{})", signedWord(word()), n);
        text = std::format("movep{} {},{}", suffix(op & 64 ? 4 : 2), op & 128 ? dr : mem,
                           op & 128 ? mem : dr);
        break;
    }
    case Tst:
    case Tas:
    case Nbcd:
    case Negx:
    case Clr:
    case Neg:
    case Not: {
        const char *name = kind == Tst ? "tst"
                : kind == Tas          ? "tas"
                : kind == Nbcd         ? "nbcd"
                : kind == Negx         ? "negx"
                : kind == Clr          ? "clr"
                : kind == Neg          ? "neg"
                                       : "not";
        if (kind == Tas || kind == Nbcd)
            w = 1;
        text = std::format("{}{} {}", name, suffix(w), eaName(ea, w));
        break;
    }
    case MoveFromSr:
    case MoveToCcr:
    case MoveToSr: {
        auto mem = eaName(ea, 2);
        text = std::format("move.w {},{}", kind == MoveFromSr ? "sr" : mem,
                           kind == MoveFromSr          ? mem
                                   : kind == MoveToCcr ? "ccr"
                                                       : "sr");
        break;
    }
    case Swap:
        text = std::format("swap d{}", n);
        break;
    case Ext:
        text = std::format("ext{} d{}", suffix(op & 64 ? 4 : 2), n);
        break;
    case Pea:
    case Lea:
    case Jsr:
    case Jmp:
    case Chk: {
        const char *name = kind == Pea ? "pea"
                : kind == Lea          ? "lea"
                : kind == Jsr          ? "jsr"
                : kind == Jmp          ? "jmp"
                                       : "chk.w";
        text = std::format("{} {}", name, eaName(ea, kind == Chk ? 2 : 4));
        if (kind == Lea || kind == Chk)
            text += "," + (kind == Chk ? dr : ar);
        break;
    }
    case Movem: {
        w = op & 64 ? 4 : 2;
        unsigned bits = word();
        std::string list;
        for (unsigned reg = 0; reg < 16; ++reg) {
            if (bits & (1u << (ea / 8 == 4 ? 15 - reg : reg))) {
                if (!list.empty())
                    list += '/';
                list += std::format("{}{}", reg < 8 ? 'd' : 'a', reg & 7);
            }
        }
        auto mem = eaName(ea, w);
        bool from = op & 0x400;
        text = std::format("movem{} {},{}", suffix(w), from ? mem : list, from ? list : mem);
        break;
    }
    case Trap:
        text = std::format("trap #{}", op & 15);
        break;
    case Link:
        text = std::format("link a{},#{}", n, signedWord(word()));
        break;
    case Unlk:
        text = std::format("unlk a{}", n);
        break;
    case Usp:
        text = op & 8 ? std::format("move usp,a{}", n) : std::format("move a{},usp", n);
        break;
    case Reset:
        text = "reset";
        break;
    case Nop:
        text = "nop";
        break;
    case Stop:
        text = std::format("stop #${:04x}", word());
        break;
    case Rte:
        text = "rte";
        break;
    case Rts:
        text = "rts";
        break;
    case Trapv:
        text = "trapv";
        break;
    case Rtr:
        text = "rtr";
        break;
    case Quick:
        text = std::format("{}q{} #{},{}", op & 0x100 ? "sub" : "add", suffix(w), dn ? dn : 8,
                           eaName(ea, w));
        break;
    case Scc:
        text = std::format("s{} {}", conds[cc], eaName(ea, 1));
        break;
    case Dbcc:
    case Branch: {
        auto base = pos;
        int offset = kind == Dbcc || uint8_t(op) == 0 ? signedWord(word()) : signedByte(op);
        if (kind == Dbcc)
            text = std::format("db{} d{},", conds[cc], n);
        else
            text = cc == 0 ? "bra " : cc == 1 ? "bsr " : std::format("b{} ", conds[cc]);
        text += std::format("${:06x}", (base + offset) & 0xffffff);
        break;
    }
    case Add:
    case Sub:
    case Cmp:
    case And:
    case Or:
    case Eor: {
        const char *name = kind == Add ? "add"
                : kind == Sub          ? "sub"
                : kind == Cmp          ? "cmp"
                : kind == And          ? "and"
                : kind == Or           ? "or"
                                       : "eor";
        auto mem = eaName(ea, w);
        bool reverse = op & 0x100;
        text = std::format("{}{} {},{}", name, suffix(w), reverse ? dr : mem, reverse ? mem : dr);
        break;
    }
    case Adda:
    case Suba:
    case Cmpa: {
        w = op & 0x100 ? 4 : 2;
        text = std::format("{}{} {},{}",
                           kind == Adda           ? "adda"
                                   : kind == Suba ? "suba"
                                                  : "cmpa",
                           suffix(w), eaName(ea, w), ar);
        break;
    }
    case Addx:
    case Subx:
    case Abcd:
    case Sbcd:
    case Cmpm: {
        auto mode = kind == Cmpm ? 24 : op & 8 ? 32 : 0;
        const char *name = kind == Addx ? "addx"
                : kind == Subx          ? "subx"
                : kind == Abcd          ? "abcd"
                : kind == Sbcd          ? "sbcd"
                                        : "cmpm";
        text = std::format("{}{} {},{}", name, suffix(w), eaName(mode | n, w),
                           eaName(mode | dn, w));
        break;
    }
    case Exg: {
        unsigned mode = (op >> 3) & 31;
        text = std::format("exg {}{},{}{}", mode == 9 ? 'a' : 'd', dn, mode == 8 ? 'd' : 'a', n);
        break;
    }
    case Mul:
    case Div:
        text = std::format("{}{}.w {},{}", kind == Mul ? "mul" : "div", op & 0x100 ? 's' : 'u',
                           eaName(ea, 2), dr);
        break;
    case Shift: {
        bool mem = w == 8;
        constexpr const char *names[] = { "as", "ls", "rox", "ro" };
        text = std::format("{}{}{} ", names[mem ? (op >> 9) & 3 : (op >> 3) & 3],
                           op & 0x100 ? 'l' : 'r', suffix(mem ? 2 : w));
        text += mem ? eaName(ea, 2)
                    : std::format("{},d{}", op & 32 ? dr : std::format("#{}", dn ? dn : 8), n);
        break;
    }
    }
    return { start, pos - start, std::move(text) };
}
} // namespace mkit
