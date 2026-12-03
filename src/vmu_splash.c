#include "vmu_splash.h"

/* The launch animation: the VMZero spiral, traced out from the centre.
 *
 * The shape is a circular Archimedean spiral fitted to the project's logo: 2.73
 * turns, pitch 9.44 px, and a 3 px stroke, which is the logo's stroke-to-pitch
 * ratio, so it keeps its weight. It is not a per-pixel copy -- the logo is 2D
 * and slightly lopsided -- but it has the same proportions and the same rounded
 * openings at both ends.
 *
 * Points, not an 8-way encoded path: neighbouring points are 2-3 px apart, so an
 * 8-direction step list has almost nothing but (1,1) and (1,0), and the rings
 * come out visibly polygonal. canvas_draw_line does arbitrary slopes, so 105
 * points (210 bytes) buy smooth curves for very little more space than the
 * encoded form's 69. */
static const int8_t vmu_spiral_points[] = {
    1,2, -3,3, -5,1, -5,-2, -5,-5, -3,-7, 0,-8, 3,-8, 5,-7, 7,-5, 9,-3, 10,-1,
    10,2, 10,5, 9,7, 7,9, 5,11, 2,12, 0,12, -3,12, -5,12, -8,11, -10,9, -12,7,
    -13,5, -14,3, -15,0, -15,-3, -14,-5, -14,-8, -12,-10, -11,-12, -9,-14, -6,-15, -4,-16, -2,-17,
    1,-17, 4,-17, 6,-16, 9,-16, 11,-14, 13,-13, 15,-11, 17,-9, 18,-6, 19,-4, 19,-1, 20,1,
    19,4, 19,6, 18,9, 17,11, 16,13, 14,15, 12,17, 10,19, 8,20, 5,21, 3,21, 0,22,
    -3,22, -5,22, -8,21, -10,20, -13,19, -15,17, -17,16, -19,14, -20,12, -22,10, -23,7, -23,5,
    -24,2, -24,0, -24,-3, -24,-6, -23,-8, -22,-11, -21,-13, -20,-15, -18,-17, -17,-19, -15,-21, -13,-23,
    -10,-24, -8,-25, -5,-26, -3,-26, 0,-27, 2,-27, 5,-26, 7,-26, 10,-25, 12,-24, 15,-23, 17,-22,
    19,-20, 21,-18, 23,-16, 24,-14, 26,-12, 27,-10, 28,-7, 28,-5, 29,-3,
};

#define VMU_SPIRAL_CX 64
#define VMU_SPIRAL_CY 32

/* The brush is a 3x3 disc, corners omitted. At 1 px the drawing read as a
 * hairline; 3 px matches the logo's stroke weight at this scale, and the ~5 px
 * left between turns keeps the rings distinct instead of merging into a disc. */
static void vmu_spiral_dot(Canvas* canvas, int x, int y) {
    canvas_draw_line(canvas, x + 1, y, x - 1, y);
    canvas_draw_dot(canvas, x, y + 1);
    canvas_draw_dot(canvas, x, y - 1);
}

void vmu_splash_draw(Canvas* canvas, uint32_t step, uint32_t steps) {
    if(steps == 0 || step == 0) return;
    if(step > steps) step = steps;

    canvas_set_color(canvas, ColorBlack);

    /* Reveal by drawing a longer prefix of the same polyline, not by drawing a
     * shorter spiral. The two look different: a shorter spiral puts its last
     * point somewhere new each frame, so the line appears to swing around,
     * whereas a prefix ends where the curve actually goes and the pen looks
     * like it is tracing the path. */
    size_t points = sizeof(vmu_spiral_points) / (2 * sizeof(int8_t));
    size_t shown = (size_t)((uint64_t)step * (points - 1) / steps);
    if(shown == 0) return;

    int x_prev = VMU_SPIRAL_CX + vmu_spiral_points[0];
    int y_prev = VMU_SPIRAL_CY + vmu_spiral_points[1];
    vmu_spiral_dot(canvas, x_prev, y_prev);
    for(size_t i = 0; i < shown; i++) {
        int x = VMU_SPIRAL_CX + vmu_spiral_points[2 * (i + 1)];
        int y = VMU_SPIRAL_CY + vmu_spiral_points[2 * (i + 1) + 1];
        /* Stroke by drawing the segment at the brush offsets. A line shifted by
         * one pixel is a full round cap, which is what keeps the joins from
         * showing notches at this thickness. */
        canvas_draw_line(canvas, x_prev, y_prev, x, y);
        canvas_draw_line(canvas, x_prev, y_prev - 1, x, y - 1);
        canvas_draw_line(canvas, x_prev, y_prev + 1, x, y + 1);
        x_prev = x;
        y_prev = y;
    }
}
