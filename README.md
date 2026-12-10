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
| `video/` | Video Player | Films and series (MKV, MP4, AVI, WebM...) with subtitles, built on FFmpeg and dav1d |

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

## Testing

```bash
make test-video
```

This boots Kovalen's test kernel in QEMU with the app's kernel test
(`video/tests/`) compiled in and `build/video.kapp` on the test disk. The
test installs the package the owner's way, runs the player's checks
(command line, every test clip, a picture on the desktop, the benchmark),
then uninstalls it.

## Branches

`Development` is the main line, holding every app. Work on an app goes on
a branch of its own (`video/...`) and is merged back when its test passes.

## Adding an app

1. Make a folder `NAME/` with `app.conf`, `src/`, `tests/` and `NAME.mk`
   (copy `video/video.mk`).
2. Add `NAME` to `APPS` in the `GNUmakefile`.

## Licences

The apps are MIT licensed. Each package carries the notices of what it is
linked with in its `licenses/` folder. The Video Player's
`licenses/SOURCE.txt` says where the exact FFmpeg and dav1d sources are,
and how to relink the player with a changed FFmpeg (LGPL 2.1).
