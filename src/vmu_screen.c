/*
 * The VMU's screen, drawn to the Flipper's canvas.
 *
 * The VMU LCD is 48x32. The Flipper is 128x64, so 2x is the largest integer
 * scale that fits vertically (32 * 2 = 64) and it leaves 16px margins
 * horizontally (48 * 2 = 96).
 *
 * vmu_core_pixel() is already in the VMU's own orientation, so it is drawn
 * as-is. (PSP2DC's game_lcd() reverses both axes, but that produces the
 * Dreamcast's wire format for sending a picture back, not a viewable image.)
 */
#include "vmu_screen.h"

#include <furi.h>
#include <stdio.h>
#include <string.h>

#define VMU_W 48
#define VMU_H 32
#define SCALE 2
#define OUT_W (VMU_W * SCALE)
#define OUT_H (VMU_H * SCALE)

/* An XBM bitmap is row-major, 1 bit per pixel, LSB first in each byte. */
#define OUT_STRIDE (OUT_W / 8)

void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status) {
    furi_assert(canvas);

    canvas_set_color(canvas, ColorWhite);
    canvas_draw_box(canvas, 0, 0, 128, 64);
    canvas_set_color(canvas, ColorBlack);

    if(!core) {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignBottom, "No game");
        if(status) {
            canvas_draw_str_aligned(canvas, 64, 40, AlignCenter, AlignTop, status->message);
        }
        return;
    }

    if(vmu_core_screen_on(core)) {
        /* 96x64 at 1bpp: 768 bytes, static to keep it off the stack */
        static uint8_t image[OUT_H][OUT_STRIDE];
        memset(image, 0, sizeof(image));
        for(int y = 0; y < VMU_H; y++) {
            for(int x = 0; x < VMU_W; x++) {
                if(!vmu_core_pixel(core, x, y)) continue;
                for(int dy = 0; dy < SCALE; dy++) {
                    for(int dx = 0; dx < SCALE; dx++) {
                        int px = x * SCALE + dx, py = y * SCALE + dy;
                        image[py][px / 8] |= 1u << (px & 7);
                    }
                }
            }
        }
        canvas_draw_xbm(canvas, (128 - OUT_W) / 2, (64 - OUT_H) / 2, OUT_W, OUT_H, &image[0][0]);
    } else {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 32, AlignCenter, AlignCenter, "SLEEP");
    }

    if(status) {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 8, status->title);
        char line[16];
        snprintf(line, sizeof(line), "%ufps", (unsigned)status->fps);
        canvas_draw_str_aligned(canvas, 126, 8, AlignRight, AlignBottom, line);
    }
}
