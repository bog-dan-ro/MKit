// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include <charconv>
#include <format>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace mkit;
namespace {
uint32_t number(std::string_view s)
{
    int base = 10;
    if (s.starts_with("0x")) {
        base = 16;
        s.remove_prefix(2);
    } else if (s.starts_with('$')) {
        base = 16;
        s.remove_prefix(1);
    }
    uint32_t v{};
    auto [end, error] = std::from_chars(s.begin(), s.end(), v, base);
    if (error != std::errc{} || end != s.end())
        throw std::invalid_argument("Expected a decimal or hexadecimal number");
    return v;
}
void regs(const MegaDrive &md)
{
    auto r = md.registers();
    for (unsigned n = 0; n < 8; ++n)
        std::cout << std::format("D{}={:08x} A{}={:08x}{}", n, r.d[n], n, r.a[n],
                                 n % 4 == 3 ? "\n" : "  ");
    std::cout << std::format("PC={:08x} SR={:04x} Z80 PC={:04x} cycles={} frame={}{}{}\n", r.pc,
                             r.sr, md.z80Pc(), md.cycles(), md.frames(), r.stopped ? " STOP" : "",
                             r.halted ? " HALT" : "");
}
void debug(MegaDrive &md)
{
    std::cout << "regs | step [count] | run [frames] | break address | delete address | breaks | "
                 "mem address [bytes] | dis [address [count]] | reset | quit\n";
    for (std::string line; std::cout << "mkit> " << std::flush && std::getline(std::cin, line);) {
        try {
            std::istringstream in(line);
            std::string cmd, a, b;
            in >> cmd >> a >> b;
            if (cmd == "quit" || cmd == "q")
                break;
            if (cmd.empty())
                continue;
            if (cmd == "regs")
                regs(md);
            else if (cmd == "step" || cmd == "s") {
                auto n = a.empty() ? 1 : number(a);
                while (n--)
                    md.step();
                regs(md);
            } else if (cmd == "run" || cmd == "r") {
                auto n = a.empty() ? 1 : number(a);
                while (n-- && md.runFrame()) { }
                regs(md);
            } else if (cmd == "break")
                md.addBreakpoint(number(a));
            else if (cmd == "delete")
                md.removeBreakpoint(number(a));
            else if (cmd == "breaks") {
                for (auto pc : md.breakpoints())
                    std::cout << std::format("${:06x}\n", pc);
            } else if (cmd == "reset")
                md.reset();
            else if (cmd == "mem") {
                auto addr = number(a), count = b.empty() ? 16 : number(b);
                while (count--)
                    std::cout << std::format("{:02x} ", md.peek(addr++));
                std::cout << '\n';
            } else if (cmd == "dis") {
                auto addr = a.empty() ? md.registers().pc : number(a),
                     count = b.empty() ? 8 : number(b);
                while (count--) {
                    auto ins = md.disassemble(addr);
                    std::cout << std::format("{:06x}  {}\n", addr, ins.text);
                    addr += ins.length;
                }
            } else
                std::cerr << "Unknown command\n";
        } catch (const std::exception &e) {
            std::cerr << e.what() << '\n';
        }
    }
}
void screen(const MegaDrive &md, const std::string &path)
{
    std::ofstream file(path, std::ios::binary);
    file << std::format("P6\n{} {}\n255\n", md.width(), md.height());
    for (unsigned y = 0; y < md.height(); ++y)
        for (auto pixel : md.pixels().subspan(y * 320, md.width()))
            for (unsigned shift : { 16, 8, 0 })
                file.put(char(pixel >> shift));
    if (!file)
        throw std::runtime_error("Could not write screenshot");
}
} // namespace
int main(int argc, char **argv)
{
    try {
        if (argc < 2 || std::string_view(argv[1]) == "--help") {
            std::cout << "mkit-run ROM [--frames N] [--region U|E|J] [--debug] [--screenshot "
                         "FILE.ppm]\n";
            return argc < 2;
        }
        unsigned frames = 1;
        bool debugger = false;
        std::string capture;
        Region region = Region::Auto;
        for (int i = 2; i < argc; ++i) {
            std::string_view arg(argv[i]);
            if (arg == "--debug")
                debugger = true;
            else if (i + 1 < argc && arg == "--frames")
                frames = number(argv[++i]);
            else if (i + 1 < argc && arg == "--screenshot")
                capture = argv[++i];
            else if (i + 1 < argc && arg == "--region") {
                std::string_view r(argv[++i]);
                if (r == "E")
                    region = Region::Europe;
                else if (r == "U")
                    region = Region::USA;
                else if (r == "J")
                    region = Region::Japan;
                else
                    throw std::invalid_argument("Unknown region");
            } else
                throw std::invalid_argument("Invalid argument: " + std::string(arg));
        }
        MegaDrive md(std::filesystem::path(argv[1]), region);
        if (debugger)
            debug(md);
        else
            for (unsigned i = 0; i < frames; ++i)
                md.runFrame();
        if (!capture.empty())
            screen(md, capture);
        regs(md);
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
