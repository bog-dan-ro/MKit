// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace zxkit {
class StateWriter;
class StateReader;
} // namespace zxkit

namespace mkit {

// The 68000 drives 24 address pins. Direct pages contain bytes in bus order.
class M68kBus
{
public:
    M68kBus() = default;
    M68kBus(const M68kBus &) = delete;
    M68kBus &operator=(const M68kBus &) = delete;
    virtual ~M68kBus() = default;
    uint8_t read8(uint32_t address);
    uint16_t read16(uint32_t address);
    uint32_t read32(uint32_t address);
    void write8(uint32_t address, uint8_t value);
    void write16(uint32_t address, uint16_t value);
    void write32(uint32_t address, uint32_t value);
    uint8_t peek8(uint32_t address) const;

protected:
    // Backing storage must outlive the mapping.
    void mapRom(uint8_t page, std::span<const uint8_t, 65536> bytes);
    void mapRam(uint8_t page, std::span<uint8_t, 65536> bytes);
    virtual uint8_t ioRead8(uint32_t address) = 0;
    virtual uint16_t ioRead16(uint32_t address);
    virtual void ioWrite8(uint32_t address, uint8_t value) = 0;
    virtual void ioWrite16(uint32_t address, uint16_t value);
    virtual uint8_t ioPeek8(uint32_t address) const = 0;

public:
    // A device may supply a vector, or use the processor's autovector.
    virtual unsigned acknowledge(unsigned level)
    {
        return 24 + level;
    }
    virtual void resetDevices() { }

private:
    friend class M68000;
    uint16_t readPage16(uint32_t address);
    std::array<const uint8_t *, 256> reads_{};
    std::array<uint8_t *, 256> writes_{};
};

struct M68kRegisters
{
    std::array<uint32_t, 8> d{}, a{};
    uint32_t pc{}, usp{}, ssp{};
    uint16_t sr = 0x2700;
    bool stopped{}, halted{};
};

struct Instruction
{
    uint32_t address{};
    unsigned length{};
    std::string text;
};

class M68000
{
public:
    explicit M68000(M68kBus &bus) : bus_(bus) { }
    void reset();
    unsigned step();
    void runUntil(uint64_t deadline);
    void setInterruptLevel(unsigned level);
    uint64_t cycles() const
    {
        return cycles_;
    }
    uint32_t pc() const
    {
        return r_.pc;
    }
    M68kRegisters registers() const;
    void setRegisters(const M68kRegisters &registers);
    Instruction disassemble(uint32_t address) const;
    // Complete processor state, including the cycle counter and pending interrupts.
    void saveState(zxkit::StateWriter &writer) const;
    void loadState(zxkit::StateReader &reader);

private:
    struct Operand
    {
        unsigned kind;
        uint32_t value;
    };
    unsigned execute(uint16_t op);
    Operand resolve(unsigned ea, unsigned size);
    [[noreturn]] void moveWriteFault(unsigned src, unsigned dst, unsigned size, uint32_t address,
                                     uint32_t value);
    uint32_t read(Operand operand, unsigned size);
    void write(Operand operand, unsigned size, uint32_t value);
    uint32_t load(uint32_t address, unsigned size);
    void store(uint32_t address, unsigned size, uint32_t value);
    uint16_t nextWord();
    uint32_t nextLong();
    uint32_t pop(unsigned size);
    void push(unsigned size, uint32_t value);
    void status(uint16_t sr);
    void logical(uint32_t value, unsigned size);
    uint32_t arithmetic(uint32_t dst, uint32_t src, unsigned size, bool subtract,
                        bool extend = false, bool compare = false);
    uint32_t decimal(uint32_t dst, uint32_t src, bool subtract);
    bool condition(unsigned cc) const;
    unsigned exception(unsigned vector, uint32_t returnPc, unsigned level = 0);
    M68kBus &bus_;
    M68kRegisters r_{};
    uint64_t cycles_{};
    uint32_t instructionPc_{};
    uint16_t opcode_{};
    unsigned irq_{};
    bool nmi_{}, tracePending_{};
};
} // namespace mkit
