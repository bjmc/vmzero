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

/* The letterbox margins, either side of the 96px-wide picture. */
#define VMU_SIDE_W (128 - VMU_FRAME_W) / 2

/*
 * Each letterbox sidebar, filled with a 25% dither rather than left white.
 *
 * Several games draw a play field whose edge is a thin dark line on a dark
 * background, and against a white margin that edge simply disappears: the eye
 * reads the bright white as "nothing here" and the boundary of the play area is
 * lost. A light-grey dither reads as a distinct, static surface instead -- flat
 * enough not to compete with the game, but unmistakably outside it.
 *
 * 25%, not 50%: a half-dark sidebar is visually heavy either side of a dim
 * picture and pulls the eye away from the game. A quarter is clearly a surface
 * while staying in the background.
 *
 * The tile is VMU_SIDE_W x 64: the full height, because the pattern has to stay
 * in phase from row to row, and the full width of one sidebar because the two
 * are identical. If the margins were not symmetric the right sidebar would need
 * its own tile -- an odd offset shifts the pattern's phase, which is why this is
 * generated rather than drawn as two copies of one narrow strip.
 *
 * The pattern is a 4x4 cell with one lit pixel per row, staggered so that every
 * row and every column holds exactly one. That is what keeps the density even:
 * a regular 4px grid would instead read as visible lines, and the eye is quick
 * to pick out a repeating stripe. 1px features also stay finer than the game's,
 * since the picture beside it is 2x and every game pixel is a 2x2 block -- so
 * the sidebars can never be mistaken for part of the picture.
 *
 * LSB-first within each byte, as canvas_draw_xbm() expects.
 */
static const uint8_t vmu_margin_tile[] = {
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
    0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88, 0x11, 0x11, 0x44, 0x44, 0x22, 0x22, 0x88, 0x88,
};
_Static_assert(
    sizeof(vmu_margin_tile) == (VMU_SIDE_W / 8) * VMU_FRAME_H,
    "margin tile must be exactly one sidebar at one byte per 8 pixels");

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
    furi_assert(image);

    canvas_set_color(canvas, ColorWhite);
    canvas_draw_box(canvas, 0, 0, 128, 64);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);

    /* The VMU's own switch is off: the panel is dark and says so, because a
     * blank screen with the app still running would read as a freeze. */
    if(!on) {
        canvas_draw_str_aligned(canvas, 64, 32, AlignCenter, AlignCenter, "SLEEP");
        return;
    }

    /* The game put the VMU to sleep: the panel is dark, as on the hardware.
     * Deliberately no text here -- the point of the sleep is a dark screen,
     * and the backlight is off too, so anything drawn would be unreadable. */
    if(status && status->asleep) return;

    /* Margins are skipped while asleep, along with the picture: a sleeping game
     * is a dark panel, and a bright dither around a blank LCD would look like a
     * failed redraw rather than a sleeping VMU.
     *
     * They live here, in the blit, rather than in vmu_screen_render(): the
     * sidebars are a Flipper decoration, so the composed frame stays exactly the
     * VMU's own 96x64 picture and nothing about the LCD's contents depends on
     * how the host chooses to frame it. */
    if(!(status && status->asleep)) {
        canvas_draw_xbm(canvas, 0, 0, VMU_SIDE_W, VMU_FRAME_H, vmu_margin_tile);
        canvas_draw_xbm(canvas, 128 - VMU_SIDE_W, 0, VMU_SIDE_W, VMU_FRAME_H, vmu_margin_tile);
    }

    canvas_draw_xbm(canvas, (128 - VMU_FRAME_W) / 2, 0, VMU_FRAME_W, VMU_FRAME_H, image);
}

/* Draw straight from a core. Callers must own the core: rendering happens
 * here, so this is NOT safe from a draw callback (which runs on the GUI thread)
 * while another thread may be stepping the core. It exists for the host-side
 * checks and for setup code that runs before the emulator starts. */
void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status) {
    furi_assert(core);
    uint8_t image[VMU_FRAME_BYTES];
    bool on;

    vmu_screen_render(core, image, &on);
    vmu_screen_blit(canvas, image, on, status);
}
