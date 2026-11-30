# vmzero — a VMU emulator for Flipper Zero

A minimal Sega VMU (Dreamcast memory card) emulator for the Flipper Zero,
built on the plain-C core from [`pleft/PSP2DC`](https://github.com/pleft/PSP2DC)
(`psp/app/vmu_core.c`, derived from libevmu). The goal is *playable*, not
cycle-accurate, inside the Flipper's tight RAM budget.

Status: **Phase 1** — scaffolding + core integration. The app builds and links
the emulator core; there is no rendering/input/loading yet.

## Layout

| Path | What it is |
| --- | --- |
| `src/vmu_core.c`, `src/vmu_core.h` | Vendored emulator core (unmodified upstream) |
| `src/cardfs.c`, `src/cardfs.h` | Vendored VMU filesystem (unmodified upstream, libc-only) |
| `src/vmu_emulator.c` | Flipper app entry point (`vmu_emulator_app`) |
| `application.fam` | FAP manifest; builds every `src/*.c` |
| `licenses/` | Upstream licences (PSP2DC MIT, libevmu MIT) |
| `images/` | Icon assets compiled into the FAP |
| `scratch/` | Local experiments, gitignored, wiped by `just clean` |
| `vmu_pack/` | Test `.vms`/`.vmi`/`.dci` files, gitignored (126 games, all ≤ 64 KiB) |

## Toolchain

Dependencies are managed with `uv` (see `pyproject.toml`); `ufbt` builds the FAP.

```sh
uv sync                     # install ufbt + the flipper MCP server
just build                  # build dist/vmu_emulator.fap
just launch                 # build, upload and start on a connected Flipper
just clean                  # wipe dist/ and scratch/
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
VmuCore *vmu_core_create(void);                       /* calloc's ~130 KiB */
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
const uint8_t *vmu_core_flash(const VmuCore*);            /* 128 KiB */
int      vmu_core_bios_exit(const VmuCore*);
```

`vmu_core_load_flash()` takes any length; a short image is zero-padded, and for
a game the `.VMS` bytes belong at block 0, so a bare `.VMS` loads directly. See
"`.VMS` files vs card images" above.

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

## Memory: trimmed flash (design B)

`VmuCore` is 129.6 KiB only because it inlines the whole 128 KiB flash. Moving
that out (pointer + length) and `calloc`ing one block makes the base struct
**1,680 bytes**:

| Configuration | `VmuCore` |
| --- | --- |
| Stock (128 KiB flash inline) | 129.6 KiB |
| Trimmed to the `.VMS` size | 1,680 B + file |
| — Bounce (3.5 KiB) | 5.1 KiB |
| — median game (15 KiB) | 16.6 KiB |
| — largest game (64 KiB) | 65.6 KiB |
| Fixed 64 KiB trim | 65.6 KiB |

That leaves 60–125 KiB for furi, the GUI and the canvas instead of ~62 KiB.

Trimming was validated against the stock core: for 123/126 games the trimmed
core produces **the same framebuffer hash, icon state and instruction count**.
PopNVM's three volumes differ only in the reads they take past the end of the
buffer (they read erased flash, which a trimmed buffer cannot supply).

**Recommended:** `flash_len = clamp(round_up(file_size, 512), 16 KiB, 64 KiB)`.
The floor covers games that poke at low flash; the 64 KiB cap is the BIOS's own
game-area limit, and only the handful of save-writing games lose their saves.

## Choosing a file natively

The FAP manifest has **no file-association field** (checked against
`documentation/AppManifests.md` in firmware `dev`: `fap_*` covers version, icon,
libs, category, description, author, weburl, icon_assets, extbuild,
private_libs, file_assets — nothing for extensions). So "double-click a `.VMS`
in the Archive and have it launch us" is not available to an external app.

The native options that *are* supported:

- `dialogs_file_browser_show()` + `dialog_file_browser_set_basic_options()`
  with `"vms"` — the standard, native file browser, no custom UI code.
- The `file_browser` **view module** (one of the documented view modules), if we
  want it embedded in a scene alongside our own views.
- A `.fap` dropped in `/ext/apps/…` shows in the Archive with the native
  "Open" action, which calls `vmu_emulator_app(NULL)`; a chosen path can be
  remembered in the app's `.settings` file so the second launch starts the
  last game directly.

## Memory notes

- `sizeof(VmuCore)` with the stock core is **≈130 KiB**; see the section above
  for the trimmed design. Either way it is a single `calloc` — heap, never
  stack.
