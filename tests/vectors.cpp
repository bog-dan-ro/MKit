// SPDX-License-Identifier: GPL-3.0-or-later
// Reads the public SingleStepTests/m68000 v1 binary format directly.
#include "mkit/M68000.h"
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace mkit;
class Reader
{
    std::ifstream file_;

public:
    explicit Reader(const std::filesystem::path &path) : file_(path, std::ios::binary)
    {
        if (!file_)
            throw std::runtime_error("Cannot open " + path.string());
    }
    unsigned integer(unsigned size = 4)
    {
        uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i) {
            int byte = file_.get();
            if (byte == EOF)
                throw std::runtime_error("Truncated vector file");
            value |= uint32_t(byte) << (i * 8);
        }
        return value;
    }
    unsigned block(uint32_t magic)
    {
        unsigned length = integer();
        if (integer() != magic || length < 8)
            throw std::runtime_error("Invalid vector block");
        return length - 8;
    }
    std::string string()
    {
        auto length = integer();
        if (length > 4096)
            throw std::runtime_error("Invalid vector name");
        std::string name(length, '\0');
        file_.read(name.data(), length);
        return name;
    }
    void skip(unsigned size)
    {
        file_.ignore(size);
    }
};
class FlatBus final : public M68kBus
{
    std::vector<uint8_t> bytes_ = std::vector<uint8_t>(1 << 24);
    std::vector<uint32_t> touched_;
    uint8_t ioRead8(uint32_t a) override
    {
        return bytes_[a];
    }
    uint8_t ioPeek8(uint32_t a) const override
    {
        return bytes_[a];
    }
    void ioWrite8(uint32_t a, uint8_t value) override
    {
        touched_.push_back(a);
        bytes_[a] = value;
    }

public:
    void clear()
    {
        for (auto a : touched_)
            bytes_[a] = 0;
        touched_.clear();
    }
};
struct State
{
    M68kRegisters regs;
    std::vector<std::pair<uint32_t, uint16_t>> words;
    explicit State(Reader &r)
    {
        r.block(0x01234567);
        for (auto &d : regs.d)
            d = r.integer();
        for (unsigned i = 0; i < 7; ++i)
            regs.a[i] = r.integer();
        regs.usp = r.integer();
        regs.ssp = r.integer();
        regs.sr = r.integer();
        regs.a[7] = regs.sr & 0x2000 ? regs.ssp : regs.usp;
        regs.pc = r.integer() - 4; // corpus PC points beyond the two-word prefetch queue
        r.skip(8);
        for (unsigned i = 0, n = r.integer(); i < n; ++i) {
            auto address = r.integer();
            words.emplace_back(address, r.integer(2));
        }
    }
};
struct Results
{
    unsigned total{}, state{}, timing{};
};
Results audit(const std::filesystem::path &path, FlatBus &bus)
{
    Reader input(path);
    if (input.integer() != 0x1a3f5d71)
        throw std::runtime_error("Invalid vector header");
    Results result{ input.integer() };
    M68000 cpu(bus);
    for (unsigned i = 0; i < result.total; ++i) {
        input.block(0xabc12367);
        input.block(0x89abcdef);
        auto name = input.string();
        State initial(input), final(input);
        auto length = input.block(0x456789ab);
        unsigned clocks = input.integer();
        input.skip(length - 4);
        for (auto [addr, v] : initial.words)
            bus.write16(addr, v);
        const bool stop = bus.read16(initial.regs.pc) == 0x4e72 && (initial.regs.sr & 0x2000);
        cpu.setRegisters(initial.regs);
        auto actualTime = cpu.step();
        auto got = cpu.registers();
        auto &want = final.regs;
        // STOP suspends prefetch. The corpus then records the resume PC itself.
        if (stop)
            want.pc += 4;
        bool good = got.stopped == stop && !got.halted && got.d == want.d && got.a == want.a
                && got.usp == want.usp && got.ssp == want.ssp && got.pc == want.pc
                && got.sr == want.sr;
        for (auto [addr, v] : final.words)
            good &= bus.read16(addr) == v;
        if (!good && result.state == i) {
            std::cerr << std::format("{} #{} {}: PC {:x}/{:x}, SR {:04x}/{:04x}, SP {:x}/{:x}",
                                     path.filename().string(), i, name, got.pc, want.pc, got.sr,
                                     want.sr, got.a[7], want.a[7]);
            for (auto [addr, v] : final.words)
                if (auto g = bus.read16(addr); g != v)
                    std::cerr << std::format(" [${:x}]={:04x}/{:04x}", addr, g, v);
            std::cerr << '\n';
        }
        if (actualTime != clocks && result.timing == i)
            std::cerr << std::format("{} #{} {}: cycles {}/{}\n", path.filename().string(), i, name,
                                     actualTime, clocks);
        result.state += good;
        result.timing += actualTime == clocks;
        bus.clear();
    }
    return result;
}
} // namespace
int main(int argc, char **argv)
{
    try {
        if (argc < 2)
            throw std::invalid_argument("Usage: mkit-vectors v1-directory | file.json.bin ...");
        std::vector<std::filesystem::path> paths;
        for (int i = 1; i < argc; ++i) {
            if (std::filesystem::is_directory(argv[i])) {
                for (const auto &f : std::filesystem::directory_iterator(argv[i]))
                    if (f.path().filename().string().ends_with(".json.bin"))
                        paths.push_back(f.path());
            } else
                paths.emplace_back(argv[i]);
        }
        if (paths.empty())
            throw std::invalid_argument("No vector files found");
        std::ranges::sort(paths);
        FlatBus bus;
        Results total;
        for (auto &path : paths) {
            auto r = audit(path, bus);
            std::cout << std::format("{} state {}/{} cycles {}/{}\n", path.filename().string(),
                                     r.state, r.total, r.timing, r.total);
            total.total += r.total;
            total.state += r.state;
            total.timing += r.timing;
        }
        std::cout << std::format("Total state {}/{} cycles {}/{}\n", total.state, total.total,
                                 total.timing, total.total);
        return total.state != total.total || total.timing != total.total;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
