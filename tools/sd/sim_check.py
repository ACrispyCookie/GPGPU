#!/usr/bin/env python3
"""Run every program of the demo card briefly in the functional simulator.

    tools/sd/sim_check.py [--manifest tools/sd/apps.txt] [--build build] [-- gpgpu options]

The GPU has no divergence: its lanes follow lane 0 at every branch. A kernel
that the compiler turns into a branch the lanes disagree on draws garbage on
the board without any error (the menu's glyphs, with GCC 16). The simulator
notices it, so this runs the card's kernels, built by the same compiler, in it
and fails on:

  - "gpgpu simulator: ..."     lanes disagree on a branch, a mapping error
  - "lanes store different"    two lanes store different values to one DDR byte
  - an exit status other than 0 (the menu: 100 + its choice)

Each program runs with the `sim =` arguments of its first [app] in the
manifest (the menu with auto=2 and two dummy entries); a program without
them is skipped, with a warning.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_sd import REPO, parse_manifest  # noqa: E402

MENU_ARGUMENTS = ["auto=2", "First|one", "Second|two"]


def run(program: str, arguments: list[str], build: Path, extra: list[str]) -> tuple[bool, str]:
    quoted = "[" + ",".join('"' + argument.replace('"', '\\"') + '"' for argument in arguments) + "]"
    command = [str(REPO / "gpgpu"), "--set", f"paths.build.root={build}", *extra,
               "--set", f"software.runtime.arguments={quoted}", "software", f"programs:{program}:sim", "--plain"]
    result = subprocess.run(command, cwd=REPO, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = result.stdout
    problems = [line for line in output.splitlines()
                if "gpgpu simulator:" in line or "lanes store different" in line]
    exits = [line.split()[1] for line in output.splitlines() if line.startswith("GPGPU_EXIT ")]
    status = int(exits[-1]) if exits and exits[-1].lstrip("-").isdigit() else None
    if status is None:
        problems.append("no GPGPU_EXIT: the build or the simulator failed (output below)")
    elif status != 0 and not (program == "menu" and status >= 100):
        problems.append(f"exit status {status}")
    if problems:
        return False, "\n".join(f"    {line}" for line in problems) + "\n" + "\n".join(
            f"      | {line}" for line in output.splitlines()[-15:])
    return True, f"exit {status}"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=Path, default=REPO / "tools/sd/apps.txt")
    parser.add_argument("--build", type=Path, default=REPO / "build")
    parser.add_argument("extra", nargs="*", help="more gpgpu options, after --")
    arguments = parser.parse_args()

    runs: dict[str, list[str]] = {"menu": MENU_ARGUMENTS}
    for app in parse_manifest(arguments.manifest):
        if app.program in runs:
            continue
        if not app.sim:
            print(f"warning: {app.program}: no sim = arguments in {arguments.manifest.name}; not checked")
            continue
        runs[app.program] = [str(Path(word).expanduser()) if word.startswith("~") else word for word in app.sim.split()]

    failed = []
    for program, program_arguments in runs.items():
        start = time.monotonic()
        ok, detail = run(program, program_arguments, arguments.build.resolve(), arguments.extra)
        print(f"{'ok  ' if ok else 'FAIL'} {program:10} {time.monotonic() - start:5.0f} s  {detail}", flush=True)
        if not ok:
            failed.append(program)
    if failed:
        sys.exit(f"error: {', '.join(failed)} would misbehave on the board; the card is not made")


if __name__ == "__main__":
    main()
