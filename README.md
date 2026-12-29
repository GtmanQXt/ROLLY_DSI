<h1 align="center">🍥 Rolly DS 🍥</h1>

<p align="center">
  <b>A GameMaker bytecode runner for the Nintendo DSi, built to play Undertale on real hardware.</b>
</p>

Rolly DS is a Nintendo DSi port of [reGML](https://github.com/TimGoTheCreator/reGML), a GameMaker
bytecode runner written in C++. It loads a game's `data.win` straight from the SD card and runs it on
the DSi's ARM9 at 134 MHz, using the DSi's 16 MB of RAM and its 3D engine for drawing.

> **About the name:** it is a roll, like a cinnamon roll. It is a nod to
> [Cinnamon](https://project-sunshine-native.github.io/website/) (Project Sunshine's 3DS/Wii/Wii U port)
> and to [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch), the runners that inspired
> this project. See [Credits](#credits).

**Rolly DS does not include any game files.** You need your own legally obtained copy of the game.

---

## Table of contents

* [Status](#status)
* [What you need](#what-you-need)
* [Setting up the SD card](#setting-up-the-sd-card)
* [Playing](#playing)
* [Building](#building)
* [How it is made fast enough](#how-it-is-made-fast-enough)
* [Credits](#credits)
* [License](#license)

## Status

Experimental. Developed and measured mostly in a cycle-approximate DSi simulator, and tested on hardware
by the author.

| Area | State |
| --- | --- |
| Undertale (Ruins, Snowdin, Waterfall, Hotland, battles) | Playable; many rooms still run below full speed |
| Saving and loading | Works (`sd:/reGML/saves`) |
| Sound effects and music | Works, through a pre-converted sound pack |
| Dialogue and menus | Shown large on the bottom screen, with the speaker's portrait |
| Script errors | Logged on the bottom screen and skipped; the game keeps running |
| Running out of RAM in a frame | That frame is skipped instead of crashing |
| Original DS / DS Lite | Not supported (4 MB of RAM is not enough) |
| DS mode (TWiLight Menu++, flashcarts) | Not supported: the ROM stops with a message asking for DSi mode |

Undertale targets 30 frames per second (33 ms per frame). Battles and most of the Ruins are close to
that. Heavy rooms (Hotland's lava rooms, parts of Waterfall, Snowdin's snow puzzle) are still slower.

## What you need

* A Nintendo DSi (or DSi XL) with [Unlaunch](https://problemkaputt.de/unlaunch.htm) installed.
* An SD card.
* Your own copy of the game: its `data.win` and, for music, its `.ogg` files.
* A PC (Linux, Windows or macOS) to convert the textures, fonts and sounds once.

## Setting up the SD card

1. Convert the game's graphics and sound on your PC. Run the command from the game's folder, with the
   `.ogg` files next to `data.win`:

   ```bash
   ./regml-linux pack-dsi data.win out/
   ```

   On Windows: `regml-windows.exe pack-dsi data.win out`

   On macOS, build the tool first (see [The PC tool](#the-pc-tool-pack-dsi-desktop-runner)), then run
   `./build/regml pack-dsi data.win out/`.

   This writes `regml-dsi.texpack` (textures resized for the DSi screens), `regml-dsi.fontpack` and
   `regml-dsi.sndpack` (sound effects and music) into `out/`.

   Options:
   * `--audio-rate 16000`: smaller sound pack, lower quality (default 22050 Hz).
   * `--no-audio`: textures and fonts only.
   * `--audio-only`: rebuild only the sound pack.
   * `--scale 0.8`, `--max-dim 2048`: texture scale (defaults shown).

2. Copy the files to the SD card:

   ```text
   sd:/regml-dsi.nds
   sd:/reGML/data.win
   sd:/reGML/regml-dsi.texpack
   sd:/reGML/regml-dsi.fontpack
   sd:/reGML/regml-dsi.sndpack
   ```

   Without the sound pack the game runs silent. The texture and font packs are strongly recommended.

   Use the ROM and the PC tool from the same release: packs made by a different version may not work.

## Playing

Start `regml-dsi.nds` from Unlaunch in **DSi mode at 134 MHz**. In TWiLight Menu++, open the game's
settings and set **Run in** to DSi mode; started in DS mode, the ROM only shows a message asking for
DSi mode.

* The game is drawn on the top screen.
* Dialogue, menus and messages from the runner (packs found, skipped script errors, memory) appear on
  the bottom screen.
* Saves go to `sd:/reGML/saves/`.

## Building

### The DSi ROM

You need [BlocksDS](https://blocksds.skylyrac.net/) (1.x or 2.x) and libpng and zlib built for the
ARM9 (`-mthumb -mcpu=arm946e-s+nofp`, with `-specs=$BLOCKSDS/sys/crts/ds_arm9.specs`). `PNG_PREFIX`
must hold `include/{png.h,zlib.h}` and `lib/{libpng.a,libz.a}`.

```bash
make -f Makefile.blocksds BLOCKSDS=/opt/blocksds/core PNG_PREFIX=/path/to/libpng-arm9
```

With BlocksDS 2.x, which lives under the Wonderful toolchain, pass its paths:

```bash
make -f Makefile.blocksds BLOCKSDS=/opt/wonderful/thirdparty/blocksds/core \
  WONDERFUL_TOOLCHAIN=/opt/wonderful PNG_PREFIX=/path/to/libpng-arm9
```

The official BlocksDS Docker image (`skylyrac/blocksds:slim-latest`) works on Linux, Windows and
macOS; it needs `python3` added for the build scripts. BlocksDS can also be installed natively on
macOS through the Wonderful toolchain, as its website describes.

The output is `regml-dsi.nds`. The build places the interpreter loop and other hot code in ITCM
(`tools/dsi_itcm.py`). ITCM is almost full, so large additions to `GameSession::Impl::execute` can
overflow it.

### The PC tool (`pack-dsi`, desktop runner)

You need CMake, pkg-config, libpng, zlib, bzip2, libogg, libvorbis and SDL2.

On macOS, install them with [Homebrew](https://brew.sh/):

```bash
brew install cmake pkg-config libpng libvorbis bzip2 sdl2
```

and add `-DBZip2_ROOT="$(brew --prefix bzip2)"` to the first `cmake` command below. The CI builds and
tests this on macOS (`macos-latest`) on every push to `main`.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build -j
```

The `regml` binary in `build/` packs games for the DSi (`regml pack-dsi`), runs games on the desktop
(`regml run data.win`) and inspects them (`regml --help`).

## How it is made fast enough

The DSi has an ARM946E-S at 134 MHz, no floating-point unit, 16 MB of RAM and 32 KB of fast
instruction memory (ITCM). Main changes over reGML:

* **Interpreter:** the most common bytecode instructions run in a separate ARM-mode loop in ITCM,
  with a shared variable cache and built-in functions reached through a jump table.
* **Native versions of heavy scripts:** a few of the game's most expensive scripts and draw events
  (the dialogue writer, Hotland's lava haze, conveyors, edges and cogs, Waterfall's foreground) also
  exist as C++ code. They are used only when the script's bytecode matches a known hash exactly;
  otherwise the original bytecode runs. Each one is checked against the bytecode on the desktop:
  rendered frames must hash identically.
* **Graphics:** textures are resized on the PC to the size they are shown at on the DSi and uploaded
  on demand. Off-screen tiles and sprites are culled early, and repeated quads are sent to the 3D
  engine in batches.
* **Collisions:** a spatial grid that is reused while nothing moves, precomputed mask rows and
  columns, and cached collision routes.
* **Memory:** decoded scripts are kept only while RAM allows, big staging buffers are freed, and
  particle bursts are capped when memory is low.
* **Robustness:** script errors are logged and skipped, and running out of RAM skips the frame
  instead of stopping the game.

The full history of the port is in the git log (`DSi ...` commits).

## Credits

Rolly DS is developed and maintained by **[GtmanQXt](https://github.com/GtmanQXt)**. The people and
projects below are credited for their work; they are not maintainers of this repository.

* **[reGML](https://github.com/TimGoTheCreator/reGML)** by **TimGoTheCreator (Tymofiy Zakharchuk)**:
  the GameMaker runner Rolly DS is built on, including its experimental DSi branch. Rolly DS is a fork
  of reGML. Its original README is in [docs/reGML-README.md](docs/reGML-README.md).
* **[Butterscotch](https://github.com/ButterscotchRunner/Butterscotch)** by the ButterscotchRunner
  team: the open-source GameMaker runner that started this project. The first DSi experiments were
  made on Butterscotch, and its design was a reference throughout. No Butterscotch code is included.
* **[Cinnamon / Project Sunshine](https://project-sunshine-native.github.io/website/)** by
  @casrielasriel and @grayforz24682: the 3DS, Wii and Wii U port whose approach to speed was studied
  for this port, and the inspiration for the name. No Cinnamon code is included.
* **[BlocksDS](https://blocksds.skylyrac.net/)** and **libnds**: the DSi SDK and toolchain.
* **[Unlaunch](https://problemkaputt.de/unlaunch.htm)** by Martin Korth: runs the ROM in DSi mode.
* **Undertale** is by **Toby Fox**. Rolly DS is not affiliated with or endorsed by Toby Fox, YoYo
  Games or Nintendo, and it does not include any of their files.

## License

Rolly DS is distributed under the **Mozilla Public License 2.0**, the license of reGML. See
[LICENSE](LICENSE). Libraries under `vendor/` keep their own licenses.
