# SPDX-License-Identifier: GPL-3.0-or-later
import base64
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def mcp_test(program, rom):
    def request(i, method, params):
        return {"jsonrpc": "2.0", "id": i, "method": method, "params": params}

    def tool(i, name, **arguments):
        return request(i, "tools/call", {"name": name, "arguments": arguments})

    messages = [
        request(1, "initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                  "clientInfo": {"name": "test", "version": "1"}}),
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        request(2, "tools/list", {}),
        tool(3, "registers"),
        tool(4, "loadRom", path=str(rom)),
        tool(5, "setBreakpoint", address=0x202, enabled=True),
        tool(6, "runFrames", count=1),
        tool(7, "stepInstructions", count=1),
        tool(8, "setBreakpoint", address=0x202, enabled=False),
        tool(9, "loadRom", path=str(rom) + ".missing"),
        tool(10, "runFrames", count=2),
        tool(11, "captureScreen"),
        tool(12, "readMemory", address=0x200, length=4),
        tool(13, "disassemble", address=0x200, count=2),
        tool(14, "runFrames", count=-1),
        request(15, "ping", {}),
        request(16, "tools/list", {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                                              "io.modelcontextprotocol/clientCapabilities": {}}}),
        tool(17, "listMemoryRegions"),
        tool(18, "readRegion", region="cartridge", offset=0x200, length=4),
        tool(19, "readRegion", region="cartridge", offset=1023, length=2),
        tool(20, "findBytes", region="cartridge", offset=0x201, length=5, pattern="5280"),
        tool(21, "findBytes", region="workRam", offset=0, length=300, pattern="0000"),
        tool(22, "findBytes", region="vram", offset=0, length=32, pattern="g0"),
        tool(23, "videoState"),
        tool(24, "listSprites"),
        tool(25, "traceInstructions", count=2),
        tool(26, "setButton", button="left", pressed=True),
        tool(27, "pressButtons", buttons="left+b", frames=1),
        tool(28, "readMemory", address=0xa10003, length=1),
        tool(29, "pressButtons", buttons="start+invalid", frames=5),
        tool(30, "captureAudio"),
        tool(31, "setControllerButton", port=2, button="right", pressed=True),
        tool(32, "readMemory", address=0xa10005, length=1),
        tool(33, "readRegion", region="z80Ram", offset=8190, length=2),
        tool(34, "setBreakpoint", address=0x204, enabled=True),
        tool(35, "pressButtons", buttons="b", frames=2),
        tool(36, "readMemory", address=0xa10003, length=1),
    ]
    data = "".join(json.dumps(msg) + "\n" for msg in messages)
    output = subprocess.run([program], input=data, capture_output=True, text=True, timeout=20, check=True)
    replies = {r["id"]: r["result"] for r in map(json.loads, output.stdout.splitlines())}
    assert len(replies) == 36 and replies[1]["protocolVersion"] == "2025-11-25"
    names = {t["name"] for t in replies[2]["tools"]}
    assert {"loadRom", "runFrames", "captureScreen", "setBreakpoint"} <= names
    assert not any("session" in json.dumps(t).lower() for t in replies[2]["tools"])
    assert replies[3]["isError"] and replies[9]["isError"] and replies[14]["isError"]
    assert replies[4]["structuredContent"]["pc"] == 0x200
    assert replies[6]["structuredContent"]["breakpoint"] and replies[6]["structuredContent"]["pc"] == 0x202
    assert replies[7]["structuredContent"]["d"][0] == 2 and replies[10]["structuredContent"]["frame"] == 2
    png = base64.b64decode(next(c["data"] for c in replies[11]["content"] if c["type"] == "image"))
    assert png[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", png[16:24]) == (256, 224)
    assert replies[12]["structuredContent"]["bytes"] == [0x70, 1, 0x52, 0x80]
    assert replies[13]["structuredContent"]["instructions"][1]["text"] == "addq.l #1,d0"
    assert replies[16]["resultType"] == "complete"
    def result(i):
        assert not replies[i].get("isError"), replies[i]
        return replies[i]["structuredContent"]
    assert {r["name"]: r["size"] for r in result(17)["regions"]} == {
        "cartridge": 1024, "workRam": 65536, "z80Ram": 8192, "vram": 65536, "cram": 128, "vsram": 80}
    assert result(18)["hex"] == "70015280" and replies[19]["isError"]
    assert result(20)["offsets"] == [0x202] and not result(20)["truncated"]
    assert result(21)["offsets"] == list(range(256)) and result(21)["truncated"] and replies[22]["isError"]
    assert len(result(23)["registers"]) == 32 and result(23)["planeColumns"] == 32
    assert result(24)["sprites"][0]["x"] == -128 and result(24)["sprites"][0]["link"] == 0
    assert [s["cycles"] for s in result(25)["steps"]] == [10, 10]
    assert result(27)["framesRun"] == 1 and result(28)["bytes"] == [0x7b] and replies[29]["isError"]
    assert result(30)["frame"] == 3 and len(bytes.fromhex(result(30)["hex"])) % 4 == 0
    assert len(bytes.fromhex(result(30)["hex"])) > 2000 and result(30)["format"] == "s16le"
    assert result(32)["bytes"] == [0x77] and result(33)["hex"] == "0000"
    assert result(35)["breakpoint"] and result(35)["framesRun"] == 0 and result(36)["bytes"] == [0x7b]


with tempfile.TemporaryDirectory() as directory:
    rom = Path(directory) / "generated.bin"
    data = bytearray(1024)
    struct.pack_into(">II", data, 0, 0xff8000, 0x200)
    struct.pack_into(">HHH", data, 0x200, 0x7001, 0x5280, 0x60fe)
    rom.write_bytes(data)
    mode, program = sys.argv[1:]
    if mode == "mcp":
        mcp_test(program, rom)
    elif mode == "sdl":
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", SDL_RENDER_DRIVER="software")
        subprocess.run([program, rom, "--frames", "3"], env=env, check=True, timeout=10)
    else:
        result = subprocess.run([program, rom, "--debug"], input="break 0x202\nrun 1\nstep\ndis 0x200 2\nquit\n",
                                capture_output=True, text=True, check=True, timeout=10)
        assert "PC=00000202" in result.stdout and "D0=00000002" in result.stdout and "addq.l #1,d0" in result.stdout
