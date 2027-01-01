# SynthWifi on the Synth Link

Status: **written and host-tested (0.37.0-dev.24); not yet run on a board.**

[SynthWifi](https://github.com/MaverickUK/SynthWifiPrototype), a Seeed XIAO ESP32C3 on Wi-Fi, serves web pages that change the CD-ROM's disc and a few settings from a phone. It plugs into the Synth Link (J3), **in the IDE Synth's place**: the link is one UART, so it's one or the other. Nothing needs setting: the drive knows SynthWifi by its first request, and an IDE Synth plugged back in works as before.

## Wiring (PCB)

| J3 | | XIAO ESP32C3 |
|---|---|---|
| pin 1, 5 V **in** | leave unconnected | |
| pin 2, GND | | GND |
| pin 3, GPIO 0 (TX) | | D3, GPIO 5 (RX) |
| pin 4, GPIO 1 (RX) | | D2, GPIO 4 (TX) |

Power the XIAO from its own USB-C: J3's pin 1 is an input to this board, not an output. On a BB48, EXT1 pins 2, 4 and 5 (GND, GPIO 0, GPIO 1), with 1 kΩ in series in each data line, as for the synth ([activity-link.md](activity-link.md)). 115200 baud, 8N1.

## What the pages can do

- **The disc:** any `.ISO` or `.CUE` in the card's root folder, the built-in tools disc, or none. The same steps as console `M` and the Windows program, so the PC sees the tray open and close.
- **Settings:** the four the Windows program may change ([windows-control.md](windows-control.md)), through the same check (`drive_config::setFromHost`): `cdrom` (the disc at power-on), `cd_volume`, `seek_timing`, `activity_light`. Saved in `HDDSYNTH.INI` and used at once. Never `device0`, `device1` or a bus setting: a wrong one can leave the PC unable to boot.

## A disc's cover and info

As on the FDD Synth Duo: files beside the disc on the card, with its name less the extension. Put them there on a computer; the drive only reads them.

- `DOOM.PNG` beside `DOOM.ISO` or `DOOM.CUE`: its cover, square, 256 by 256 or so, up to 64 KB (SynthWifi takes no bigger one at this speed). It crosses the link once, then the browser keeps it: 20 KB takes about 3 s at 115200 baud.
- `DOOM.TXT`: lines of `key=value`, up to 1.5 KB; `#` or `;` starts a comment. `title`, `description`, `publisher` and `year` are shown as such, any other key is listed. The Windows program shows the `title` too, up to 64 bytes of it ([windows-control.md](windows-control.md#the-discs-full-names)).

```
title=Doom
description=Knee-deep in the dead, with the soundtrack on CD.
publisher=id Software
year=1993
```

## The sentences

`$BODY*CS`, as the rest of the link ([activity-link.md](activity-link.md)): a request a line, ending in LF, and each sentence of the reply ending in CR LF. The names are the FDD Synth Duo's with other letters, so SynthWifi has one set of code for both.

| Request | Reply |
|---|---|
| `SBQ,1,STATUS` | `$SBV,1,<key>,<value>` for each of: `firmware`; `link` (`synthwifi`); `device0` (the hard disk); `cdrom` (`device0`, `device1` or `none`); `disc` (or `-`); `disc_state` (`ready`, `changing`, `failed`) and `disc_note` (why); `card` (`ok`, `none`); `audio` (`playing`, `paused`, `stopped`, or `-` with no CD audio on this board), `track`, `tracks`; `volume` (0-100) |
| `SBQ,1,FILES[,<from>]` | `$SBF,1,<index>,<count>,<name>,<KB>,C,<beside>,<cover tag>,<info tag>` for each disc from `<from>`, as many as fit in 2 KB. A `.CUE`'s size is its `.BIN`'s, if it has the same name. Beside: `C` a cover, `M` an info, `CM`, or `-`. A tag is the file's size and FAT date in hex, `<size>.<stamp>`, or `-` |
| `SBQ,1,SETTINGS` | `$SBS,1,<key>,<next>,<now>` for each (the two are always the same here) |
| `SBQ,1,INFO,<name>` | `$SBI,1,<key>,<value>` for each line, %-escaped, a long value in several sentences; then `$SBK,1,INFO,OK,` |
| `SBQ,1,COVER,<name>,<offset>` | `$SBB,1,<offset>,<size>,<base64>` for each 96 bytes, 12 a reply; then `$SBK,1,COVER,OK,` |
| `SBC,1,DISC,<name>` | `$SBK,1,DISC,OK,`: it has started; `disc_state` says how it goes. `tools` and `none` too |
| `SBC,1,SET,<key>,<value>` | `$SBK,1,SET,OK,` once the file is written |

Refusals are `$SBK,1,<what>,ERR,<reason>`: `notfound`, `none` (no such file beside it), `busy` (the PC is using a drive, or a change is under way: ask again), `nocdrom`, `key`, `value`, `notsaved`, `card`, `unknown`, `invalid`.

**Unasked:** after SynthWifi's first request, `$SBE,1,<key>,<value>` for each of STATUS's values that changes (checked every 250 ms), and `$SBE,1,settings,changed`: a disc changed from Windows shows on the phone. As the board starts, `$SBE,1,started,<firmware>` once, whoever is there.

**`$HDA` and `$HDE`** stop while SynthWifi is there (a request in the last minute) and come back after. `$HDM` can't arrive, so `seek_timing = synth` has no model to follow and times nothing.

## In the firmware

- `src/wifi_link.*`: the sentences; `src/disc_library.h`: the list. Pure C++, host-tested in `test/native/test_wifi_link.cpp`.
- `src/bay_wifi.*`: the drive behind them; `src/link.cpp` moves the bytes.
- All on core 0, and nothing waits: a pass tops up the UART's FIFO, the card is listed a file a millisecond, and a cover or info is read (1.2 KB at a time) only while the activity light is off. Core 1's code hasn't moved (`check_core1_layout.py`).
- **Memory:** none until SynthWifi's first request, then 4 KB of heap, and 1.4 KB for every 16 discs (up to 256), always leaving 16 KB for the rest. Without the room it says so on the console and doesn't answer.
- Console `s`: `wifi=<requests>/<changes announced>`, or `wifi=-`.

## To check on a board

1. With SynthWifi on J3: the pages find the Bay, list the discs, and change one while Windows is running.
2. HDDBENCH while covers load: no slower than without.
3. Unplug SynthWifi, plug the IDE Synth in: `$HDA` again within a minute (at once after a restart).
