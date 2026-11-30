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

`vmu_core_load_flash()` wants a **whole 128 KiB card image** (a VMU filesystem
with the game at block 0) — not a raw `.VMS`. A shorter image is zero-padded.

## Memory: the flash array is the whole problem

`VmuCore` is a single `calloc` of **≈130 KiB** because it embeds the VMU's full
128 KiB flash (`uint8_t flash[VMU_CORE_FLASH_BYTES]`) plus ~2 KiB of CPU/RAM
state. That leaves only ~62 KiB of the Flipper's RAM for furi, the GUI, the
canvas and a ROM buffer.

The good news, measured over every game in `vmu_pack/`:

- The BIOS gives a game **one unbroken run from block 0, at most 128 blocks
  (64 KiB)** — upstream enforces this in `cardfs_add`. Every test game fits.
- So for single-game use the 64 KiB above the game is *mapped but
  unreachable*. It only has to hold a filesystem if we want multi-save cards.

Two designs follow, both small enough to be worth doing in Phase 2:

| Design | `VmuCore` | Notes |
| --- | --- | --- |
| **A. Full card** (current core) | ~130 KiB | Needs `cardfs_add` to lay a `.vms` into a 128 KiB card first; do **not** link `cardfs_import_vms`/`cardfs_copy`/`cardfs_defrag`, whose `static [100 KiB]` scratch buffers are real `.bss` (adds ~100 KiB). Only `cardfs.c`'s own statics are small (`CardFile there[200]` ≈ 8 KiB). |
| **B. Trimmed flash** (preferred) | 3–66 KiB | Optional `flash_bytes` in `VmuCore`: allocate `game_blocks * 512` instead of 128 KiB. Saves can live above it lazily (Design C's page cache) or not at all. |

Design C — *streaming* every `LDF`/`STF`/`FM_*` through Storage — keeps RAM
constant (~4 KiB) but makes each flash access an SD round-trip; with games
writing saves at 60 Hz that is slower than re-reading a card. **Start with B,
keep C as the escape hatch** if saves turn out to matter more than speed.

Either way the app never needs a *filesystem manager UI*: one `.VMS` chosen at
launch (file browser, or a file-association for `.vms`), loaded at block 0, and
the save either dropped on exit or written back as the same `.vms` file.
`cardfs.c` is then only the `.vms`-to-card translator — which is why it is
fine to vendor it whole now and let the linker drop what the app does not call.

## Memory notes

- `sizeof(VmuCore)` with the stock core is **≈130 KiB**; see the section above
  for the trimmed design. Either way it is a single `calloc` — heap, never
  stack.
