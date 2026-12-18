# Memory on the DSi (v39)

## Leak check (December 2026)

- **Host, AddressSanitizer + LeakSanitizer:** 6 Undertale areas, 20,000 frames each (ruins, Snowdin
  spaghetti, Waterfall, Hotland fire6, Core, battle). No leaked allocation and no invalid access.
- **DSi simulator (`tools/sim`):** 8 areas, 12,000 frames each. Free heap stays flat in every room
  (it moves only while caches fill and empty). A 17,000-frame playthrough goes up and down with the
  rooms, with no steady fall.

So the engine does not leak. What can still end a game is a **peak**: a room that needs more RAM
at once than is free (Snowdin's spaghetti room leaves ~1 MB).

## Where the RAM goes at start-up (simulator, Undertale)

| Stage | Takes |
|---|---|
| package metadata (63,977 strings, 2.3 MB of text, kept in RAM) | ~3.5 MB |
| bytecode | ~2.8 MB |
| graphics metadata | ~2.8 MB |
| audio metadata + code names | ~1.5 MB |
| world (rooms, objects) | ~0.7 MB |

About 2.9 MB are free when the first room starts. Textures and sounds already stay on the SD card
(`regml-dsi.texpack`, `regml-dsi.sndpack`) and are read when needed; a RAM cache of textures only
uses memory the game does not need (it keeps 2.5 MB free).

## What v39 adds

- **Emergency reserve** (`src/platform/dsi/memguard.cpp`): 384 KB set aside at start. When an
  allocation does not fit, the reserve is freed so it succeeds. At the start of the next frame the
  game drops every cache that only saves SD reads (decoded scripts, picture caches, collision
  routes) and takes the reserve again once 512 KB more are free.
- **Collision route cache** limited to 4,096 entries on the DSi (it could grow to ~2 MB).

Simulator test with RAM taken away on purpose (spaghetti room): v38 stopped with "out of memory"
with 700 KB less; v39 keeps playing with 3 cache flushes in 3,000 frames. Frame times are the same
as v38.

## Possible next step

Keep the game's text on the SD card and load each string the first time it is used (up to ~2 MB
saved early in the game). Not done yet: every string is handed out as a pointer into that buffer,
so it needs care.
