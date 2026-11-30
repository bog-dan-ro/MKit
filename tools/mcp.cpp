// SPDX-License-Identifier: GPL-3.0-or-later
#include "mkit/MegaDrive.h"
#include <mcp++/mcp.hpp>
#include <mcp++/json/boost.hpp>
#include <png.h>
#include <algorithm>
#include <charconv>
#include <format>
#include <iostream>
#include <optional>
#include <ranges>
#include <stdexcept>

namespace {
using namespace mkit;
namespace json = boost::json;
using Object = json::object;
using Array = json::array;
using Value = json::value;
using namespace std::literals;
constexpr std::array regionNames{ "cartridge"sv, "workRam"sv, "z80Ram"sv,
                                  "vram"sv,      "cram"sv,    "vsram"sv };
constexpr std::array buttonNames{ "up"sv, "down"sv, "left"sv, "right"sv,
                                  "a"sv,  "b"sv,    "c"sv,    "start"sv };
template <class E, size_t N>
E lookup(const std::array<std::string_view, N> &names, std::string_view name)
{
    auto it = std::ranges::find(names, name);
    if (it == names.end())
        throw std::invalid_argument("Unknown name: " + std::string(name));
    return E(it - names.begin());
}
std::string hex(std::span<const uint8_t> bytes)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}
std::vector<uint8_t> parseHex(std::string_view pattern)
{
    if (pattern.empty() || pattern.size() > 512 || (pattern.size() & 1))
        throw std::invalid_argument("Provide 1 to 256 bytes as hexadecimal pairs");
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i < pattern.size(); i += 2) {
        uint8_t byte;
        const char *begin = pattern.data() + i, *end = begin + 2;
        auto [pos, ec] = std::from_chars(begin, end, byte, 16);
        if (pos != end || ec != std::errc{})
            throw std::invalid_argument("Invalid hexadecimal byte");
        bytes.push_back(byte);
    }
    return bytes;
}
int range(int value, int min, int max)
{
    if (value < min || value > max)
        throw std::invalid_argument(std::format("Value must be between {} and {}", min, max));
    return value;
}
Object state(const MegaDrive &md)
{
    const auto r = md.registers();
    Array d, a;
    for (auto value : r.d)
        d.emplace_back(value);
    for (auto value : r.a)
        a.emplace_back(value);
    return { { "pc", r.pc },
             { "sr", r.sr },
             { "d", std::move(d) },
             { "a", std::move(a) },
             { "usp", r.usp },
             { "ssp", r.ssp },
             { "stopped", r.stopped },
             { "halted", r.halted },
             { "z80Pc", md.z80Pc() },
             { "frame", md.frames() },
             { "frameRateHz", md.frameRate() },
             { "cycles", md.cycles() },
             { "width", md.width() },
             { "height", md.height() },
             { "region",
               md.region() == Region::Europe        ? "E"
                       : md.region() == Region::USA ? "U"
                                                    : "J" } };
}
Object advance(MegaDrive &md, int count)
{
    auto start = md.frames();
    bool hit = false;
    for (int i = range(count, 1, 3600); i; --i)
        if (!md.runFrame()) {
            hit = true;
            break;
        }
    auto result = state(md);
    result["breakpoint"] = hit;
    result["framesRun"] = md.frames() - start;
    return result;
}
std::string screenshot(const MegaDrive &md)
{
    std::vector<uint8_t> rgb;
    rgb.reserve(md.width() * md.height() * 3);
    for (unsigned y = 0; y < md.height(); ++y)
        for (auto pixel : md.pixels().subspan(y * 320, md.width())) {
            rgb.push_back(pixel >> 16);
            rgb.push_back(pixel >> 8);
            rgb.push_back(pixel);
        }
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = md.width();
    image.height = md.height();
    image.format = PNG_FORMAT_RGB;
    size_t size = 0;
    if (!png_image_write_to_memory(&image, nullptr, &size, 0, rgb.data(), 0, nullptr))
        throw std::runtime_error(image.message);
    std::vector<uint8_t> png(size);
    if (!png_image_write_to_memory(&image, png.data(), &size, 0, rgb.data(), 0, nullptr))
        throw std::runtime_error(image.message);
    static constexpr std::string_view alphabet =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        uint32_t v = uint32_t(png[i]) << 16;
        if (i + 1 < size)
            v |= uint32_t(png[i + 1]) << 8;
        if (i + 2 < size)
            v |= png[i + 2];
        out += alphabet[v >> 18];
        out += alphabet[(v >> 12) & 63];
        out += i + 1 < size ? alphabet[(v >> 6) & 63] : '=';
        out += i + 2 < size ? alphabet[v & 63] : '=';
    }
    return out;
}
class Tools
{
    SharedMegaDrive machine_;
    template <class F> std::string command(F fn)
    {
        try {
            if (!machine_)
                throw std::runtime_error("Load a cartridge with loadRom first");
            auto guard = machine_.writeLock();
            return json::serialize(fn(*guard));
        } catch (const std::exception &e) {
            return json::serialize(Object{ { "error", e.what() } });
        }
    }

public:
    void open(const std::filesystem::path &path)
    {
        machine_ = safe::makeShared<MegaDrive>(path);
    }
    [[= mcp::tool_t{ "Load a local raw Mega Drive cartridge and reset the machine." }]] std::string
            loadRom(std::string_view path)
    {
        try {
            open(std::filesystem::path(path));
            return registers();
        } catch (const std::exception &e) {
            return json::serialize(Object{ { "error", e.what() } });
        }
    }
    [[= mcp::tool_t{ "Read the 68000 registers, Z80 PC and video timing." }]] std::string
            registers()
    {
        return command(state);
    }
    [[= mcp::tool_t{ "Reset the loaded cartridge." }]] std::string reset()
    {
        return command([](MegaDrive &m) {
            m.reset();
            return state(m);
        });
    }
    [[= mcp::tool_t{ "Execute 1 to 100000 CPU steps, advancing the console clock." }]] std::string
            stepInstructions(int count)
    {
        return command([&](MegaDrive &m) {
            for (int i = range(count, 1, 100000); i; --i)
                m.step();
            return state(m);
        });
    }
    [[= mcp::tool_t{ "Run up to 3600 frames, stopping at an execution breakpoint." }]] std::string
            runFrames(int count)
    {
        return command([&](MegaDrive &m) { return advance(m, count); });
    }
    [[= mcp::tool_t{
            "Read 1 to 4096 bytes without triggering memory-mapped devices." }]] std::string
            readMemory(int address, int length)
    {
        return command([&](MegaDrive &m) {
            range(address, 0, 0xffffff);
            range(length, 1, 4096);
            Array bytes;
            for (int i = 0; i < length; ++i)
                bytes.emplace_back(m.peek(address + i));
            return Object{ { "address", address }, { "bytes", std::move(bytes) } };
        });
    }
    [[= mcp::tool_t{ "Write one byte to the 68000 work RAM." }]] std::string writeRam(int address,
                                                                                      int value)
    {
        return command([&](MegaDrive &m) {
            m.pokeRam(address, range(value, 0, 255));
            return Object{ { "address", address }, { "value", value } };
        });
    }
    [[= mcp::tool_t{
            "Disassemble 1 to 256 instructions starting at a 24-bit byte address." }]] std::string
            disassemble(int address, int count)
    {
        return command([&](MegaDrive &m) {
            range(address, 0, 0xffffff);
            range(count, 1, 256);
            Array lines;
            for (int i = 0; i < count; ++i) {
                auto ins = m.disassemble(address);
                lines.emplace_back(Object{
                        { "address", address }, { "size", ins.length }, { "text", ins.text } });
                address = (address + ins.length) & 0xffffff;
            }
            return Object{ { "instructions", std::move(lines) } };
        });
    }
    [[= mcp::tool_t{
            "Enable or remove a 68000 execution breakpoint, and list all breakpoints." }]] std::
            string setBreakpoint(int address, bool enabled)
    {
        return command([&](MegaDrive &m) {
            range(address, 0, 0xffffff);
            if (enabled)
                m.addBreakpoint(address);
            else
                m.removeBreakpoint(address);
            Array list;
            for (auto v : m.breakpoints())
                list.emplace_back(v);
            return Object{ { "addresses", std::move(list) } };
        });
    }
    [[= mcp::tool_t{
            "Press or release a controller button: up, down, left, right, a, b, c, start." }]] std::
            string setButton(std::string_view button, bool pressed)
    {
        return command([&](MegaDrive &m) {
            m.setButton(lookup<Button>(buttonNames, button), pressed);
            return Object{ { "button", button }, { "pressed", pressed } };
        });
    }
    [[= mcp::tool_t{ "Capture the current active display as a PNG image." }]] std::string
            captureScreen()
    {
        return command([](MegaDrive &m) {
            return Object{ { "frame", m.frames() },
                           { "width", m.width() },
                           { "height", m.height() },
                           { "png", screenshot(m) } };
        });
    }
    [[= mcp::tool_t{
            "List physical memory regions and byte lengths. Offsets start at zero." }]] std::string
            listMemoryRegions()
    {
        return command([](MegaDrive &m) {
            Array regions;
            for (size_t i = 0; i < regionNames.size(); ++i)
                regions.emplace_back(Object{ { "name", regionNames[i] },
                                             { "size", m.regionSize(MemoryRegion(i)) } });
            return Object{ { "regions", std::move(regions) } };
        });
    }
    [[= mcp::tool_t{
            "Read up to 65536 physical bytes as hex from cartridge, workRam, z80Ram, vram, cram or "
            "vsram. VDP words are big-endian. Reads have no device side effects." }]] std::string
            readRegion(std::string_view region, int offset, int length)
    {
        return command([&](MegaDrive &m) {
            auto id = lookup<MemoryRegion>(regionNames, region);
            auto bytes = m.readRegion(id, range(offset, 0, int(m.regionSize(id))),
                                      range(length, 1, 65536));
            return Object{ { "region", region },
                           { "offset", offset },
                           { "frame", m.frames() },
                           { "hex", hex(bytes) } };
        });
    }
    [[= mcp::tool_t{
            "Find exact hexadecimal byte pairs within a physical region range. Returns up to 256 "
            "offsets and reports truncation. Overlapping matches are included." }]] std::string
            findBytes(std::string_view region, int offset, int length, std::string_view pattern)
    {
        return command([&](MegaDrive &m) {
            auto id = lookup<MemoryRegion>(regionNames, region);
            auto needle = parseHex(pattern);
            int size = int(m.regionSize(id));
            auto data = m.readRegion(id, range(offset, 0, size), range(length, 1, size));
            Array matches;
            bool truncated = false;
            for (auto it = data.begin(); it != data.end();) {
                auto match = std::search(it, data.end(), needle.begin(), needle.end());
                if (match == data.end())
                    break;
                if (matches.size() == 256) {
                    truncated = true;
                    break;
                }
                matches.emplace_back(offset + int(match - data.begin()));
                it = match + 1;
            }
            return Object{ { "frame", m.frames() },
                           { "offsets", std::move(matches) },
                           { "truncated", truncated } };
        });
    }
    [[= mcp::tool_t{ "Inspect the current VDP registers, plane geometry, table addresses in VRAM "
                     "and scanline timing." }]] std::string videoState()
    {
        return command([](MegaDrive &m) {
            auto v = m.videoState();
            Array regs;
            for (auto byte : v.registers)
                regs.emplace_back(byte);
            return Object{ { "registers", std::move(regs) },
                           { "frame", m.frames() },
                           { "width", m.width() },
                           { "height", m.height() },
                           { "scanline", v.scanline },
                           { "masterTickInLine", v.tick },
                           { "planeA", v.planeA },
                           { "planeB", v.planeB },
                           { "window", v.window },
                           { "spriteTable", v.sprites },
                           { "horizontalScroll", v.horizontalScroll },
                           { "planeColumns", v.columns },
                           { "planeRows", v.rows },
                           { "windowColumns", v.windowColumns } };
        });
    }
    [[= mcp::tool_t{ "Decode the linked sprite table, including off-screen sprites. Coordinates "
                     "are signed screen pixels and dimensions are in 8-pixel tiles." }]] std::string
            listSprites()
    {
        return command([](MegaDrive &m) {
            Array sprites;
            for (const auto &s : m.videoSprites())
                sprites.emplace_back(Object{ { "index", s.index },
                                             { "link", s.link },
                                             { "x", s.x },
                                             { "y", s.y },
                                             { "columns", s.columns },
                                             { "rows", s.rows },
                                             { "tile", s.tile },
                                             { "palette", s.palette },
                                             { "flipX", s.flipX },
                                             { "flipY", s.flipY },
                                             { "priority", s.priority } });
            return Object{ { "frame", m.frames() }, { "sprites", std::move(sprites) } };
        });
    }
    [[= mcp::tool_t{ "Hold a controller chord such as left+b for 1 to 3600 frames or until a "
                     "breakpoint. Restores the previous button state on return." }]] std::string
            pressButtons(std::string_view buttons, int frames)
    {
        return command([&](MegaDrive &m) {
            range(frames, 1, 3600);
            unsigned add = 0;
            for (auto part : buttons | std::views::split('+')) {
                auto button =
                        lookup<Button>(buttonNames, std::string_view(part.begin(), part.end()));
                add |= 1u << unsigned(button);
            }
            if (!add)
                throw std::invalid_argument("Provide at least one button");
            add &= ~unsigned(m.buttons());
            struct Restore
            {
                MegaDrive &md;
                unsigned mask;
                ~Restore()
                {
                    for (unsigned i = 0; i < buttonNames.size(); ++i)
                        if (mask & (1u << i))
                            md.setButton(Button(i), false);
                }
            } restore{ m, add };
            for (unsigned i = 0; i < buttonNames.size(); ++i)
                if (add & (1u << i))
                    m.setButton(Button(i), true);
            return advance(m, frames);
        });
    }
    [[= mcp::tool_t{ "Press or release a button on controller port 1 or 2. Set both pads before "
                     "runFrames to test simultaneous play." }]] std::string
            setControllerButton(int port, std::string_view button, bool pressed)
    {
        return command([&](MegaDrive &m) {
            m.setButton(lookup<Button>(buttonNames, button), pressed, range(port, 1, 2));
            return Object{ { "port", port }, { "button", button }, { "pressed", pressed } };
        });
    }
    [[= mcp::tool_t{ "Trace 1 to 256 CPU steps, with the pre-step PC and status, disassembly, and "
                     "cycles consumed. Returns the final register state." }]] std::string
            traceInstructions(int count)
    {
        return command([&](MegaDrive &m) {
            Array trace;
            for (int i = range(count, 1, 256); i; --i) {
                auto before = m.registers();
                auto cycles = m.cycles();
                auto instruction = m.disassemble(before.pc);
                m.step();
                trace.emplace_back(Object{ { "pc", before.pc },
                                           { "sr", before.sr },
                                           { "stopped", before.stopped },
                                           { "halted", before.halted },
                                           { "text", instruction.text },
                                           { "cycles", m.cycles() - cycles } });
            }
            return Object{ { "steps", std::move(trace) }, { "state", state(m) } };
        });
    }
    [[= mcp::tool_t{ "Read stereo PCM for the most recently completed frame as interleaved signed "
                     "16-bit little-endian samples in hex." }]] std::string captureAudio()
    {
        return command([](MegaDrive &m) {
            std::vector<uint8_t> pcm;
            for (int16_t value : m.audio()) {
                uint16_t bits = uint16_t(value);
                pcm.push_back(uint8_t(bits));
                pcm.push_back(uint8_t(bits >> 8));
            }
            return Object{ { "frame", m.frames() },
                           { "sampleRate", m.sampleRate() },
                           { "channels", 2 },
                           { "format", "s16le" },
                           { "hex", hex(pcm) } };
        });
    }
};
Value error(Value id, int code, std::string_view message)
{
    return Object{ { "jsonrpc", "2.0" },
                   { "id", std::move(id) },
                   { "error", Object{ { "code", code }, { "message", message } } } };
}
class Protocol
{
    mcp::server<mcp::boost_backend> server_{ "mkit-mcp", "0.1.0" };
    bool initialized_{};

public:
    explicit Protocol(Tools &tools)
    {
        server_.expose(tools);
    }
    Value catalog() const
    {
        return server_.list_tools();
    }
    std::optional<Value> dispatch(Value req)
    {
        if (!req.is_object())
            return error(nullptr, -32600, "Expected a request object");
        auto &obj = req.as_object();
        Value id = obj.contains("id") ? obj.at("id") : Value(nullptr);
        if (!obj.contains("method") || !obj.at("method").is_string() || !obj.contains("jsonrpc")
            || obj.at("jsonrpc") != "2.0"
            || (obj.contains("id") && !id.is_int64() && !id.is_uint64() && !id.is_string()))
            return error(nullptr, -32600, "Invalid JSON-RPC request");
        if (!obj.contains("id"))
            return {};
        auto method = obj.at("method").as_string();
        if (!obj.contains("params"))
            obj["params"] = Object{};
        if (!obj.at("params").is_object())
            return error(id, -32602, "Expected an object for params");
        auto &params = obj.at("params").as_object();
        if (method == "initialize") {
            if (initialized_)
                return error(id, -32600, "Already initialized");
            if (!params.contains("protocolVersion") || !params.at("protocolVersion").is_string()
                || !params.contains("capabilities") || !params.at("capabilities").is_object()
                || !params.contains("clientInfo") || !params.at("clientInfo").is_object())
                return error(id, -32602, "Invalid initialization parameters");
            std::string_view version = "2025-11-25";
            for (auto v : { "2024-11-05"sv, "2025-03-26"sv, "2025-06-18"sv, "2025-11-25"sv })
                if (params.at("protocolVersion").as_string() == v)
                    version = v;
            initialized_ = true;
            return Object{ { "jsonrpc", "2.0" },
                           { "id", id },
                           { "result",
                             Object{ { "protocolVersion", version },
                                     { "capabilities", Object{ { "tools", Object{} } } },
                                     { "serverInfo",
                                       Object{ { "name", "mkit-mcp" }, { "version", "0.1.0" } } },
                                     { "instructions",
                                       "One Mega Drive per process. Load a cartridge, then step or "
                                       "run frames to advance it." } } } };
        }
        if (method == "ping")
            return Object{ { "jsonrpc", "2.0" }, { "id", id }, { "result", Object{} } };
        if (!params.contains("_meta"))
            params["_meta"] = Object{};
        if (!params.at("_meta").is_object())
            return error(id, -32602, "Invalid metadata");
        auto &meta = params.at("_meta").as_object();
        bool legacy = !meta.contains("io.modelcontextprotocol/protocolVersion");
        if (legacy) {
            if (!initialized_)
                return error(id, -32000, "Initialize first");
            meta["io.modelcontextprotocol/protocolVersion"] = "2026-07-28";
            meta["io.modelcontextprotocol/clientCapabilities"] = Object{};
        }
        auto response = server_.dispatch(req);
        if (!response || !response->as_object().contains("result"))
            return response;
        auto &result = response->at("result").as_object();
        if (auto inner = result.if_contains("structuredContent")) {
            auto decoded = json::parse(inner->at("result").as_string()).as_object();
            Array content;
            if (auto png = decoded.if_contains("png")) {
                content.emplace_back(Object{ { "type", "image" },
                                             { "mimeType", "image/png" },
                                             { "data", std::move(*png) } });
                decoded.erase("png");
            }
            content.emplace_back(
                    Object{ { "type", "text" }, { "text", json::serialize(decoded) } });
            result["isError"] = decoded.contains("error");
            result["structuredContent"] = std::move(decoded);
            result["content"] = std::move(content);
        }
        if (legacy) {
            for (auto key : { "_meta", "resultType", "ttlMs", "cacheScope" })
                result.erase(key);
        }
        return response;
    }
};
} // namespace
int main(int argc, char **argv)
{
    try {
        Tools tools;
        Protocol protocol(tools);
        if (argc == 2 && std::string_view(argv[1]) == "--list-tools") {
            std::cout << json::serialize(protocol.catalog()) << '\n';
            return 0;
        }
        if (argc > 2)
            throw std::invalid_argument("Usage: mkit-mcp [ROM | --list-tools]");
        if (argc == 2)
            tools.open(argv[1]);
        std::string line;
        bool oversized = false;
        for (char ch; std::cin.get(ch);) {
            if (ch != '\n') {
                if (line.size() < 1024 * 1024)
                    line += ch;
                else
                    oversized = true;
                continue;
            }
            std::optional<Value> response;
            if (oversized)
                response = error(nullptr, -32600, "Request exceeds 1 MiB");
            else {
                boost::system::error_code ec;
                auto req = json::parse(line, ec);
                if (ec)
                    response = error(nullptr, -32700, "Parse error");
                else
                    response = protocol.dispatch(std::move(req));
            }
            if (response)
                std::cout << json::serialize(*response) << '\n' << std::flush;
            line.clear();
            oversized = false;
        }
    } catch (const std::exception &e) {
        std::cerr << "mkit-mcp: " << e.what() << '\n';
        return 1;
    }
}
