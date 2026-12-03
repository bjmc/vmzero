#pragma once

#include <gui/gui.h>

/* Draw the launch splash: a spiral being traced out from the centre.
 *
 * `step` is how much of it to reveal, from 0 (blank) to `steps` (all of it).
 * The spiral is always the same polyline; only how far along it is drawn
 * changes, so consecutive frames join up and the line appears to grow from the
 * middle outwards rather than being redrawn shorter. */
void vmu_splash_draw(Canvas* canvas, uint32_t step, uint32_t steps);
