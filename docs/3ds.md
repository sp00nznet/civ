# Civilization on the Nintendo 3DS

The 3DS build is the same lifted game and the same DOS machine (`src/`) as the PC build.
`src/port3ds.c` provides the screens, the controls and the sound. It is made for the
**New 3DS / New 2DS XL**; an original 3DS is likely too slow.

- **Bottom screen:** the game's 320x200 picture 1:1. The stylus is the mouse; hold L for the
  right button. Under it is a bar of 20 keys.
- **Top screen:** the same picture, filling all 400x240.

| Control | Does |
|---|---|
| D-pad, circle pad | Move in eight directions, repeating while held |
| A / B | Enter / Esc |
| X / Y | Space (no orders) / W (wait) |
| R / ZL / ZR | F (fortify) / I (irrigate) / R (road) |
| SELECT | Tab |
| START, or the Type key | The system keyboard, for names |
| SELECT + START | Quit |

The setup questions (VGA, AdLib, mouse) are answered for you.

## Building

After `tools/lift.py`, with Docker running (or devkitPro and `DEVKITPRO` set):

```
PCRECOMP_HOME=path/to/pcrecomp bash tools/build3ds.sh path/to/game
```

Copy what is in `3ds-sd/` to the SD card's root and start Civilization from the Homebrew
Launcher. Everything is in `sdmc:/3ds/civ/`: `game/` (your copy), `saves/` (the PC build's
saved games work here too) and `log.txt`. Sound needs the console's DSP firmware dumped
(`sdmc:/3ds/dspfirm.cdc`); without it the game is silent.

An optional `args.txt` there holds more options for `src/main.c`, such as `--keys` and
`--shot-at`, which is how a test run is scripted.

## Speed

What made the difference, measured in Azahar while the game builds its world:
- the FM chip took about half the CPU, so it runs on a thread on core 2. The game's thread
  sends it the register writes, each marked with its sample;
- the VGA check on every memory access is inline (`RECOMP_MEM_HOOKED` in pcrecomp's `cpu.h`;
  an older pcrecomp still builds, slower);
- a picture is only drawn when video memory or a VGA register changed.

Every 10 seconds `log.txt` gets a line with the pictures and interrupt polls a second.

## Tested

In Azahar (New 3DS mode): a new game, founding Rome, ending turns, menus by stylus, loading a
PC saved game, saving, quitting. The music matches the PC build's. **Not yet tried on a real
console**, where the speed may differ.
