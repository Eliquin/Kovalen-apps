# Kovalen-apps

Apps for [Kovalen](https://github.com/Eliquin/Kovalen), kept apart from the
operating system so that fixing an app means rebuilding that app only, not
a new Kovalen image.

Each app lives in its own folder and goes out as one `.kapp` package. The
owner installs it on Kovalen with `install FILE.kapp` (or Files → Install).
An installed app runs by its name (`video FILE`), and Files, Search and
drag-and-drop find it exactly as they find a system program.

| Folder   | App          | What it is |
|----------|--------------|------------|
| `video/` | Video Player | Films and series (MKV, MP4, AVI, WebM...) on Kovalen UI (kui 1.2): a bar docked under the picture in a window (the seek line with the chapters and the A-B part marked, the transport, the time, what plays as tags, the tools and the volume; a card over the picture that hides while it plays in full screen), chapters, sound and subtitle tracks and their delays, .srt and .ass/.ssa files, speed 0.5x-2.0x with the pitch kept, A-B repeat, a picture at a time, a playlist (the folder's videos, or the person's own: add, take out, move, .m3u/.m3u8 in and out, shuffle, repeat; next one played at the end), the picture kept with the sound after a stall (late pictures skipped to a keyframe, the clock following gaps in the sound), fit/fill/shape/turn, the menu bar, the bottom bar and the playlist shown or hidden (View, and the right-click menu's View; remembered; F10 or Alt shows a hidden menu bar for a moment), a double-click on the picture plays or pauses, a ten-band equaliser with presets, snapshots, going on where you stopped (from the keyframe just before, at once; video/AUDIT.md), recent videos; local only (no network, no account); agents control playback and the equaliser and may move within the playlist, shuffle and repeat it, while opening other files, snapshots, full screen, the window's bars, settings and history stay the person's; built on FFmpeg and dav1d |
| `tcc/` | Tiny C Compiler | TinyCC with musl: compiles C programs on Kovalen itself (`tcc hello.c -o hello` in the Terminal); fetched at a fixed commit and built unchanged with Kovalen's musl, no TinyCC source in this repository |
| `glowmoth/` | Glowmoth | An original game in Rust, in a window: fly the moth through the lanterns before they burn out and keep away from the shades; arrows or WASD or the pointer, Enter starts, Space pauses. A plain winit + softbuffer program with Kovalen's back ends, built with Kovalen's Rust tools (its docs/RUST.md sections 8 and 10) |
| `wordcraft/` | WordCraft (command line) | `wordcraft-cli`, the command line of [WordCraft](https://github.com/storytold/wordcraft) (MIT OR Apache-2.0): converts Word files to PDF, PNG and text and says what a document holds, in the Terminal (`wordcraft-cli convert file.docx file.pdf`); fetched at a fixed commit by SHA-256 and built unchanged with Kovalen's Rust tools, no WordCraft source in this repository; 74 MB installed |
| `snake/` | Snake        | The snake game in the Terminal: arrows or WASD to steer, P to pause, Q to quit |
| `invaders/` | Space Invaders | Shoot the descending aliens in the Terminal: arrows or A/D to move, Space to fire, P to pause, Q to quit |
| `tetris/` | Tetris | Falling blocks in the Terminal: arrows or WASD to move, Up/W to rotate, Space to drop, P to pause, Q to quit |
| `breakout/` | Breakout | Break the bricks in the Terminal: arrows or A/D to move, Space to launch, P to pause, Q to quit; ten levels |
| `kovi/` | Kovi's Quest | An original platform adventure in a window: run, jump and stomp through four worlds with power-ups; Ctrl+1..7 cheats (Ctrl+1 god mode) |
| `chomp/` | Chomp | A maze chase in the Terminal: arrows or WASD to steer, eat the dots, power pellets let you eat the ghosts; P to pause, Q to quit |
| `lightsout/` | Lights Out | The light-flipping puzzle in the Terminal: pick 3x3, 3x4, 4x4, 5x5 or your own size (up to 10x10), then arrows or WASD to move, Space to press, N new puzzle, M menu, Q quit |
| `g2048/` | 2048 | The sliding-tile puzzle in the Terminal: arrows or WASD to slide, equal tiles merge; R to restart, Q to quit |
| `tankfort/` | Tank Fort | An original tank battle in a window: guard the beacon against twenty tanks a stage over eight stages, with brick, steel, water, forest, ice and power-ups; Ctrl+1..6 cheats (Ctrl+1 god mode) |
| `rally/` | Paddle Rally | A two-paddle ball game in the Terminal: one player against the computer (easy, medium, hard) or two players on one keyboard, first to eleven; W/S and the arrows move, Space serves |
| `chess/` | Chess | Chess in a window, against the computer (five levels, Beginner to Expert, thinking on its own thread, varied openings) or a friend on one screen: drag or click, or the keys; promotion choice, hint, take back, flip, move list, sliding moves and move sounds; the board, pieces and sounds are made by the app itself |
| `kovalenchess/` | KovalenChess | Chess with cards, built on Chess: one shared shuffled deck of 40 (20 kinds, two of each; a new 40 when it runs out), a card drawn by each player every full turn into a hand of five, one played a turn on one piece - guards (Shield, Fortress, Thorns), new moves (Knight's Leap, Lance, Blink, Swap, Quick Step, ...), pawn cards (Charge, Field Promotion, Revive, ...) and hexes (Freeze, Disarm); both hands face up above and below the board, the deck face down; the computer plays cards too, and Hint suggests them |

## Building

The apps are built against a Kovalen checkout, which provides the compiler
(Kovalen's musl), the window/drawing/sound library and FFmpeg. By default
that checkout is the `kovalen` submodule:

```bash
git submodule update --init
```

```bash
make video
```

This runs Kovalen's `make app-sdk` first, which builds musl, the bridge
library and FFmpeg once and writes `kovalen/build/app-sdk.mk`. The result
is `build/video.kapp`. To build against another checkout:

```bash
make video KOVALEN=../kovalen
```

The Kovalen checkout needs what its own README asks for (`limine/`,
`shim/`, and `external/` for the sources it fetches with checksums).
Kovalen's `docs/APPS-SDK.md` describes the SDK.

The Rust apps (`glowmoth`, `wordcraft`) also need Rust from rustup with
the musl target (`rustup target add x86_64-unknown-linux-musl`; Kovalen's
`docs/RUST.md`). Their crates come from crates.io (and, for WordCraft,
github.com) with the checksums of their `Cargo.lock`. `make wordcraft`
fetches about 100 MB of crates the first time and takes about 17 minutes
on 4 processors; its build folder needs about 3 GB.

## Testing

```bash
make test-video
```

This boots Kovalen in QEMU with `build/video.kapp` on the test disk.
Kovalen's app test runner installs the package the owner's way, starts
the desktop, runs the app's own self-test (the `selftest` line in its
`app.conf`: here `video --selftest --golden-disk`, which checks every
test clip, the window headless (keys, commands, what an agent may and
may not do, its pictures dark and light, saved in the test disk's
`Kovalen Golden`), the command line, a picture on the screen and the
benchmark), then uninstalls it.
No code of the app's is compiled into Kovalen: an app is tested only
through what any app can use.

## Branches

`Development` is the main line, holding every app. Work on an app goes on
a branch of its own (`video/...`) and is merged back when its test passes.

## Adding an app

1. Make a folder `NAME/` with `app.conf`, `src/` and `NAME.mk` (copy
   `video/video.mk`). In `app.conf`, set `requires` to the app interface
   it is built for and `selftest` to the command that checks it (Kovalen's
   `docs/APPS-SDK.md`, sections 1 and 3).
2. Add `NAME` to `APPS` in the `GNUmakefile`.

## Licences

The apps are MIT licensed. Each package carries the notices of what it is
linked with in its `licenses/` folder. A Rust app's `licenses/crates.txt`
lists every crate it links with its licence texts (Kovalen's licence
check makes it at each build; a licence outside the permissive list stops
the build). WordCraft's `licenses/SOURCE.txt` says where its exact source
is; it links one MPL-2.0 crate, `option-ext` (accepted by the owner,
Kovalen's PLAN.md K620), whose source is in the package. The Video Player's
`licenses/SOURCE.txt` says where the exact FFmpeg and dav1d sources are,
and how to relink the player with a changed FFmpeg (LGPL 2.1).
