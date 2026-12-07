# The demo SD card

The board boots from the SD card into a menu drawn by the GPU, runs the
program you pick from the card, and comes back to the menu when it ends. No
JTAG, no PC-side tool, no reprogramming between programs. The UART console is
still the keyboard.

```
power on -> FSBL (BOOT.BIN) -> bitstream -> UART monitor -> APPS.TXT on the card
         -> MENU.ELF (on HDMI)  -- Enter -->  data file -> program ELF -> runs
                 ^                                                        |
                 +----------------- the program returns -----------------+
```

Nothing new runs on the GPU side: the programs are the same `<p>_a9.elf`
that `fpga programs:<p>:run` sends over the UART, and the monitor starts them
with the same jump and return (`gpgpu_loader.c`). The monitor only reads them
from the card instead (`gpgpu_sd.c`).

## Build

```bash
tools/sd/build_all.sh            # bitstream (about an hour), FSBL + monitor, programs, card files
tools/sd/build_all.sh --no-hw    # the same, keeping the bitstream already in build/
```

The bitstream is the RTL of `perf/timing-closure-runtime-rtl` at 90.91 MHz
(this branch's RTL is identical to it). The result is `build/sd/`:

| File | What |
|---|---|
| `BOOT.BIN` | FSBL, bitstream and the monitor, made by `bootgen` |
| `APPS.TXT` | the menu's programs, their arguments and data files |
| `MENU.ELF`, `*.ELF` | the menu and the programs |
| `*.BIN` | the LLM weights, loaded into DDR before the LLM starts |

Copy the files of `build/sd/` to the root of a **FAT32** card (not exFAT: the
BSP's FatFs reads FAT only, and 8.3 names, which `make_sd.py` makes). About
290 MB.

To change the programs, edit `tools/sd/apps.txt` (the format is at its top)
and run `tools/sd/make_sd.py`, or edit `APPS.TXT` on the card directly.

## On the board

1. Set the board's boot mode to SD, insert the card, connect HDMI and the
   UART (115200 8N1), power on.
2. The menu appears in a few seconds. Keys on the UART terminal: Up/Down
   (or w/s), Enter, 1-9 to run one directly, `m` to leave for the monitor.
3. Each program returns to the menu: the slides on `q`, the animations on
   any key, the LLM when its answer is complete. The menu marks the last
   one's exit status if it was not 0.

The first run of an LLM entry loads its weights: SmolLM2's 132 MiB take some
seconds (the console prints the rate). They stay in DDR, so running it again,
or another program that does not overwrite them, skips the load. Switching
model loads the other file.

The monitor's prompt (`m`) has `menu` to return, `sd` to list the card's
programs, and `sdrun <n>` to run one with its log on the console.

## If something goes wrong

| Symptom | What to do |
|---|---|
| Nothing on HDMI or UART after power on | The boot mode is not SD, or the card is not FAT32 / has no `BOOT.BIN` at its root. |
| `SD: no card` or the monitor prompt instead of the menu | The monitor booted but cannot read the card or `APPS.TXT`; the console says which. |
| A program hangs the A9 | Power cycle: the board boots back to the menu. |
| SD boot does not work at all | Program as before over JTAG (`./gpgpu fpga deploy`) with the card inserted: the monitor still finds the card and starts the menu. |

## Not done (on purpose, for the demo)

The weights are a separate file at a fixed address and the program ELFs still
carry their data as C arrays; input still comes from the UART; the card is
built on a PC. See the discussion in the pull request for the next steps.
