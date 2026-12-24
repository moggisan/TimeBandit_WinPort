# Time Bandit for Windows

A native Windows port of the 1985 Atari ST game **Time Bandit**.

The original 68000 game code runs unchanged on a built-in CPU core. The Atari ST hardware and
operating system (TOS) are re-implemented around it, so no emulator, TOS ROM or setup is needed.
The game itself is **not included**: you need your own Time Bandit v2.0 disk image (`.stx`).

## Download

**[TimeBandit-win64.zip](https://github.com/moggisan/TimeBandit_WinPort/raw/main/download/TimeBandit-win64.zip)**
(Windows 64-bit; contains `TimeBandit.exe` and the player's guide). Unzip it, put your Time Bandit
v2.0 disk image (`.stx`) in the same folder and run `TimeBandit.exe`. Nothing to install.
Windows SmartScreen may warn because the exe isn't signed: choose "More info" → "Run anyway".

## Features

- Runs the original, copy-protected v2.0 release from its Pasti (`.stx`) disk image
- Small launcher window: pick the disk image, the number of players and the view
- **Network play for 2–4 players** with rollback netcode (both PCs run the game and swap only
  controller input; wrong guesses are rewound and replayed)
- **Online play with a room code** through a small Cloudflare Worker relay (`relay/`), so nobody
  needs port forwarding; direct play by IP address is still there
- **UDP networking** like most action games: each packet repeats the inputs not yet acknowledged, so
  a lost packet costs nothing. Online games go through Cloudflare's TURN relay (the Worker only hands
  out logins and introduces the players). TCP / WebSocket are automatic fallbacks
- A player who stalls everyone for 5 seconds is dropped and can rejoin
- **Drop-out and rejoin**: if a joiner disconnects the game carries on, and they can join again
  to get their bandit back
- **3 and 4 players**: two extra bandits added by patching the game while it runs. Network
  games give each player their own view; on one PC there is a split screen, four-way or (for
  3 players) three views side by side
- **Bigger views**: own view, 20×12, 28×18 and 40×20 tiles, drawn by the game's own renderer
  in a throwaway copy of the machine, so they can't affect the game or network sync
- **In-game menu** (Esc): save/load, views, fullscreen, volume, controls card
- **Save states**: five slots (Esc menu, or F5/F8 quick save/load), plus saving in network games (host only)
- Gamepads, fullscreen, and the original high-score table

See [`docs/README.txt`](docs/README.txt) for the full player's guide (controls, views,
networking, 3–4 players).

## How it works

| Part | File |
|---|---|
| 68000 CPU | [Musashi](https://github.com/kstenerud/Musashi) by Karl Stenerud (MIT licence), `src/cpu/` |
| ST hardware: video, YM2149 sound, MFP timers, ACIA/keyboard/joystick, WD1772 floppy + DMA, `.st`/`.stx` disks | `src/st.c` |
| TOS: GEMDOS, BIOS, XBIOS and Line-A, mostly in C, with a small 68000 ROM for vectors and traps | `src/st.c`, `src/rom.s` |
| Bandits 3 and 4: 68000 patches loaded into the game's memory at run time | `src/p4.s` |
| Snapshots used by saves and rollback | `src/st.c`, `src/cpu_state.c` |
| Front-end: SDL2 window, sound, gamepads, rollback netcode, save files | `src/main_sdl.c` |
| Network transports: UDP (direct or through Cloudflare TURN, with redundant inputs), TCP fallback, and the WebSocket relay (WinHTTP on Windows) | `src/net.c`, `src/udp.c`, `src/ws.c` |
| Online relay: Cloudflare Worker + Durable Object per room | `relay/src/index.js` |
| Win32 launcher | `src/launcher.c` |
| Headless test runner (scripted input, screenshots, RAM dumps) | `src/main_headless.c` |

## Building

Windows exe, cross-compiled from Linux with mingw-w64 and the SDL2 mingw development package:

```sh
cd src
x86_64-w64-mingw32-windres tb.rc -O coff -o tb_res.o
x86_64-w64-mingw32-gcc -O2 -Icpu -I$SDL/include/SDL2 -Dmain=SDL_main -o TimeBandit.exe \
  main_sdl.c launcher.c st.c net.c ws.c cpu_state.c tb_res.o \
  cpu/m68kcpu.c cpu/m68kops.c cpu/m68kdasm.c cpu/softfloat/softfloat.c \
  -L$SDL/lib -static -lmingw32 -lSDL2main -lSDL2 -mwindows -lm -lws2_32 -lwinhttp -lcomdlg32 \
  -ldinput8 -ldxguid -ldxerr8 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 \
  -lshell32 -lsetupapi -lversion -luuid
```

Linux (SDL2 front-end, without the launcher):

```sh
cd src
gcc -O2 -Icpu $(sdl2-config --cflags) -o tbsdl main_sdl.c st.c net.c ws.c cpu_state.c \
  cpu/m68kcpu.c cpu/m68kops.c cpu/m68kdasm.c cpu/softfloat/softfloat.c $(sdl2-config --libs) -lm -lpthread
```

Headless test runner: `make -C src`.

The generated headers (`rom_bin.h`, `rom_syms.h`, `p4_bin.h`, `p4_syms.h`) are included. To
rebuild them from `rom.s` / `p4.s`, assemble with GNU binutils for m68k
(`m68k-linux-gnu-as -m68000 --register-prefix-optional`), link at `0xFC0000` (ROM) or
`0x80600` (4-player patches), convert with `objcopy -O binary`, and turn the binary and the
`nm` symbol addresses into C headers.

## Legal

This repository contains no code or data from the original game; you need your own copy of
the Time Bandit v2.0 disk (`.stx`). The Musashi CPU core and the SoftFloat library keep their own
licences, in their source headers.
