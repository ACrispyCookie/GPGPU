#!/usr/bin/env python3
"""Build the contents of the demo SD card.

    tools/sd/make_sd.py [--manifest tools/sd/apps.txt] [--build build] [--out build/sd]

Reads a source manifest (tools/sd/apps.txt: programs by name, data files by host
path) and writes, into --out, everything a FAT32 card needs:

    BOOT.BIN   FSBL + bitstream + the UART monitor (bootgen); the board boots it
               when its boot switches select the SD card
    APPS.TXT   the manifest the monitor reads (software/host/xc7z020/gpgpu_sd.c)
    MENU.ELF   the menu program
    *.ELF      the programs (software programs:<p>:host, <p>_a9.elf)
    *.BIN      the data files, under 8.3 names (the BSP's FatFs has no long names)

Then copy the files of --out to the root of the card. Nothing here talks to
the board.

Checks: every file exists; every name is 8.3; a data file fits GMEM and does
not overlap the GMEM data (.rodata, .data, .bss) of any program on the card.
"""
from __future__ import annotations

import argparse
import re
import shutil
import struct
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DEFAULT_BOOTGEN = Path.home() / "Xilinx/2025.2/Vitis/bin/bootgen"

GMEM_BASE = 0x04800000  # architecture.memory (docs/runtime-spec.md 3.5)
GMEM_END = 0x20000000


@dataclass
class App:
    title: str = ""
    info: str = ""
    program: str = ""
    args: str = ""
    sim: str = ""         # arguments of a short run in the simulator (sim_check.py); not on the card
    data: Path | None = None
    data_address: int = 0
    line: int = 0
    keys: dict = field(default_factory=dict)


def parse_manifest(path: Path) -> list[App]:
    apps: list[App] = []
    for number, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        text = raw.strip()
        if not text or text.startswith("#"):
            continue
        if text == "[app]":
            apps.append(App(line=number))
            continue
        if "=" not in text or not apps:
            sys.exit(f"{path}:{number}: expected [app] or key = value: {text}")
        key, value = (part.strip() for part in text.split("=", 1))
        app = apps[-1]
        if key in ("title", "info", "program", "args", "sim"):
            setattr(app, key, value)
        elif key == "data":
            if "@" not in value:
                sys.exit(f"{path}:{number}: data = <file> @ <address>")
            file, address = (part.strip() for part in value.rsplit("@", 1))
            app.data = Path(file).expanduser()
            if not app.data.is_absolute():
                app.data = (path.parent / app.data).resolve()
            app.data_address = int(address, 0)
        else:
            sys.exit(f"{path}:{number}: unknown key {key}")
    for app in apps:
        if not app.program:
            sys.exit(f"{path}:{app.line}: [app] without program =")
        app.title = app.title or app.program
        for key, value in (("title", app.title), ("info", app.info), ("args", app.args)):
            if len(value) > 95:
                sys.exit(f"{path}:{app.line}: {key} is longer than 95 characters")
            if "|" in value:
                sys.exit(f"{path}:{app.line}: {key} must not contain |")
    return apps


def short_name(stem: str, extension: str, taken: set[str]) -> str:
    """An 8.3 name, upper case, unique on the card."""
    base = re.sub(r"[^A-Z0-9]", "", stem.upper())[:8] or "FILE"
    name = f"{base}.{extension}"
    n = 1
    while name in taken:
        suffix = f"~{n}"
        name = f"{base[:8 - len(suffix)]}{suffix}.{extension}"
        n += 1
    taken.add(name)
    return name


def elf_symbol(path: Path, wanted: str) -> int | None:
    """The value of a symbol of a 32-bit little-endian ELF, read without binutils."""
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        return None
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    for _, kind, _, _, offset, size, link, _, _, entsize in sections:
        if kind != 2:  # SHT_SYMTAB
            continue
        strings = sections[link]
        for i in range(size // entsize):
            name, value = struct.unpack_from("<II", data, offset + i * entsize)
            end = data.index(b"\0", strings[4] + name)
            if data[strings[4] + name:end].decode() == wanted:
                return value
    return None


def check(condition: bool, message: str) -> None:
    if not condition:
        sys.exit(f"error: {message}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=Path, default=REPO / "tools/sd/apps.txt")
    parser.add_argument("--build", type=Path, default=REPO / "build", help="paths.build.root of the board builds")
    parser.add_argument("--out", type=Path, default=None, help="default: <build>/sd")
    parser.add_argument("--bootgen", type=Path, default=DEFAULT_BOOTGEN)
    parser.add_argument("--no-boot", action="store_true", help="leave BOOT.BIN out (update the programs only)")
    arguments = parser.parse_args()

    build = arguments.build.resolve()
    out = (arguments.out or build / "sd").resolve()
    apps = parse_manifest(arguments.manifest)
    check(0 < len(apps) <= 16, "the monitor takes 1 to 16 programs")

    def program_files(program: str) -> tuple[Path, Path]:
        directory = build / "software/programs" / program
        return directory / f"{program}_a9.elf", directory / f"{program}.elf"

    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    taken: set[str] = {"BOOT.BIN", "APPS.TXT", "MENU.ELF"}

    # ---- BOOT.BIN: FSBL, bitstream, monitor -------------------------------
    if not arguments.no_boot:
        vitis = build / "software/vitis"
        fsbl = next(iter(sorted(vitis.glob("gpgpu_platform/**/fsbl.elf"))), None)
        bitstream = build / "hardware/bitstream/design_1_wrapper.bit"
        monitor = vitis / "gpgpu_host/build/gpgpu_host.elf"
        for name, path in (("FSBL", fsbl), ("bitstream", bitstream), ("monitor", monitor)):
            check(path is not None and path.is_file(), f"no {name} at {path} (gpgpu vivado system:build, vitis build:all)")
        check(arguments.bootgen.is_file(), f"no bootgen at {arguments.bootgen} (--bootgen)")
        bif = out.parent / "boot.bif"
        bif.write_text("the_ROM_image:\n{\n"
                       f"  [bootloader] {fsbl}\n  {bitstream}\n  {monitor}\n}}\n", encoding="utf-8")
        subprocess.run([str(arguments.bootgen), "-arch", "zynq", "-image", str(bif), "-o", str(out / "BOOT.BIN"), "-w", "on"],
                       check=True)
        print(f"BOOT.BIN  <- {fsbl.name} + {bitstream.name} + {monitor.name}")

    # ---- Programs ---------------------------------------------------------
    elf_names: dict[str, str] = {}
    gmem_ends: dict[str, int] = {}
    for program in ["menu", *dict.fromkeys(app.program for app in apps)]:
        a9, kernels = program_files(program)
        check(a9.is_file(), f"no {a9} (gpgpu software programs:{program}:host)")
        name = "MENU.ELF" if program == "menu" else short_name(program, "ELF", taken)
        elf_names[program] = name
        shutil.copy2(a9, out / name)
        end = elf_symbol(kernels, "__gmem_data_end") if kernels.is_file() else None
        if end is not None:
            gmem_ends[program] = end
        print(f"{name:12} <- {a9.relative_to(build)}  ({a9.stat().st_size // 1024} KiB"
              + (f", GMEM data to 0x{end:08x})" if end is not None else ")"))

    # ---- Data files -------------------------------------------------------
    data_names: dict[Path, str] = {}
    for app in apps:
        if app.data is None:
            continue
        check(app.data.is_file(), f"{app.title}: no data file {app.data}")
        size = app.data.stat().st_size
        check(GMEM_BASE <= app.data_address and app.data_address + size <= GMEM_END,
              f"{app.title}: {app.data.name} ({size} bytes) at 0x{app.data_address:08x} does not fit GMEM")
        for program, end in gmem_ends.items():
            check(end <= app.data_address,
                  f"{app.title}: {program}'s GMEM data ends at 0x{end:08x}, over {app.data.name} at 0x{app.data_address:08x}: "
                  f"it would be reloaded every time")
        if app.data not in data_names:
            data_names[app.data] = short_name(app.data.stem, "BIN", taken)
            print(f"{data_names[app.data]:12} <- {app.data}  ({size >> 20} MiB)")
            shutil.copy2(app.data, out / data_names[app.data])

    # ---- APPS.TXT ---------------------------------------------------------
    lines = ["# Written by tools/sd/make_sd.py from " + str(arguments.manifest.name) + "; the monitor reads it at power-on.", ""]
    for app in apps:
        lines += ["[app]", f"title = {app.title}", f"info  = {app.info}", f"elf   = {elf_names[app.program]}",
                  f"args  = {app.args}"]
        if app.data is not None:
            lines.append(f"data  = {data_names[app.data]} @ 0x{app.data_address:08x}")
        lines.append("")
    (out / "APPS.TXT").write_text("\n".join(lines), encoding="utf-8", newline="\n")

    total = sum(path.stat().st_size for path in out.iterdir())
    print(f"\n{out}: {len(list(out.iterdir()))} files, {total >> 20} MiB. Copy them to the root of a FAT32 card.")


if __name__ == "__main__":
    main()
