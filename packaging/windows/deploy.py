#!/usr/bin/env python3
"""Add SDL3 and the MinGW runtime DLLs to a Windows build of MKit.

Copyright (c) 2015-2026, BogDan Vatra. GPL-3.0-or-later.
"""
import argparse
import re
import shutil
import subprocess
from pathlib import Path

# DLLs that must come from SDL3 or MinGW, never from Windows
PACKAGED_DLL = re.compile(r"(sdl3|lib)", re.IGNORECASE)


def run(command):
    return subprocess.run([str(part) for part in command], check=True, capture_output=True,
                          text=True).stdout


def deploy_dlls(app, objdump, dll_paths):
    available = {}
    for directory in dll_paths:
        for dll in directory.glob("*.dll"):
            available.setdefault(dll.name.lower(), dll)
    present = {dll.name.lower() for dll in app.glob("*.dll")}
    pending = [path for path in app.rglob("*") if path.suffix.lower() in (".exe", ".dll")]
    system = set()
    while pending:
        binary = pending.pop()
        for name in re.findall(r"^\s*DLL Name: (\S+)", run([objdump, "-p", binary]), re.MULTILINE):
            if name.lower() in present:
                continue
            source = available.get(name.lower())
            if source is None:
                system.add(name)
                continue
            target = app / source.name
            shutil.copy2(source, target)
            present.add(name.lower())
            pending.append(target)
    missing = sorted(name for name in system if PACKAGED_DLL.match(name))
    if missing:
        raise SystemExit("Not found: " + ", ".join(missing))
    print("Windows DLLs:", ", ".join(sorted(system, key=str.lower)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("app", type=Path, help="the application folder")
    parser.add_argument("--dll-path", type=Path, action="append", default=[],
                        help="a directory of DLLs, e.g. SDL3 or the MinGW runtime")
    parser.add_argument("--objdump", default="x86_64-w64-mingw32-objdump")
    parser.add_argument("--strip", help="strip the binaries with this tool")
    args = parser.parse_args()

    deploy_dlls(args.app, args.objdump, args.dll_path)
    if args.strip:
        binaries = [path for path in args.app.rglob("*") if path.suffix.lower() in (".exe", ".dll")]
        run([args.strip, "--strip-unneeded", *binaries])


if __name__ == "__main__":
    main()
