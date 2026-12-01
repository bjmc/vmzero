#pragma once

#include <gui/canvas.h>

#include "vmu_core.h"

/*
 * What the on-screen overlays show. The VMU itself draws nothing but the
 * LCD; these are the Flipper's decorations.
 */
typedef struct {
    const char* title; /* the game's file name, top left */
    const char* message; /* shown when there is no game */
    unsigned fps; /* last second's frame rate */
} VmuStatus;

/* Draw the VMU's picture 2x, centred, with an optional overlay. core may be
 * NULL, in which case "No game" (and status->message) is shown. */
void vmu_screen_draw(Canvas* canvas, const VmuCore* core, const VmuStatus* status);
