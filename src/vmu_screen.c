/*
 * The VMU's screen, drawn to the Flipper's canvas.
 *
 * The VMU LCD is 48x32. The Flipper is 128x64, so 2x is the largest integer
 * scale that fits vertically (32 * 2 = 64) and it leaves 16px margins
 * horizontally (48 * 2 = 96).
 *
 * Composition is split from drawing so the emulator thread can render into a
 * small buffer and the GUI thread only blits it: the GUI thread must never
 * walk a VmuCore that another thread is running.
 *
 * vmu_core_pixel() is already in the VMU's own orientation, so the picture is
 * drawn as-is. (PSP2DC's game_lcd() reverses both axes, but that produces the
 * Dreamcast's wire format for sending a picture back, not a viewable image.)
 */
#include "vmu_screen.h"

#include <furi.h>
#include <stdio.h>
#include <string.h>

#define VMU_W 48
#define VMU_H 32
#define SCALE 2

void vmu_screen_render(const VmuCore* core, uint8_t* out, bool* on) {
    furi_assert(core);
    furi_assert(out);

    memset(out, 0, VMU_FRAME_BYTES);
    *on = vmu_core_screen_on(core);
    if(!*on) return;

    for(int y = 0; y < VMU_H; y++) {
        for(int x = 0; x < VMU_W; x++) {
            if(!vmu_core_pixel(core, x, y)) continue;
            for(int dy = 0; dy < SCALE; dy++) {
                for(int dx = 0; dx < SCALE; dx++) {
                    int px = x * SCALE + dx, py = y * SCALE + dy;
                    out[py * VMU_FRAME_STRIDE + px / 8] |= 1u << (px & 7);
                }
            }
        }
    }
}

void vmu_screen_blit(Canvas* canvas, const uint8_t* image, bool on, const VmuStatus* status) {
    furi_assert(canvas);

    canvas_set_color(canvas, ColorWhite);
    canvas_draw_box(canvas, 0, 0, 128, 64);
    canvas_set_color(canvas, ColorBlack);

    if(!image) {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignBottom, "No game");
        if(status) {
            canvas_draw_str_aligned(canvas, 64, 40, AlignCenter, AlignTop, status->message);
        }
        return;
    }

    if(on) {
        canvas_draw_xbm(canvas, (128 - VMU_FRAME_W) / 2, 0, VMU_FRAME_W, VMU_FRAME_H, image);
    } else {
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 32, AlignCenter, AlignCenter, "SLEEP");
    }
}

void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status) {
    if(!core) {
        vmu_screen_blit(canvas, NULL, false, status);
        return;
    }
    /* The XBM must outlive this call, and the draw callback runs on the GUI
     * thread's stack, so keep it static. */
    static uint8_t image[VMU_FRAME_BYTES];
    bool on;

    vmu_screen_render(core, image, &on);
    vmu_screen_blit(canvas, image, on, status);
}
