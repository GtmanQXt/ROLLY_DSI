<h1 align="center">🍥 ROLLY DSi 🍥</h1>

<p align="center">
  <b>A GameMaker bytecode runner for the Nintendo DSi, built to play Undertale on real hardware.</b>
</p>

ROLLY DSi is an independent project that grew out of [reGML](https://github.com/TimGoTheCreator/reGML), a GameMaker
bytecode runner written in C++. It loads a game's `data.win` straight from the SD card and runs it on
the DSi's ARM9 at 134 MHz, using the DSi's 16 MB of RAM and its 3D engine for drawing.

> **About the name:** it is a roll, like a cinnamon roll. It is a nod to
> [Cinnamon](https://project-sunshine-native.github.io/website/) (Project Sunshine's 3DS/Wii/Wii U port)
> and to [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch), the runners that inspired
> this project. See [Credits](#credits).

**ROLLY DSi does not include any game files.** You need your own legally obtained copy of the game.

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
| Saving and loading | Works (`sd:/ROLLY/saves`) |
| Sound effects and music | Works, through a pre-converted sound pack |
| Dialogue and menus | Shown large on the bottom screen, with the speaker's portrait |
| Script errors | Logged on the bottom screen and skipped; the game keeps running |
| Running out of RAM in a frame | That frame is skipped instead of crashing |
| Original DS / DS Lite | Not supported (4 MB of RAM is not enough) |
| DS mode (TWiLight Menu++, flashcarts) | Not supported: crashes with a data abort. Use DSi mode |

Undertale targets 30 frames per second (33 ms per frame). Battles and most of the Ruins are close to
that. Heavy rooms (Hotland's lava rooms, parts of Waterfall, Snowdin's snow puzzle) are still slower.

## What you need

* A Nintendo DSi (or DSi XL) with [Unlaunch](https://problemkaputt.de/unlaunch.htm) installed.
* An SD card.
* Your own copy of the game: its `data.win` and, for music, its `.ogg` files.
* A PC (Linux or Windows) to convert the textures, fonts and sounds once.

## Setting up the SD card

1. Convert the game's graphics and sound on your PC. Run the command from the game's folder, with the
   `.ogg` files next to `data.win`:

   ```bash
   ./regml-linux pack-dsi data.win out/
   ```

   On Windows: `regml-windows.exe pack-dsi data.win out`

   This writes `rolly-dsi.texpack` (textures), `rolly-dsi.fontpack` and
   `rolly-dsi.sndpack` (sound effects and music) into `out/`.

   Options:
   * `--audio-rate 16000`: smaller sound pack, lower quality (default 22050 Hz).
   * `--no-audio`: textures and fonts only.
   * `--audio-only`: rebuild only the sound pack.
   * `--scale 1`, `--max-dim 2048`: texture scale (defaults shown). Since v71 the map and the battles
     show a texel per pixel: packs made with an older version (scale 0.8) work but look blurry.

2. Copy the files to the SD card:

   ```text
   sd:/rolly-dsi.nds
   sd:/ROLLY/data.win
   sd:/ROLLY/rolly-dsi.texpack
   sd:/ROLLY/rolly-dsi.fontpack
   sd:/ROLLY/rolly-dsi.sndpack
   ```

   Cards set up for v77 or older keep working as they are: the folder `sd:/reGML` and the packs named
   `regml-dsi.*` are used when the new ones are not there. To move to the new name, rename the folder
   (the saves are inside it).

   Without the sound pack the game runs silent. The texture and font packs are strongly recommended.

   Use the ROM and the PC tool from the same release: packs made by a different version may not work.

## Playing

Start `rolly-dsi.nds` from Unlaunch in **DSi mode at 134 MHz**.

* The game is drawn on the top screen, at its original resolution: it shows 256x192 of the game's 320x240
  view, following the player.
* Outside battles, drag on the touch screen to look at the rest of that view; **L** goes back to the player.
* In battle menus, **L** and **R** go to the previous and the next option.
* Dialogue, menus and messages from the runner (packs found, skipped script errors, memory) appear on
  the bottom screen.
* Saves go to `sd:/ROLLY/saves/` (`sd:/reGML/saves/` on cards with the old folder).

## Building

### The DSi ROM

You need [BlocksDS](https://blocksds.skylyrac.net/) and libpng and zlib built for the ARM9.

```bash
make -f Makefile.blocksds BLOCKSDS=/opt/blocksds/core PNG_PREFIX=/path/to/libpng-arm9
```

The output is `rolly-dsi.nds`. The build places the interpreter loop and other hot code in ITCM
(`tools/dsi_itcm.py`). ITCM is almost full, so large additions to `GameSession::Impl::execute` can
overflow it.

### The PC tool (`pack-dsi`, desktop runner)

You need CMake, libpng, zlib, libogg and libvorbis.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build -j
```

The PC tool, still called `regml`, is built in `build/`. It packs games for the DSi (`regml pack-dsi`), runs games on the desktop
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

ROLLY DSi is developed and maintained by **[gtman](https://github.com/GtmanQXt)**. The people and
projects below are credited for their work; they are not maintainers of this repository.

* **[reGML](https://github.com/TimGoTheCreator/reGML)** by **TimGoTheCreator (Tymofiy Zakharchuk)**:
  the GameMaker runner ROLLY DSi is built on, including its experimental DSi branch. ROLLY DSi started
  as a port of reGML and now goes its own way, with its own name and releases. reGML's original README is in [docs/reGML-README.md](docs/reGML-README.md).
* **[Butterscotch](https://github.com/ButterscotchRunner/Butterscotch)** by the ButterscotchRunner
  team: the open-source GameMaker runner that started this project. The first DSi experiments were
  made on Butterscotch, and its design was a reference throughout. No Butterscotch code is included.
* **[Cinnamon / Project Sunshine](https://project-sunshine-native.github.io/website/)** by
  @casrielasriel and @grayforz24682: the 3DS, Wii and Wii U port whose approach to speed was studied
  for this port, and the inspiration for the name. No Cinnamon code is included.
* **[BlocksDS](https://blocksds.skylyrac.net/)** and **libnds**: the DSi SDK and toolchain.
* **[Unlaunch](https://problemkaputt.de/unlaunch.htm)** by Martin Korth: runs the ROM in DSi mode.
* **Undertale** is by **Toby Fox**. ROLLY DSi is not affiliated with or endorsed by Toby Fox, YoYo
  Games or Nintendo, and it does not include any of their files.

## License

ROLLY DSi is distributed under the **Mozilla Public License 2.0**, the license of reGML. See
[LICENSE](LICENSE). Libraries under `vendor/` keep their own licenses.
