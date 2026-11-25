# Building and testing

Building the firmware, the tests that need no hardware, and the rig that tests it through a USB-IDE adapter. Back to the [README](../README.md).

## The builds

| Build | Board | What it is |
|---|---|---|
| `bb48` | Olimex RP2350-PICO2-BB48 | Listen only: records every IDE register access, drives no pin |
| `bb48_drive` | Olimex RP2350-PICO2-BB48 | The drive: hard disk, second drive, CD-ROM |
| `pcb_drive` | The IDE Synth Bay PCB | The drive, with the SD card on 4-bit SDIO |

Why one build per board: [one-build-per-board.md](one-build-per-board.md). The firmware files keep the project's old name (`hddsynthpro-*.uf2`).

## Build, test and flash

```sh
test/run_native_tests.sh                 # C++ unit tests (no hardware)
cd host && python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
.venv/bin/pytest -m sim                  # simulator and parser tests (no hardware)

pio run -e pcb_drive -t upload           # build and flash the drive (bb48_drive on the BB48)
pio run -t upload                        # or the listen-only build
pio device monitor                       # h help, p pin levels, s stats, S SD card

PIO_ENV=bb48_drive scripts/rig.sh -m slice3   # tests, build, flash, rig test
```

Read the power-order rule in [wiring.md](wiring.md) before connecting an adapter. The SD card's wiring on the BB48 is in [wiring-sd.html](wiring-sd.html).

## Where to look next

| Page | What it covers |
|---|---|
| [architecture/](architecture/README.md) | C4 diagrams: the cores, the PIO programs, the modules |
| [plan.md](plan.md) | The thin slices the drive was built in, and what's next |
| [wiring.md](wiring.md), [wiring.html](wiring.html) | The BB48 prototype's connections, with an interactive diagram |
| [pcb.html](pcb.html), [pcb-bringup.md](pcb-bringup.md), [pcb-rev04.md](pcb-rev04.md) | The PCB, its first day, and the next revision |
| [dma.md](dma.md), [data-lane.md](data-lane.md), [register-table.md](register-table.md), [auto-bus.md](auto-bus.md) | The ways the drive answers the bus, and how it chooses |
| [performance.md](performance.md), [speed-log.md](speed-log.md) | Where the time goes, and every measurement |
| [soak-unattended.md](soak-unattended.md) | Running long soaks on the rig |
| [CLAUDE.md](../firmware/CLAUDE.md) | The rules that keep the bus safe, the console's commands, and the rig's quirks |
