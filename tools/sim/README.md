# DSi simulator and measurement scripts

These are the tools used to measure and check ROLLY DSi without a console. They contain no game
files: you point them at your own `data.win`, packs and `.ogg` files.

**What they are.** The DSi build of the runner (the same objects as `rolly-dsi.nds`) is linked into
a program that QEMU runs in user mode (`qemu-arm`), with stubs in place of the DSi hardware. QEMU
plugins count what runs each frame:

* `qemu-plugins/pf.c`: instructions per frame, weighted to approximate ARM946E-S cycles. The scripts
  turn them into milliseconds at 134 MHz (62000 units per ms).
* `qemu-plugins/dsicache.c`, `dsicache_tag.c`: the same plus a model of the DSi's 8 KB instruction and
  4 KB data caches, per function or per game script (`-DREGML_SIM_TAG=1` builds). Derived from QEMU's
  `contrib/plugins/cache.c` (GPL-2.0-or-later, Mahmoud Mandour); they keep that license. They are
  separate tools and are not part of the runner.

The numbers are estimates: they track real hardware well enough to compare two builds, not to the
millisecond. Always confirm on a DSi.

## Workspace

Every script reads the workspace folder from `ROLLY_SIM`:

```text
$ROLLY_SIM/
  blocksds/            BlocksDS (same version that builds the ROM)
  tc/wrap/             arm-none-eabi-* (xpack GCC 15.2.1), wrapped for picolibc
  stdcxx-pico/         libstdc++ built for picolibc (include/, lib/)
  deps/out/            libpng and zlib for the ARM9
  qemu-src/build/      QEMU 8.2.2 built with --enable-plugins (qemu-arm)
  qplug/*.so           the plugins above, built against QEMU's qemu-plugin.h
  sim/                 runner/ sources and the linked .elf files
  sim/nds/*.o          dlmalloc and mem* objects from BlocksDS
  simgl/*.o            libnds videoGL compiled for the simulator
  ex3/lcmp.o           ARM soft-float compare routines taken from libgcc
  atk_v31h/            YOUR game folder: data.win, regml-dsi.*pack, *.ogg (never commit it)
  games/ut/            YOUR data.win for desktop checks (never commit it)
  sweep/               mash.txt, rooms.txt and the per-room outputs
```

Only the sources are kept here. The toolchain, QEMU and the libnds objects have to be rebuilt for a
new workspace.

## Inputs

* `inputs/mash.txt`: presses Z, X and the arrows in a loop (keeps rooms busy).
* `inputs/navatk.txt`: plays from the start of the game into the first battle and the Dummy
  (the reference run for `pfdir.sh`).
* `inputs/nav6.txt`: a shorter run; its instruction count must not change when only speed changes.
* Room list: make `sweep/rooms.txt` from your own copy, one room name per line
  (`regml inspect data.win`).

## Usual steps

```bash
export ROLLY_SIM=/path/to/workspace
```

1. Build the ROM objects (`make -f Makefile.blocksds ...`), then link the simulator:
   `runner/buildsnd.sh NAME` makes `$ROLLY_SIM/sim/NAME.elf`.
2. Milliseconds per frame for one room: `scripts/run2.sh ELF ROOM FRAMES OUTDIR`; compare two
   builds over many rooms with `scripts/rank.py DIR_BEFORE DIR_AFTER N`.
3. The reference run from the start of the game: `scripts/pfdir.sh ELF OUT.txt NEWDIR`, then
   `scripts/cmppf.py BASE.txt OUT.txt` (battle entry, the Dummy's dust, Toriel, Flowey...).
4. Where the time goes: `scripts/prof.sh` per function, `scripts/proft2.sh` per game script.
5. Crashes and memory: `scripts/run1.sh ELF ROOM FRAMES OUTDIR` (`EAT=KB` eats heap first).

## Checks before a release

* `scripts/hostcheck.sh`: desktop build, unit tests and six reference frame hashes.
* `scripts/eqchk.sh ROOM FRAMES`: the frame hash with native scripts must equal the hash with
  `REGML_NO_NATIVE_SCRIPTS=1`.
* `runner/buildtop.sh` + `scripts/batchcmp.sh`: top-screen images from the simulated 3D engine, to
  compare two drawing paths pixel by pixel.
