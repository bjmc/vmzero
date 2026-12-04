#include "vmu_splash.h"

/* The launch animation: the VMZero spiral, traced out from the centre.
 *
 * The shape is a circular Archimedean spiral fitted to the project's logo: 2.73
 * turns at the logo's own stroke-to-pitch ratio, so it keeps its weight. It is
 * not a per-pixel copy -- the logo is 2D and slightly lopsided -- but it has the
 * same proportions and the same round openings at both ends. */
static const int8_t vmu_spiral_points[] = {
    1,   2,   -2,  3,   -5,  1,   -5,  -2,  -4,  -4,  -3,  -6,  0,   -7,  2,   -7,  5,   -7,
    7,   -5,  8,   -3,  9,   -1,  9,   1,   9,   4,   8,   6,   7,   8,   5,   10,  3,   11,
    0,   12,  -2,  12,  -4,  11,  -7,  10,  -9,  9,   -11, 7,   -12, 5,   -13, 3,   -14, 1,
    -14, -2,  -14, -4,  -13, -6,  -12, -9,  -10, -11, -9,  -12, -7,  -14, -5,  -15, -2,  -16,
    0,   -16, 2,   -16, 5,   -16, 7,   -15, 9,   -14, 11,  -13, 13,  -11, 15,  -9,  16,  -7,
    17,  -5,  18,  -3,  18,  0,   18,  2,   18,  5,   17,  7,   16,  9,   15,  11,  14,  13,
    12,  15,  10,  17,  8,   18,  6,   19,  4,   20,  2,   20,  -1,  20,  -3,  20,  -6,  20,
    -8,  19,  -10, 18,  -12, 17,  -14, 16,  -16, 14,  -18, 13,  -19, 11,  -20, 8,   -21, 6,
    -22, 4,   -22, 2,   -23, -1,  -23, -3,  -22, -6,  -22, -8,  -21, -10, -20, -12, -19, -14,
    -17, -16, -15, -18, -14, -20, -12, -21, -9,  -22, -7,  -23, -5,  -24, -3,  -24, 0,   -25,
    2,   -25, 5,   -25, 7,   -24, 9,   -24, 12,  -23, 14,  -22, 16,  -20, 18,  -19, 19,  -17,
    21,  -15, 22,  -14, 24,  -11, 25,  -9,  26,  -7,  26,  -5,  27,  -2,
};

#define VMU_SPIRAL_CX 64
#define VMU_SPIRAL_CY 32

/* The brush, as a row of half-widths describing a disc of diameter
 * VMU_SPIRAL_STROKE.
 *
 * These numbers are radii, not diameters: a half-width of 2 paints 5 px, so
 * {2,3,3,2} was 7 px across in its widest rows, not the 4 px its comment
 * claimed. The table used to be written by hand alongside an unused
 * VMU_SPIRAL_STROKE macro, and the two drifted apart, which is why changing the
 * stroke width appeared to do nothing. It is generated from the diameter now
 * (tools/brush_table.py) instead of typed in.
 *
 * A disc, not parallel offset lines: shifting a segment *vertically* by one
 * pixel widens a horizontal part of the curve by the full amount but widens a
 * vertical part by nothing, so the apparent width varies as cos(angle) against
 * the vertical -- which reads as an ink pen, not as the logo's even stroke. A
 * disc has no preferred direction.
 *
 * The first and last rows are narrower, which is what rounds the ends; whole
 * pixels only, so the outline steps rather than curving smoothly at this size. */
#define VMU_SPIRAL_STROKE 4
static const int8_t vmu_brush[] = {1, 2, 2, 1};
#define VMU_BRUSH_ROWS ((int)(sizeof(vmu_brush) / sizeof(vmu_brush[0])))

_Static_assert(
    sizeof(vmu_brush) / sizeof(vmu_brush[0]) == VMU_SPIRAL_STROKE,
    "vmu_brush must have one row per pixel of VMU_SPIRAL_STROKE; regenerate it");

static void vmu_spiral_stamp(Canvas* canvas, int x, int y) {
    for(int row = 0; row < VMU_BRUSH_ROWS; row++) {
        int dy = row - (VMU_BRUSH_ROWS - 1) / 2;
        int half = vmu_brush[row];
        for(int dx = -half; dx <= half; dx++) {
            canvas_draw_dot(canvas, x + dx, y + dy);
        }
    }
}

void vmu_splash_draw(Canvas* canvas, uint32_t step, uint32_t steps) {
    if(steps == 0 || step == 0) return;
    if(step > steps) step = steps;

    canvas_set_color(canvas, ColorBlack);

    /* The name first, so the spiral is drawn over it if the two ever touch: the
     * spiral is the drawing and the text is the caption. Nothing overlaps at
     * present -- the text sits below the spiral's lowest point -- but drawing in
     * this order makes the intent explicit rather than accidental.
     *
     * Positioned from the font's own metrics instead of hard-coded rows: the
     * baseline is one descender height from the bottom of the panel, so the
     * glyphs stand on the corner rather than floating above it, and this keeps
     * working if the font or its metrics change. */
    canvas_set_font(canvas, FontPrimary);
    const CanvasFontParameters* font = canvas_get_font_params(canvas, FontPrimary);
    int baseline = 64 - 1 - font->descender;
    canvas_draw_str(canvas, 0, baseline, "VMZero");

    /* Reveal by drawing a longer prefix of the same polyline, not by drawing a
     * shorter spiral. The two look different: a shorter spiral puts its last
     * point somewhere new each frame, so the line appears to swing around,
     * whereas a prefix ends where the curve actually goes and the pen looks
     * like it is tracing the path. */
    size_t points = sizeof(vmu_spiral_points) / (2 * sizeof(int8_t));
    size_t shown = (size_t)((uint64_t)step * (points - 1) / steps);
    if(shown == 0) return;

    /* Stamp along each segment densely enough that the disc never skips a pixel:
     * the brush is 4 px tall, the sampling below puts at most one point per
     * pixel of travel, and neighbouring stamps in between are what fill the
     * gaps on the longer segments. */
    int x_prev = VMU_SPIRAL_CX + vmu_spiral_points[0];
    int y_prev = VMU_SPIRAL_CY + vmu_spiral_points[1];
    vmu_spiral_stamp(canvas, x_prev, y_prev);
    for(size_t i = 0; i < shown; i++) {
        int x = VMU_SPIRAL_CX + vmu_spiral_points[2 * (i + 1)];
        int y = VMU_SPIRAL_CY + vmu_spiral_points[2 * (i + 1) + 1];
        int dx = x - x_prev;
        int dy = y - y_prev;
        int n = (dx < 0 ? -dx : dx);
        if((dy < 0 ? -dy : dy) > n) n = dy < 0 ? -dy : dy;
        for(int k = 1; k <= n; k++) {
            vmu_spiral_stamp(canvas, x_prev + (dx * k) / n, y_prev + (dy * k) / n);
        }
        x_prev = x;
        y_prev = y;
    }
}
