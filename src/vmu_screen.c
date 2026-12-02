/*
 * The VMU's screen, drawn to the Flipper's canvas.
 *
 * The VMU LCD is 48x32. The Flipper is 128x64, so 2x is the largest integer
 * scale that fits vertically (32 * 2 = 64) and it leaves 16px margins
 * horizontally (48 * 2 = 96).
 *
 * Composition is split from drawing because they run on different threads: the
 * app thread steps the core and composes a frame (vmu_screen_render), and the
 * GUI thread's draw callback only blits those bytes (vmu_screen_blit). The GUI
 * thread must never walk a VmuCore that the app thread is running.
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

    char line[40];

    canvas_set_color(canvas, ColorWhite);
    canvas_draw_box(canvas, 0, 0, 128, 64);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);

    if(!image) {
        canvas_draw_str_aligned(canvas, 64, 26, AlignCenter, AlignBottom, "No game");
        if(status) {
            canvas_draw_str_aligned(canvas, 64, 38, AlignCenter, AlignTop, status->message);
        }
        return;
    }

    if(!on) {
        canvas_draw_str_aligned(canvas, 64, 32, AlignCenter, AlignCenter, "SLEEP");
        return;
    }

    /* The game put the VMU to sleep: the panel is dark, as on the hardware.
     * Deliberately no text here -- the point of the sleep is a dark screen,
     * and the backlight is off too, so anything drawn would be unreadable. */
    if(status && status->asleep) return;

    canvas_draw_xbm(canvas, (128 - VMU_FRAME_W) / 2, 0, VMU_FRAME_W, VMU_FRAME_H, image);

    /* A paused game is fully covered by the pause panel: it names the game and
     * both ways out, and hides the frozen picture, which looks like a stall. */
    if(status && status->paused) {
        canvas_set_color(canvas, ColorWhite);
        canvas_draw_box(canvas, 0, 0, 128, 64);
        canvas_set_color(canvas, ColorBlack);

        canvas_draw_str_aligned(
            canvas, 64, 10, AlignCenter, AlignTop, status->title ? status->title : "Paused");
        snprintf(line, sizeof(line), "fps %u", status->fps);
        canvas_draw_str_aligned(canvas, 64, 21, AlignCenter, AlignTop, line);
        snprintf(line, sizeof(line), "OK: play  Hold Back: menu");
        canvas_draw_str_aligned(canvas, 64, 54, AlignCenter, AlignTop, line);
        return;
    }

    /* Playing: the game gets the whole 96x64. A title here would have to be
     * drawn ON the picture, and canvas text is not transparent -- it writes
     * every pixel of each glyph cell, background included, so a per-frame
     * title box punched through the bottom of the image and flickered. */
}

/* Draw straight from a core. Callers must own the core: rendering happens
 * here, so this is NOT safe from a draw callback (which runs on the GUI thread)
 * while another thread may be stepping the core. It exists for the host-side
 * checks and for setup code that runs before the emulator starts. */
void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status) {
    if(!core) {
        vmu_screen_blit(canvas, NULL, false, status);
        return;
    }
    uint8_t image[VMU_FRAME_BYTES];
    bool on;

    vmu_screen_render(core, image, &on);
    vmu_screen_blit(canvas, image, on, status);
}
