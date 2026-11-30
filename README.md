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
| `src/vmu_emulator.c` | Flipper app entry point (`vmu_emulator_app`) |
| `application.fam` | FAP manifest; builds every `src/*.c` |
| `licenses/` | Upstream licences (PSP2DC MIT, libevmu MIT) |
| `images/` | Icon assets compiled into the FAP |
| `scratch/` | Local experiments, gitignored, wiped by `just clean` |

## Toolchain

Dependencies are managed with `uv` (see `pyproject.toml`); `ufbt` builds the FAP.

```sh
uv sync                     # install ufbt + the flipper MCP server
just build                  # build dist/vmu_emulator.fap
just launch                 # build, upload and start on a connected Flipper
just clean                  # wipe dist/ and scratch/
```

Build artifacts land in `dist/`; the ufbt SDK cache lives in `~/.ufbt`.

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

## Memory notes

- `sizeof(VmuCore)` is **≈130 KiB** (128 KiB flash + RAM banks + state), and it
  is a single `calloc` — so it must live on the heap, never the stack.
- Only ~62 KiB of the Flipper's usable RAM would remain for furi, the GUI and
  the framebuffer. Phase 4 will need to shrink the flash array (e.g. stream the
  card image from SD instead of keeping it resident).
