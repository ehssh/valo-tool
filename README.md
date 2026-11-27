# Valorant DMA Box ESP

Second-PC box ESP for Valorant. An FPGA DMA card reads the
game's memory through MemProcFS (read-only, nothing is injected or written to the game). Boxes
and health bars for the players are drawn on a black fullscreen window, and a hardware fuser
chroma-keys that window onto the game picture.

## Requirements

* A second PC with an FPGA DMA card connected to the gaming PC.
* A hardware fuser that keys out pure black (`#000000`).
* Windows 10 or newer on the second PC.
* Visual Studio 2026 (v145 toolset) to build.

## Build and run

1. Open `Valorant DMA ESP.slnx` in Visual Studio and build **Release | x64**.
   The build copies `vmm.dll`, `leechcore.dll`, `FTD3XX.dll`, `offsets.json` and `settings.json`
   next to the exe (`x64\Release\`). The JSON files are only copied when the project copy is
   newer, so edits you make next to the exe are kept.
2. Run `x64\Release\Valorant DMA ESP.exe` as administrator.
3. The program waits for the game, and finds it again if the game is restarted. The ESP is on
   from the start; a short hint at the top of the screen reminds you of the keys.

| Key | Action |
|-----|--------|
| F1 | Open / close the menu |
| F2 | Exit |
| Esc | Close the menu (while it has focus) |

The hotkeys are global, so the console doesn't need focus. All output also goes to
`valorant-esp.log` next to the exe.

## The menu

F1 opens the menu on top of the overlay. Drag it by its title bar; use the mouse to click,
drag sliders and scroll, and the keyboard to type into text boxes (Ctrl+V pastes). Every change
applies straight away and is saved to `settings.json` when the menu closes (or with
**Save now**).

* **Visuals** - ESP on/off; box, outline, thickness, fit-to-skeleton and padding; skeleton and
  its line thickness; health bar. Box and skeleton are independent: use either or both.
* **Colours** - box, outline, skeleton and health-bar colours with a colour picker (hue bar,
  saturation/value square, hex box, presets); the menu's accent colour and size.
* **Advanced** - vsync, stale-data cut-off, enemy sanity limits, the fallback box shape,
  read timings, the DMA options and a **Reconnect DMA** button (the game keeps running).
* **Info** - live status (DMA / game, PID, enemies on screen, reads per second, overlay FPS),
  hotkeys, **Save now**, **Reset to defaults** (click twice) and **Exit program**.

## offsets.json

The game offsets. Every key must be present and valid, or the program refuses to start (unknown
keys, duplicates and typos are reported with a line number). Values are hex, with or without
`0x`. After a game update, `UWorld` (and possibly others) will change and has to be updated for
the new build.

## settings.json

Optional - everything in it can be changed from the menu, which rewrites the file when it saves
(so comments you add by hand are not kept). Any key you leave out keeps its default. `//` and
`/* */` comments are allowed.

| Key | Default | Meaning |
|-----|---------|---------|
| `device` | `fpga://algo=0` | MemProcFS `-device`. |
| `memmap_auto` | `true` | `-memmap auto`: MemProcFS reads the physical memory map from the target itself. |
| `background_refresh` | `false` | `true` = MemProcFS's own refresh thread (includes a 5-minute "slow" refresh that causes a short hitch). |
| `allow_paged_reads` | `false` | Let the slow pointer walk read paged-out or compressed memory. |
| `fpga_register_fix` | `false` | DMALibrary's PCIe register write after opening the device. Experimental. |
| `tick_interval_us` | `2000` | Hot-read period. |
| `resolve_interval_ms` | `100` | Pointer re-walk period (it also runs immediately on any detected change). |
| `chain_interval_ms` | `1000` | UWorld → PlayerController re-walk period. |
| `max_sane_health` | `200` | Health outside (0, this] counts as a bad read. |
| `assumed_max_health` | `100` | Health bar denominator unless more health has been seen. |
| `min_mesh_world_distance` | `500` | The Mesh fallback is only trusted this far from the origin. |
| `box_head_above` / `box_foot_below` / `box_radius` | `90` / `100` / `38` | Fallback capsule around the RootComponent, in cm. Used when the skeleton can't be read, or with `box_from_bones` off. |
| `skeleton` | `true` | Draw the stick figure. |
| `box_from_bones` | `true` | Size the box from the bones, so it fits each player and pose. |
| `bone_box_padding` | `0.06` | The bone box grows by this fraction of its height on every side. |
| `max_bone_distance` | `3000` | A bone further than this (cm) from the enemy counts as a bad read (plain box instead). |
| `skeleton_color` | `#FFFFFF` | Must not be `#000000`. |
| `skeleton_thickness` | `1` | Pixels. |
| `esp_enabled` | `true` | Master switch for the ESP. |
| `box` | `true` | Draw the box. |
| `box_outline` | `true` | Dark 1 px outline inside and outside the box. |
| `vsync` | `true` | `false` = present immediately, with tearing if supported. |
| `stale_ms` | `500` | Don't draw data older than this. |
| `box_color` / `outline_color` / `bar_bg_color` | `#F02C56` / `#202020` / `#282828` | Must not be `#000000` (the key colour). |
| `box_thickness` | `2` | Pixels. |
| `health_bar` | `true` | |
| `menu_accent` | `#F02C56` | The menu's highlight colour. |
| `menu_scale` | `1.0` | Menu size, on top of Windows' display scaling (0.5 - 3). |
| `menu_x` / `menu_y` | `-1` / `-1` | Where the menu was left, in pixels; `-1` = centred. |

If something misbehaves, try these one at a time:
`"background_refresh": true`, then `"memmap_auto": false`, then `"vsync": false`.

## How it works

Three threads:

* **main** (`src/main.cpp`): loads the config, opens the DMA device, starts the other two
  threads and polls the hotkeys.
* **data** (`src/game/World.cpp`): the only thread that touches the DMA handle. Every 2 ms:
  1. `Vmm::Maintain` expires MemProcFS's memory and page-table caches on MemProcFS's own
     schedule (the program runs MemProcFS with `-norefresh`, see below).
  2. Attaches to `Valorant-Win64-Shipping.exe` if needed.
  3. Once a second, walks the pointer chain: `[[base+UWorld]]` = UWorld → GameInstance and
     GameState → LocalPlayer → PlayerController → local pawn and CameraManager.
  4. Every 100 ms, or when a change is detected, resolves the enemies: PlayerState array →
     SpawnedCharacter / PawnPrivate → DamageHandler, RootComponent, Mesh, WasAlly → the
     Mesh's bone array and rig.
  5. Hot read, a single scatter request: the camera view, each enemy's health, position and
     skeleton bones, plus the world pointer and the PlayerState array as change detectors.
  6. Projects each enemy's skeleton (or the fallback capsule) to a screen box and lines, and
     publishes them to a lock-free triple buffer.
  7. Auto-recovery: if an enemy that was drawn before stays unreadable, the DMA caches are
     expired, then the DMA connection is reopened.
* **render** (`src/render/Overlay.cpp`): Direct3D 11 + Direct2D, flip-model swap chain with a
  one-frame latency waitable, vsync. Takes the newest boxes right before drawing, so boxes on
  screen are at most one refresh old. Drawing is aliased with integer pixel edges and the
  background is cleared to exactly `#000000`, so the chroma key is pixel-exact. The mouse
  cursor is hidden over the overlay unless the menu is open. The F1 menu (`src/render/Menu.cpp`)
  is a small immediate-mode GUI drawn with Direct2D + DirectWrite on top of the ESP. It edits
  the render thread's copy of the settings and hands each change to the data thread through a
  versioned, mutex-guarded store (`SettingsStore` in `World.h`); the data thread picks up the
  new copy on its next tick.

Notes:

* **`-norefresh`.** MemProcFS's background refresh thread runs a "slow" refresh about every
  300 s (process walk, registry, services, pool, memory map, ...) under its master lock, which
  causes a visible hitch. There is no option to change its period, so the program starts
  MemProcFS with `-norefresh` and only runs the two cheap parts itself (memory-cache and
  page-table-cache expiry). The process list is only refreshed while waiting for the game or
  when the game's module stops being readable.
* **Hot-path reads use `VMMDLL_FLAG_NOPAGING`,** so a paged-out page fails at once instead of
  MemProcFS trying to rebuild it from the compressed store.
* **Every read reports success.** Each scatter read records how many bytes it actually got, so
  a failed read is never mistaken for a real 0.
* **Boxes** are the screen bounds of the enemy's capsule as an upright cylinder (12 points on
  each end cap), so they stay correct when looking down or up at a player. All maths is double
  precision.
* **Skeletons** (`src/game/Skeleton.h`). The players use two rigs that are identical except
  for helper bones: the tall rig has one extra bone before the right arm and one more before
  the legs. So each of the 17 stick-figure bones is `base index + shift × step`, with shift 0
  or 1. The rig is told apart by the bone count (102/103 = rig 0; 94/105/106 = rig 1). For any
  other count, it checks which bone mirrors the left shoulder (bone 25). Each tick reads only
  the 17 bone positions plus the Mesh's `ComponentToWorld`, about 500 bytes per player, in the
  same single request. A skeleton that is incomplete, far from the player or behind the camera
  is not drawn, and that player gets the capsule box instead.
* **CR3/DTB fix** (from DMALibrary) runs only if the game's module can't be found normally.

## Source layout

```
src/main.cpp            start-up, hotkeys, shutdown
src/core/               Log (console + file), Json (flat parser), Config (offsets + settings),
                        Pacer (high-res tick timer), Frame (EspFrame + lock-free triple buffer)
src/dma/Dma.*           MemProcFS wrapper: open, attach, CR3 fix, cache maintenance, scatter
src/game/World.*        data thread: chain walk, resolve, hot read, checks, recovery
src/game/Skeleton.h     bone table, rig detection, stick-figure lines
src/math/               UE5 types, Camera (W2S + cylinder box)
src/render/Overlay.*    D3D11 + D2D overlay window, input for the menu
src/render/Menu.*       the F1 menu (widgets, colour picker, tabs)
third_party/memprocfs/  MemProcFS v5.17 headers, import libs and DLLs (AGPL-3.0 licence)
```

## Credits and licence

Uses [MemProcFS / LeechCore](https://github.com/ufrisk/MemProcFS) by Ulf Frisk, licensed under
AGPL-3.0 (see `third_party/memprocfs/LICENSE`). The CR3 fix and the FPGA register write follow
DMALibrary.
