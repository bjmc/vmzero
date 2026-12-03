# VMZero — a VMU emulator for Flipper Zero

A minimal Sega VMU (Dreamcast memory card) emulator for the Flipper Zero,
built on the plain-C core from [`pleft/PSP2DC`](https://github.com/pleft/PSP2DC)
(`psp/app/vmu_core.c`, derived from libevmu). The goal is *playable*, not
cycle-accurate, inside the Flipper's tight RAM budget.

Status: **Phase 2** — playable. The app opens on a menu, picks a `.VMS` with
the native file browser, loads it straight into a 64 KiB trimmed card, emulates
the VMU at 60 Hz, renders its 48x32 LCD at 2x, and maps the Flipper's buttons.
Saves are not written back yet (see "Keeping saves possible").

## Layout

| Path | What it is |
| --- | --- |
| `src/vmu_core.c`, `src/vmu_core.h` | Emulator core (upstream, plus the trimmed-flash change below) |
| `src/vmzero.c` | The app: menu, pick, load, run loop, input, exit |
| `src/vmu_screen.c`, `src/vmu_screen.h` | VMU LCD -> canvas (2x, centred) |
| `src/vmzero_i.h` | App struct, menu options, frame step, paths |
| `src/cardfs.c`, `src/cardfs.h` | Vendored VMU filesystem (unmodified, libc-only; not yet used by the app) |
| `application.fam` | FAP manifest; builds every `src/*.c` |
| `tools/` | Host-side checks (see "Verifying") |
| `licenses/` | Upstream licences (PSP2DC MIT, libevmu MIT) |
| `images/` | Icon assets compiled into the FAP |
| `vmu_pack/` | Test `.vms`/`.vmi`/`.dci` files, gitignored (126 games, all ≤ 64 KiB) |
| `scratch/`, `build/` | Local clones and check binaries, gitignored |

## Toolchain

Dependencies are managed with `uv` (see `pyproject.toml`); `ufbt` builds the FAP.

```sh
uv sync                     # install ufbt + the flipper MCP server
just patch-mcp              # make MCP-injected button presses reach the GUI
just build                  # build dist/vmzero.fap
just launch                 # build, upload and start on a connected Flipper
just check                  # verify every game in vmu_pack/ (see "Verifying")
just clean                  # wipe dist/ and build/ (scratch/ is kept)
```

Build artifacts land in `dist/`; the ufbt SDK cache lives in `~/.ufbt`.

## Upstream dependencies (what we did *not* vendor)

`vmu_core.c/.h` is self-contained (`stdlib.h`, `string.h` only). The rest of
PSP2DC's `psp/app/` is host glue in two layers:

A full shallow clone of upstream sits in `scratch/PSP2DC` (`just upstream`),
so the vendored files can be diffed and the tooling in `scripts/dev/` used
without network access. If that clone is ever missing, its `psp/app/cardfs.c`
was pinned at commit `650a899`.

| Upstream file | Needs | Verdict for us |
| --- | --- | --- |
| `vmu_game.c/.h` | `pspkernel.h`, `psprtc.h`, `pspaudio.h`, `vmu_sa.h` | **Reimplement, don't vendor.** It is ~110 lines of PSP glue: a `static VmuCore *g_core`, `memcpy` of the 128 KiB card (plus a second 128 KiB copy in `g_card_at_start`), `sceKernelGetSystemTimeLow()` as the frame clock, an LCD transpose loop, and a PSP audio thread. On Flipper the equivalent is `vmu_core_run(us)`, a canvas blit, and an optional PWM buzzer. |
| `cardfs.c/.h` | libc only (`stdio.h`, `string.h`, `snprintf`) | **Candidate for vendoring later.** ~530 lines of plain-C VMU filesystem handling over a 128 KiB image: list/copy/delete saves, `cardfs_add`, `cardfs_import_vms/dci`, `cardfs_vms_is_game`, defrag/check/repair. This is exactly the layer that lets us run a raw `.VMS` without a pre-built card image — and upstream tests it on the host (`scripts/dev/cardfs-test.c`), so it should port to Flipper with only `snprintf` and no PSP symbols. |
| `cards.c/.h` | `pspkernel.h`, `pspiofilemgr.h` | Mostly skip: PSP file IO, which Flipper's Storage API replaces. **But port one function:** `cards_format()` (20 lines) lays out an empty card and is pure byte maths — `cardfs.c` has no formatter. Swap its `sceRtcGetCurrentClockLocalTime` for the Flipper RTC and we can format a blank card on the SD card at first run instead of shipping a 128 KiB blob. |
| `vmu_sa.c/.h` | PSP + `cards`/`cardfs`/`vmu_game` | Skip: standalone VMU shell (GAME/TIME/FILE modes), out of scope. |

## Emulator core API (from `vmu_core.h`)

```c
/* one calloc: the struct plus flash_len bytes of card, ~66 KiB for a game */
VmuCore *vmu_core_create(void);                        /* VMU_CORE_GAME_BYTES */
VmuCore *vmu_core_create_sized(uint32_t flash_len);
void     vmu_core_load_flash(VmuCore*, const uint8_t *img, size_t bytes);
void     vmu_core_reset(VmuCore*);
void     vmu_core_set_datetime(VmuCore*, int y, int mo, int d, int h, int mi, int s);
void     vmu_core_set_buttons(VmuCore*, unsigned bits);   /* VMU_BTN_* */
void     vmu_core_run(VmuCore*, uint32_t microseconds);
int      vmu_core_pixel(const VmuCore*, int x, int y);    /* 48x32, 1 = dark */
void     vmu_core_lcd(const VmuCore*, uint8_t out[32][48]);
unsigned vmu_core_icons(const VmuCore*);
int      vmu_core_screen_on(const VmuCore*);
int      vmu_core_tone(const VmuCore*, unsigned *period, unsigned *inv_pulse);
uint8_t *vmu_core_flash_mut(VmuCore*);                   /* read a .VMS here */
const uint8_t *vmu_core_flash(const VmuCore*);            /* flash_len bytes */
uint32_t vmu_core_flash_len(const VmuCore*);
int      vmu_core_bios_exit(const VmuCore*);
```

`vmu_core_load_flash()` takes any length; a short image is zero-padded, and for
a game the `.VMS` bytes belong at block 0, so a bare `.VMS` loads directly. See
"`.VMS` files vs card images" above.

## What the app does

```sh
/ext/apps_data/vmu/         <- put .vms games here (the app makes the folder)
```

1. Launch **VMZero** from the Archive. It opens on a menu:

   ```
   hold Back to exit game
   > Select a game...       (opens the picker)
     Exit
   ```

   The header is the one screen a player sees *before* starting a game, so it
   is where the 5 s Back hold gets taught; a game is otherwise entered with a
   single tap and the gesture would never be discovered. A failed load puts
   its reason there instead.

2. The picker is the native file browser, filtered to `.vms`. If dialogs are
   unavailable (the FAP Studio simulator's bridge, or a bare device) the app
   falls back to the first `.vms` in that folder. **Back** returns to the menu.
3. The game is read straight into the core's own 64 KiB flash allocation --
   no second buffer, no card image.
4. It runs at 60 Hz; the 48x32 LCD is drawn 2x and centred (96x64).
5. **Back held for 5 s** stops the game and returns to the menu, which now
   offers to resume it:

   ```
   tetris.vms
   > Resume
     Switch game...
     Exit
   ```

6. **Back** on the menu leaves the app.

Why the two Back gestures differ: during play Back *is* the VMU's A, so a tap
has to belong to the game and a long hold cannot be mistaken for one. On the
menu Back is not a game input, so a plain tap leaves immediately.

Buttons: D-pad -> VMU D-pad, **Back** -> VMU **A**, **OK** -> VMU **B**. A is
the play button, so it goes on Back, which sits at the edge of the case; OK is
in the middle of the d-pad and awkward to press while steering. The VMU's MODE
and SLEEP are still unmapped.

### The one change to the vendored core

`vmu_core.c` is upstream except that the flash is no longer a 128 KiB array
inside the struct:

- it is a `uint8_t *flash` + `uint32_t flash_len`, allocated in the same block
  as the struct (`vmu_core_create_sized()`), and
- **every** flash read and write goes through `flash_byte()`/`flash_put()`,
  which return zero / drop the write past `flash_len`.

The second point is not cosmetic: `FM_VRF_EX` and `FM_PRD_EX` index the flash
with a 17-bit address, so before the bounds check a trimmed card was a real
heap overflow (AddressSanitizer caught it on Shenmue). `vmu_core_create()` is
`vmu_core_create_sized(VMU_CORE_GAME_BYTES)`, so the default is a 64 KiB game
area.

## Driving the device from the agent (MCP)

`uv sync` installs `flipper-zero-mcp`, which exposes screenshot/navigation tools
over USB serial. Its press tools send only `input send <key> short`, and the
firmware's GUI discards a bare `Short` that is not preceded by a `Press` for the
same key (`gui_input()`, "non-complementary input"). Every injected press is
therefore a silent no-op.

`just patch-mcp` rewrites the installed package's gesture helpers to emit the
full `Press` → `Short`/`Long` → `Release` triple. It is idempotent, so re-run it
after any `uv sync` that reinstalls the package. See
`tools/bug-input-injection.md` for the upstream report.

## Verifying

`tools/` holds host-side checks that do not need a Flipper:

```sh
just upstream     # clone PSP2DC into scratch/upstream (once)
just check        # every game: trimmed load path vs a full 128 KiB card
                  # image, then the same games under AddressSanitizer
```

Both pass on all 126 games in `vmu_pack/`. `tools/frame.c` prints a hash of the
picture after N seconds, so the two load paths can be compared exactly;
`tools/mkcard.py` formats a blank card for the comparison.

## `.VMS` files vs card images

Two different things, often conflated:

- **Bare `.VMS`** — just the game's bytes (3.5 KiB for Bounce). This is what you
  download and what we want to load.
- **Card image** — all 128 KiB of VMU flash: the game at block 0, a directory
  entry naming it, a FAT chaining its blocks, the root block, plus ~119 KiB of
  erased 0xFF.

For a *game*, the `.VMS` **is** the first N bytes of a card image — verified
byte for byte:

```
Bounce.vms          :   3584 bytes
card image          : 131072 bytes
card[:3584] == vms  : True
```

So no card needs building to run a game: `memcpy(flash, vms, size)` puts the
code exactly where the CPU starts. Card layout (`cardfs_*`, upstream's
`card-add-game.py`) is only needed for the *extras* — telling a game from a
save, multi-save cards, repairing saves.

Measured on `vmu_pack/` (126 games, 8 s each, no input):

| | |
| --- | --- |
| Bare `.VMS` vs 128 KiB card image | **123/126 identical** (hash of the whole framebuffer, icons, instruction count) |
| Games that never touch flash above their own blocks | **121/126** |
| Games that touch the save/system area (blocks 241–254) | 4 (Shenmue, Nanwaka, MarvelVsCapcom2, TrickStyleJr) |
| Games that read past their own file end | 5 (PopNVM 1–3 ×277 reads, ChaoAdventure2 ×2, Shenmue ×32) |

The 3 that differ from a card image are the PopNVM volumes, which *read* past
their file end; they still render identically when the buffer is zero-filled.

## Memory: a fixed 64 KiB game area (design B)

The VMU's flash is a fixed 128 KiB, so "allocate a template and load the `.VMS`
into it" works — the only question is **how big a template**.

The answer comes from the emulated BIOS itself. `bios_write_flash()` refuses
any write past the game's own blocks:

```c
int last = game_blocks(c) - 1;            /* from the card directory */
if (bank || last <= 0 || last >= 128 || (int)hi > last * 2 + 1) {
    write_data(c, ACC, 0xff);             /* refused */
    return;
}
```

Games therefore **cannot save outside their own file**. Measured: Shenmue's
writes land in blocks 24–40 (bytes 12–20 KiB) of its own 50-block file;
TrickStyleJr writes 128 bytes just past its 7-block file; MarvelVsCapcom2 and
Nanwaka make no persistent change at all. Nothing writes into the card's
save/system area (blocks 241–254) on `vmu_pack/`.

So a **fixed 64 KiB game area** (the BIOS's own maximum game size, 128 blocks)
is both the cheapest and the most faithful choice:

| Configuration | `VmuCore` |
| --- | --- |
| Stock (128 KiB flash inline) | 129.6 KiB |
| **Fixed 64 KiB game area** | **65.6 KiB** |
| Trimmed to the `.VMS` size (3.5–64 KiB) | 5.1–65.6 KiB |

Verified: with a 64 KiB template, **all 126 games produce a framebuffer/icon/
instruction-count identical to the full 128 KiB card image** — including the
three PopNVM volumes that read past their file end (they read erased flash,
which the zero-filled template supplies) and Shenmue, the only game that
actually writes.

That leaves ~126 KiB of the Flipper's RAM for furi, the GUI and the canvas,
versus ~62 KiB for the stock core.

### Keeping saves possible

Nothing about this forbids save persistence. The flash image is just memory:

- `vmu_core_flash()` already exposes it, so a save is "diff the game area and
  write the changed 512-byte blocks next to the `.VMS`" (`game.vms` →
  `game.sav`). No card filesystem needed.
- If a game ever needs more than its own blocks (none in `vmu_pack/` does),
  `flash_len` can be raised for that game at load time — it is a parameter of
  `vmu_core_create_sized()`, not a compile-time constant.

## Choosing a file natively

The FAP manifest has **no file-association field** (checked against
`documentation/AppManifests.md` in firmware `dev`: `fap_*` covers version, icon,
libs, category, description, author, weburl, icon_assets, extbuild,
private_libs, file_assets — nothing for extensions). So "double-click a `.VMS`
in the Archive and have it launch us" is not available to an external app.

The native options that *are* supported — **and what the app uses**:

- `dialogs_file_browser_show()` + `dialog_file_browser_set_basic_options()`
  with `"vms"` — the standard, native file browser, no custom UI code. The app
  starts it in `/ext/apps_data/vmu`. If dialogs are unavailable (the simulator's
  bridge) it falls back to the first `.vms` in that folder.
- The `file_browser` **view module** (one of the documented view modules), if we
  want it embedded in a scene alongside our own views.
- A `.fap` dropped in `/ext/apps/…` shows in the Archive with the native
  "Open" action, which calls `vmzero_app(NULL)`; a chosen path can be
  remembered in the app's `.settings` file so the second launch starts the
  last game directly.

## Memory notes

- `sizeof(VmuCore)` is **1,680 B** plus the flash; the app allocates 64 KiB of
  flash, so the emulator is one 65.6 KiB heap block, never on the stack.
- The app's own static RAM is one 768-byte XBM (`src/vmu_screen.c`), kept out
  of the stack because the draw callback runs there.
- Frame pacing follows upstream: VMU time is the real elapsed time since the
  last frame, clamped to 50 ms, so a stall does not become game time. There is
  no PAL/NTSC choice to make — the VMU has no video output and runs off its
  own crystal.
