#pragma once

#include <gui/canvas.h>

#include "vmu_core.h"

/* The VMU LCD, rendered 2x into a 96x64 1bpp XBM: 12 bytes a row, 64 rows. */
#define VMU_FRAME_W      96
#define VMU_FRAME_H      64
#define VMU_FRAME_STRIDE (VMU_FRAME_W / 8)
#define VMU_FRAME_BYTES  (VMU_FRAME_H * VMU_FRAME_STRIDE)

/*
 * What the screen's decorations show. The VMU itself draws nothing but the
 * LCD; these are the Flipper's.
 */
typedef struct {
    const char* title; /* the game's file name, top left */
    const char* message; /* shown when there is no game */
    bool paused; /* a game is loaded but the emulator is stopped */
    bool asleep; /* the game halted the CPU: blank the panel, like the hardware */
    unsigned fps;
} VmuStatus;

/*
 * Compose the VMU's picture into an XBM, for drawing off the emulator thread.
 * `on` reports whether the VMU's screen is enabled.
 */
void vmu_screen_render(const VmuCore* core, uint8_t* out, bool* on);

/* Draw a composed frame, centred, with an optional overlay. */
void vmu_screen_blit(Canvas* canvas, const uint8_t* image, bool on, const VmuStatus* status);

/* Draw straight from a core (used by the host-side checks and as a fallback). */
void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status);
