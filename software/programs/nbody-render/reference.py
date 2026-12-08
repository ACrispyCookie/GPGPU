#!/usr/bin/env python3
"""Float64 reference for the nbody-3d kernel's integer physics.

Integrates the kernel's exact initial state (nbody-3d_x86 -i init.csv) with
the same scheme in IEEE double precision -- Plummer-softened Newtonian
gravity, kick-drift-kick leapfrog, the same G, softening and step count --
and compares it with the integer trajectory the kernel produced
(nbody-3d_x86's CSV, bit-exact with the GPU).

    ./nbody-3d_x86 -s 0 -n 500 -w 32 -h 8 -i init.csv > run.csv
    python3 reference.py init.csv run.csv

Prints, per checkpoint, the largest position difference between the two
(in units of the scene radius R = 2^20 u) and both runs' energy error.
"""

from __future__ import annotations

import csv
import math
import sys

G = 2.0 ** 29          # G m = m * 2^29 u^3 / step^2  (G_EXP)
EPS2 = (2.0 ** 15) ** 2  # softening length 2^15 u  (EPS_LOG)
R = 2.0 ** 20


def q3232(hi: str, lo: str) -> float:
    return int(hi) + int(lo) / 2.0 ** 32


def load_init(path: str):
    m, x, v = [], [], []
    with open(path) as f:
        for row in csv.DictReader(f):
            m.append(float(row["mass"]))
            x.append([q3232(row[f"{c}_hi"], row[f"{c}_lo"]) for c in "xyz"])
            v.append([q3232(row[f"v{c}_hi"], row[f"v{c}_lo"]) for c in "xyz"])
    return m, x, v


def accel(m, x):
    n = len(m)
    a = [[0.0, 0.0, 0.0] for _ in range(n)]
    for i in range(n):
        xi = x[i]
        ax = ay = az = 0.0
        for j in range(n):
            dx = x[j][0] - xi[0]
            dy = x[j][1] - xi[1]
            dz = x[j][2] - xi[2]
            r2 = dx * dx + dy * dy + dz * dz + EPS2
            f = G * m[j] / (r2 * math.sqrt(r2))
            ax += f * dx
            ay += f * dy
            az += f * dz
        a[i] = [ax, ay, az]
    return a


def energy(m, x, v):
    n = len(m)
    ke = sum(0.5 * m[i] * sum(c * c for c in v[i]) for i in range(n))
    pe = 0.0
    for i in range(n):
        for j in range(i + 1, n):
            r2 = sum((x[j][c] - x[i][c]) ** 2 for c in range(3)) + EPS2
            pe -= G * m[i] * m[j] / math.sqrt(r2)
    return ke + pe


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    m, x, v = load_init(sys.argv[1])
    with open(sys.argv[2]) as f:
        rows = list(csv.DictReader(f))
    n = len(m)
    e0 = None      # both energies relative to frame 0, as the HUD shows
    e0_int = int(rows[0]["e2_q8"]) / 2.0 / 256.0
    a = accel(m, x)
    step = 0
    checkpoints = {0, 1, 9, 24, 49, 99, 199, 299, 499, 749, 999, 1499, 1999, 2999}
    print(f"{'frame':>6} {'steps':>6} {'max|dr|/R':>11} {'dE/E float64':>13} {'dE/E integer':>13}")
    for row in rows:
        target = int(row["steps"])
        while step < target:
            for i in range(n):
                for c in range(3):
                    v[i][c] += 0.5 * a[i][c]
                    x[i][c] += v[i][c]
            a = accel(m, x)
            for i in range(n):
                for c in range(3):
                    v[i][c] += 0.5 * a[i][c]
            step += 1
        frame = int(row["frame"])
        if e0 is None:
            e0 = energy(m, x, v)
        if frame in checkpoints or row is rows[-1]:
            dr = max(math.dist(x[b], [float(row[f"{c}{b}"]) for c in "xyz"]) for b in range(n))
            e = energy(m, x, v)
            e_int = int(row["e2_q8"]) / 2.0 / 256.0
            print(f"{frame:>6} {step:>6} {dr / R:>11.3e} {(e - e0) / abs(e0):>13.3e} "
                  f"{(e_int - e0_int) / abs(e0_int):>13.3e}")
    print(f"energy at frame 0: float64 {e0:.9e}, integer kernel {e0_int:.9e} "
          f"(relative difference {(e0_int - e0) / abs(e0):.2e})")


if __name__ == "__main__":
    main()
