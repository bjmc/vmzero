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
 *
 * There is no "paused" and no message here: paused and "no game" are both the
 * menu now, and the menu is its own view (see VmuMenu in vmzero_i.h). What is
 * left is only what the LCD itself can be.
 */
typedef struct {
    bool asleep; /* the game halted the CPU: blank the panel, like the hardware */
} VmuStatus;

/*
 * Compose the VMU's picture into an XBM, for drawing off the emulator thread.
 * `on` reports whether the VMU's screen is enabled.
 */
void vmu_screen_render(const VmuCore* core, uint8_t* out, bool* on);

/*
 * Draw a composed frame. This is the playing screen only: the LCD, centred,
 * with the letterbox margins dithered so the play area's edge is visible.
 * Deliberately no text -- canvas text is not transparent, so a title or a
 * message drawn over the picture would punch a hole in it.
 */
void vmu_screen_blit(Canvas* canvas, const uint8_t* image, bool on, const VmuStatus* status);

/* Draw straight from a core (used by the host-side checks, not by the app). */
void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status);
