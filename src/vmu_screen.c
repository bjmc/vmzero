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
 * The letterbox sidebars, filled with a 45-degree hatch and mirrored about the
 * picture.
 *
 * Several games draw a play field whose boundary is a thin dark line on a dark
 * background, and against plain white that edge vanishes: the eye reads the
 * bright margin as "nothing here" and the play area's edge is lost.
 *
 * A filled texture rather than a border line. A rule on each side marks only the
 * two vertical edges, which reads as an incomplete frame -- and closing it would
 * mean a line above and below the picture, costing two of the 64 rows. At 48x32
 * scaled to 96x64 the play area is too small to give rows away for decoration,
 * so the sidebars carry the whole signal instead.
 *
 * The two sidebars are mirror images: "\" on the left, "/" on the right. Two
 * reasons. A single direction reads as a slant, and at the edge of vision a
 * slant suggests movement, so the margin appears to slide even when the game is
 * still; mirroring cancels that. It also makes the pair symmetric about the
 * picture, so the framing looks deliberate rather than like one texture that
 * happened to be tiled across the screen. A crosshatch was tried instead and
 * abandoned: crossing the directions makes the motifs read as polygons rather
 * than a hatch, and the obvious construction bands badly (see below).
 *
 * Each tile is a 4x4 cell with one lit pixel per row, walking one column per
 * row -- exactly 45 degrees. That stagger is what keeps it even: a vertical or
 * horizontal spacing of 4 would read as bleed lines and the eye catches those
 * immediately. Both tiles hold exactly 4 lit pixels on every row and 16 in every
 * column, so there is nothing to band, and both are 25% dense.
 *
 * Plain crosshatching does NOT work by comparison. Lighting every pixel where
 * (x+y)%4==0 or (x-y)%4==0 lands at 37.5% and the lit count alternates 8, 4, 8,
 * 4 down the rows, which bands visibly: the two families intersect, so the
 * crossings double up. The single diagonal has none of that.
 *
 * "Mirror" means reflected about the screen centre, x -> 127-x, not merely the
 * opposite slant. Reflecting one 16px sidebar onto the other inverts its
 * horizontal phase: the plain "/" version is not the reflection, it is offset by
 * one pixel, and the two sidebars visibly disagree. The right tile is therefore
 * generated as the exact horizontal reversal of the left, which at this width is
 * a different byte sequence -- hence two arrays rather than one. If the margins
 * were not symmetric the phase would need reworking as well.
 *
 * LSB-first within each byte, as canvas_draw_xbm() expects.
 */
static const uint8_t vmu_margin_left[] = {
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
    0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88, 0x11, 0x11, 0x22, 0x22, 0x44, 0x44, 0x88, 0x88,
};
static const uint8_t vmu_margin_right[] = {
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
    0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11, 0x88, 0x88, 0x44, 0x44, 0x22, 0x22, 0x11, 0x11,
};
_Static_assert(
    sizeof(vmu_margin_left) == (VMU_SIDE_W / 8) * VMU_FRAME_H,
    "left margin tile must be exactly one sidebar at one byte per 8 pixels");
_Static_assert(
    sizeof(vmu_margin_right) == (VMU_SIDE_W / 8) * VMU_FRAME_H,
    "right margin tile must be exactly one sidebar at one byte per 8 pixels");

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

    /* The sidebars are skipped while asleep, along with the picture: a sleeping
     * game is a dark panel, and a hatched margin around a blank LCD would look
     * like a failed redraw rather than a sleeping VMU.
     *
     * They are drawn here, in the blit, rather than composed into the frame: the
     * sidebars are a Flipper decoration, so the composed picture stays exactly
     * the VMU's own 96x64 output and nothing about the LCD's contents depends on
     * how the host chooses to frame it. */
    if(!(status && status->asleep)) {
        canvas_draw_xbm(canvas, 0, 0, VMU_SIDE_W, VMU_FRAME_H, vmu_margin_left);
        canvas_draw_xbm(canvas, 128 - VMU_SIDE_W, 0, VMU_SIDE_W, VMU_FRAME_H, vmu_margin_right);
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
