#!/usr/bin/env bash
# Build everything the demo SD card needs, then the card's files.
#
#   tools/sd/build_all.sh            the bitstream too (about an hour)
#   tools/sd/build_all.sh --no-hw    keep the bitstream and XSA already in build/
#
# The bitstream is the RTL of perf/timing-closure-runtime-rtl at 90.91 MHz:
# the clock is set below (hardware.vivado.fabric_clock_mhz), and the
# placement needs the congestion strategy (commit fda642a).
set -euo pipefail
cd "$(dirname "$0")/../.."

programs=(menu $(sed -n 's/^program *= *//p' tools/sd/apps.txt | sort -u))

if [[ "${1:-}" == "--no-hw" ]]; then
    shift
else
    GPGPU_IMPL_STRATEGY=Congestion_SpreadLogic_high \
        ./gpgpu --set hardware.vivado.fabric_clock_mhz=90.91 vivado system:build --plain
fi
./gpgpu vitis build:all --plain                 # FSBL, BSP with xilffs, the monitor
for p in "${programs[@]}"; do
    ./gpgpu software "programs:$p:host" --plain # <p>_a9.elf, loaded by the monitor
done
python3 tools/sd/sim_check.py                # every kernel in the simulator: no lane divergence
python3 tools/sd/make_sd.py "$@"           # any other arguments go to make_sd.py
