# Architecture

CalcFront is split into a **portable game core** (`src/sim`, plain C, no
calculator headers) and a **front end** that draws and reads keys. The same core
runs on the calculator and in a PC test harness.

```
                 ┌────────────── src/main.c ──────────────┐
 keys ─────────▶ │ menus, setup, input, game loop (10 t/s) │
                 └───────┬───────────────────────┬────────┘
                         │ game_tick()           │ r_frame(), hud_*()
                 ┌───────▼───────┐       ┌───────▼────────┐
                 │   src/sim/    │──────▶│    src/ce/     │──▶ screen
                 │  game core    │ hooks │ renderer + HUD │
                 └───────▲───────┘       └────────────────┘
                         │ plat_map_open / plat_map_tiles
                 maps/calc/*.8xv (AppVars)     host/main.c (PC harness)
```

The core never draws. It tells the front end what changed through four hooks:
`ui_dirty(tile)` (a tile changed owner), `ui_dirty_unit(tile)` (a building
appeared, changed or vanished), `ui_event(type, a, b)` (messages for the
player) and `plat_map_*` (load map files).

## Memory layout on the calculator

| What | Where | Size |
|---|---|---|
| Tile map, 1 byte per tile | unused back half of video RAM (`0xD52C00`) | ≤ 64,000 B |
| Building bitmap, 1 bit per tile | right after the map (`0xD62C00`) | 8 KB |
| Railway bitmap + route-search scratch (`sim_mem_t`) | temporary `CFTMP` AppVar in user RAM | 20 KB |
| Everything else (players, attacks, units, caches, coarse route guide) | static RAM (BSS) | ~47 KB |
| Saved game | AppVars `CFSAVE0`, `CFSAVE1`... (8 KB each, archived when possible) | ~10 KB |
| Career stats | AppVar `CFSTAT` | ~400 B |
| Pro mode setting | AppVar `CFSET` | 1 B |
| Program code | user RAM, decompressed at launch | ~104 KB |

**Tile byte:** bits 5–6 terrain (0 water, 1 plains, 2 highland, 3 mountain).
Land: bits 0–4 owner (0 = nobody), bit 7 fallout. Water: bits 0–2 water body
(0 = lake or map frame, never sailed), bits 3–4 and 7 are scratch for the route
search. The map edge is always water, so the 4 neighbours of a land tile always
exist. Tiles are indexed `y * width + x` (`tile_t`, 16-bit; `0xFFFF` = none).

## `src/sim/`: the game core

| File | Role |
|---|---|
| `sim.h` | All shared types and declarations: tiles, players, attacks, units, events, the scratch block, and shift-free inline helpers (`tx`, `ty`, `bitget`, `bitset`). |
| `fx_tab.h` | Generated log2 and exp2 tables. The bitmap index tables (`g_bitHi`, `g_bitLo`, `g_bitMask`) are filled at startup by `sim_tables()`, in static RAM instead of program RAM. |
| `fx.c` | Fixed-point math (`fx_log2`, `fx_exp2`, `fx_pow` for OpenFront's `^0.6` and `^0.73`), random numbers (an 8-bit Jenkins generator), distances. Written with byte operations, because multi-bit shifts are slow loops on the eZ80. |
| `map.c` | Map file loading (header, size variants, nation list; the land total is counted from the tiles), ownership changes (`conquer`, `relinquish`), coastline queries, player bounding boxes and neighbours, straight lines, and ship routes: a greedy best-first search over one water body with a shared cache of routes. Long searches are guided by a coarse map of 8×8-tile cells: a breadth-first search over (cell, pool of water) from the goal gives each cell its distance, and the tile search expands the tile with the fewest cells left. Cells split by a headland keep a 2-bit pool number per tile so the guide never jumps across an isthmus. |
| `save.c` | Saving and resuming: core values, players, active attacks, units, then the owner and fallout of every land tile, run-length coded. Water, terrain, the structure bitmap, railways, ship routes and per-tick caches are rebuilt on load. The bytes go through `plat_save_write` / `plat_save_read`. |
| `game.c` | Game setup and spawning, the per-tick economy (troop cap, troop growth, gold, multipliers), player death, the land share (0.01%, from a cached reciprocal of the land left), the win check, and `game_tick()`, which runs every system in order. |
| `attack.c` | Land attacks: finds the front between two players, keeps a ring of 128 front tiles, and takes tiles with OpenFront's cost and loss formulas (terrain, defense posts, fallout, big-empire and traitor modifiers), cached per terrain type each tick. A landed boat's attack (`attack_start_at`, `active` = 2) only grows from the tiles around its landing, is never merged with another attack, and ends (refunding its troops) when that front is gone; saved games keep its front. Opposing attacks cancel troop for troop (you get a message when a bot counters yours), and an attack whose budget is full always takes its next tile, so a hopeless push ends instead of holding its troops forever. |
| `units.c` | The unit table (200 slots) shared by every unit type, building rules and prices, upgrades, capture on conquest, per-player counts cached each tick, nukes and SAM interception (a MIRV that lands keeps falling as one warhead per tick, so its 28 blasts never stall a frame), and `units_tick()`, which dispatches each unit to its update function. |
| `ships.c` | Transport boats (land on the target owner's coast nearest to the aimed tile that faces a sea the attacker touches, with no distance limit; leave from the attacker's coast nearest by sea, found with the coarse guide in `map.c`; then start an attack), ports and trade ships (OpenFront's spawn odds and weighted destinations, gold by distance), warships (targets, shells, health, repair at port, veterancy, capturing trade ships, player orders). |
| `rail.c` | Factories turn nearby cities, ports and factories into stations, links them with straight railways over land, sends trains to random reachable stops, and pays gold at each stop. Only changed track is repainted. |
| `diplo.c` | Relations, alliance requests and expiry, betrayal and traitor status. Relations fade back toward neutral by 1 point every 16 ticks (OpenFront: 0.05 a tick). |
| `ai.c` | Tribes (expand, retaliate, pick random neighbours) and nations (build economy and navy, nuke leaders, boat to weak overseas rivals, ask for help, betray on Hard and Impossible). Nations act every 80 / 64 / 56 / 40 ticks by difficulty and follow OpenFront's rules toward the player: attacks anger the defender by 60–90 by difficulty (hitting back at a hated attacker angers nobody), trade stops while they hate you and resumes on Easy and Medium once relations are neutral, enemies are forgotten when the war is over, they hit back only once saved up on Easy and Medium, and they spare you 3 times in 4 on Easy and 1 time in 4 on Medium. Each AI thinks on its own staggered schedule. |

**One tick** (`game_tick`): economy for every player → attacks → units (boats,
trade, warships, shells, trains, nukes, construction) → railways rebuilt if
needed → AI → diplomacy every 16 ticks → win check every 32 ticks.

## `src/ce/` and `src/main.c`: the calculator front end

| File | Role |
|---|---|
| `main.c` | Key scanning with real-time auto-repeat, the title, help, setup (with the Konami code for pro mode), career/game stats and info pages, pause screens, the five action keys and their menus, player actions (attack, boat, build, nuke, diplomacy, warship orders), event messages (only what needs attention: no trade income, finished buildings or captured trade ships), map discovery (`ti_Detect` on the `CFM2` signature), the scratch AppVar, saved games split over 8 KB AppVars, and the game loop: run the ticks that are due, then draw. |
| `ce/render.c` | Draws the map straight into video memory. When the camera moves by less than a screen, the picture already drawn slides by a block copy and only the strips that came into view are painted; a full redraw happens on zoom changes and big jumps. Otherwise each frame repaints only tiles that changed, the area under sprites that moved, and sprites or buildings that a 16×16 dirty-cell grid says were painted over. Sprites are pre-built masks (ships: x for boats, dot for trade, + for warships); at zoom 1 trade ships are 2x2 dots and trains are skipped. Also the cursor, nuke rings, explosion rings and the setup preview. |
| `ce/hud.c` | Number formatting (troops shown /10 like OpenFront, percentages, times), the screen layout for normal and pro mode, the status bar, the info line and the action-key bar. Each part remembers what it shows and is redrawn only when that changes. |
| `ce/ui.h` | Palette indices, screen layout, renderer and HUD declarations. |

Hand-written eZ80, each routine with a C version (suffix `_c`) that the PC
harness runs. A routine is kept in assembly only where it measured faster on
the calculator than its C version (pixel and rectangle fills, unit counting:
as fast in C, so C).

- `src/asm/front.s`: the attack front scan, a whole box of rows in one call
  (frontier tiles of the defender touching the attacker, reservoir-sampled
  into the ring);
- `src/asm/attack.s`: the per-tick setup and the tile loop of an attack, and
  the small helpers they use (24-bit division, Q8 multiply, free-land cost,
  `rnd_n` for small ranges), plus the terrain-type rotate in `attack.c`;
- `src/asm/mapconq.s`: `conquer` (owner, bounding box, coast counts) and
  `scan_player` (a player's neighbours);
- `src/asm/mapsrch.s`, `src/asm/mapbfs.s`: the ship route search loop (heap and
  guide key inlined) and the coarse guide's breadth-first search;
- `src/asm/econ.s`: troop growth and gold (`econ_grow`, the common case; rare
  cases fall back to C), troop caps (`calc_max`) and relation decay;
- `src/asm/units.s`: the unit loop's walk to the next unit with work to do,
  and the structure lookup by tile;
- `src/asm/draw.s`: `paint_rect` (also the full redraw) and `repaint_tile`,
  sprite blits, tile-to-screen coordinates and the dirty-cell grid;
- `src/asm/fx.s`: `fx_log2`, `fx_exp2` and `fx_pow`.

**Checking the assembly.** Results must equal the C versions bit for bit:
the benchmark's checksums (calculator) must equal the PC harness's at every
checkpoint, and a self-test build compares every assembly routine with its
C version on random and edge inputs and on copies of the live game:
`make CFLAGS="-Wall -Wextra -Oz -fno-inline-functions -fno-jump-tables -DCF_SELFTEST -DCF_TESTS=1"`
(same `LTOFLAGS`). At tick 500 of a game it shows the mismatches per module,
all of which must be 0. All the tests together do not fit in RAM next to the
game's work area, so `CF_TESTS` picks one per build: 1 attack, 2 map,
4 economy, 8 units, 16 drawing. The profiling
build only checks `fx.s`. `-DCF_NOASM` builds the game on the C versions alone
(the makefile then leaves `src/asm/` out).

**Code size and speed rules.** The build uses `-Oz -fno-inline-functions`:
inlining big functions into their callers makes eZ80 code larger. Small helpers
on hot paths are `FORCE_INLINE` instead. `player_t` and `unit_t` are padded to
256 and 32 bytes so indexing is a shift, not a multiply call. Bit tests on
32-bit player masks read one byte (`MASKBIT`, `MASKSET`, `MASKCLR`): a variable
32-bit shift is a slow library loop. Each player's coasts are counted per water
body as tiles change hands, so finding the seas a player can sail needs no scan.

## Other folders

| Path | Role |
|---|---|
| `host/` | PC harness: runs the core with AIs on every side, checks the whole game state every 128 ticks under AddressSanitizer and UBSan (including the land share), can save and reload a game mid-run and compare the state (`CF_SAVE`), reports route-search statistics, and can dump frames as images. |
| `tools/mapconv.py` | Converts OpenFront maps into CalcFront files: downscales, classifies terrain, labels water bodies, snaps nation positions, builds Normal and Large variants, compresses with ZX0, writes `maps/calc`, `maps/pc` and `maps/preview`. |
| `tools/fetch_maps.sh` | Downloads the OpenFront map sources into `vendor/`. |
| `tools/cemu_run.py`, `tools/cemu-headless-launch.patch` | Plays key scripts in a headless CEmu and saves screenshots. |
| `maps/` | Map AppVars, previews and their CC BY-SA licence. |
| `packaging/` | Text shipped in the release zip and the release notes. |
| `.github/workflows/build.yml` | Builds, packages and publishes `CalcFront.zip`. |

**Save (`CFSAVEn`):** the front end's header (`CFS1`, map AppVar name, zoom,
speed, cursor), then `save.c`'s stream (`CFG2`, core values including match
stats, players, active attacks without their front sample, units, run-length
coded land tiles, `CFG2`). Older `CFG1` game streams still load with zeroed
match statistics. A part is archived only if that needs no garbage collect:
the OS would ask about it on a 16-bit screen and wipe the map in video memory.

**Career stats (`CFSTAT`):** a compact profile record with aggregate play time,
results, map counts and match totals. It is written once when a game finishes
or is abandoned without a save to continue later, not during the simulation.

**Map file (`CFM2`):** name, compression flag, then for each size variant its
width, height, land tile count, scale (original tiles per CalcFront tile ×16)
and data offset, then up to 40 nations (position as a fraction of the map,
name), then the tile data, ZX0-compressed on the calculator.

## Profiling

Build with `make CFLAGS="-Wall -Wextra -Oz -fno-inline-functions -fno-jump-tables -DCF_PERF"`.
Every 100 ticks the bottom of the screen shows the time spent in each part:
economy, attacks, units, AI, buildings, moving sprites, erasing, tiles, cursor,
full redraws and HUD.

That build is also a **benchmark**: a new game uses a fixed seed, the human
spawns on its own and watches at x4 speed, and alliance requests stay
unanswered. At tick 2000 it shows the totals, a page of finer timers (front
scans, conquests, routes, ports...) with route statistics, a check of the
assembly scan against the C one, and a checksum of the game state. The PC
harness prints the same checksum for the same game:
`CF_HUMAN=1 CF_SIZE=1 ./host/cfhost world 2 20 10 2000 12648430` (World Large,
Hard, 20 nations, 10 tribes on the setup screen), and both show checksums at
ticks 0, 1, 2, 5 ... 2000, so a difference points at the first tick that went
wrong. Equal checksums mean the calculator played exactly the game the PC did.
Random numbers are drawn in a fixed order (`rnd`, `rnd_tile`): inside one
expression, C lets each compiler pick its own order.

