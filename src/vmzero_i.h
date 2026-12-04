#pragma once

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <gui/view.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/file_browser.h>
#include <gui/modules/submenu.h>
#include <input/input.h>
#include <storage/storage.h>

#include "vmu_core.h"
#include "vmu_screen.h"
#include "vmu_splash.h"

/* How much card a game gets: the BIOS's own maximum game size (128 blocks),
 * which also holds every save the games in vmu_pack make -- the emulated BIOS
 * refuses writes outside a game's own blocks. */
#define VMU_FLASH_BYTES VMU_CORE_GAME_BYTES

/* VMU time per emulated frame.
 *
 * This is NOT a PAL/NTSC choice. The VMU is a standalone handheld with no
 * video output: it never saw a TV frame rate. Games run off the LC86K's own
 * ~6 MHz crystal (vmu_core's cycle_ns) and poll the LCD/timers themselves, so
 * any step works -- it only sets how much VMU time passes per host frame.
 *
 * Upstream's PSP front end does not use a fixed step at all: main.c passes
 * the real elapsed milliseconds, clamped to 50 ms:
 *
 *     ms = last_frame_us ? (t - last_frame_us) / 1000 : 16;
 *     if (ms > 50) ms = 50;          // (a stall is not VMU time)
 *
 * This is the *target* interval; the emulator paces itself against real time
 * so a slow frame stretches VMU time rather than speeding the game up. */
#define VMU_FRAME_US 16667u

/* A stall is not VMU time: upstream clamps the per-frame step to 50 ms. */
#define VMU_MAX_STEP_US 50000u

/* Ceiling on how often the picture is pushed to the panel.
 *
 * The core is stepped at VMU_FRAME_US (60 Hz) regardless; this only limits the
 * redraws. Every redraw ships the panel's whole 1 KiB framebuffer, so 60/s
 * would mean ~60 KiB/s, more than the display link can carry -- the surplus
 * shows as flicker rather than as extra frames. 20 Hz is smooth for these
 * games while leaving the link idle 2/3 of the time. Redraws are also skipped
 * entirely when the composed frame matches what is already on screen, so a
 * static picture costs nothing. */
#define VMU_DRAW_HZ     20u
#define VMU_DRAW_MIN_MS (1000u / VMU_DRAW_HZ)

/* How long Back must be held during play to reach the menu.
 *
 * The firmware's own Long fires at INPUT_LONG_PRESS_COUNTS * INPUT_PRESS_TICKS
 * = 2 * 150 ms, which is far too short: Back is the VMU's A, so a long A press
 * in a game is ordinary play, not a request for the menu. Five seconds is long
 * enough that no game's A-hold is mistaken for the gesture, and still short
 * enough that holding the key deliberately feels like an action rather than a
 * wait.
 *
 * This applies to play only. On the menu Back is not A, so a plain tap leaves
 * straight away (see VmuMenu). */
#define VMU_HOLD_BACK_MS 5000u

/* Games live here on the SD card; the browser starts here too. */
#define VMU_APPS_PATH "/ext/apps_data/vmu"
#define VMU_EXTENSION ".vms"

/* The four screens: the menu, the picker, the game, and the splash. The splash
 * is the one shown at launch; the rest are listed in the order the player meets
 * them, which is also the order their views are torn down. */
enum {
    VmuViewMenu,
    VmuViewBrowser,
    VmuViewEmulator,
    VmuViewSplash,
};

/* How long the splash takes to draw itself in.
 *
 * 0.7 s: long enough to read as an animation rather than a flicker, short enough
 * that it is not in the way of starting a game. Any press ends it early
 * regardless. */
#define VMU_SPLASH_US 700000u

/* Ceiling on how often the splash is pushed to the panel.
 *
 * The same reason as VMU_DRAW_HZ: a redraw ships the whole 1 KiB framebuffer,
 * and 60 a second is more than the link carries, so the surplus surfaces as
 * flicker rather than as extra frames. 24 fps is smooth for an animation this
 * short and stays under the ceiling the emulator already had to respect. */
#define VMU_SPLASH_HZ     24u
#define VMU_SPLASH_MIN_MS (1000u / VMU_SPLASH_HZ)

/* How many redraws the reveal is cut into.
 *
 * Derived from the frame period, not from VMU_SPLASH_US directly: the animation
 * lasts VMU_SPLASH_STEPS * VMU_SPLASH_MIN_MS, so taking the step count from the
 * period keeps the real duration and the intended one from drifting apart (16
 * steps of 41 ms is 656 ms, not the 700 ms VMU_SPLASH_US claims). Rounded up,
 * which puts the duration just over rather than just under. */
#define VMU_SPLASH_STEPS \
    ((VMU_SPLASH_US + (VMU_SPLASH_MIN_MS * 1000u) / 2) / (VMU_SPLASH_MIN_MS * 1000u))

/* How many frames the finished spiral is held for before the menu takes over.
 *
 * Separate from VMU_SPLASH_US because it buys something the drawing time cannot:
 * the last frame is the only one that shows the whole spiral, so without a hold
 * the complete logo is on screen for a single frame and the shape is never
 * actually seen -- the eye catches the animation stopping, not the drawing.
 *
 * Counted in frames rather than milliseconds because that is the clock the
 * splash already runs on: at 24 fps, 2 frames is ~82 ms, which is as close to
 * "about a tenth of a second" as this rate can get without new machinery. */
#define VMU_SPLASH_HOLD_FRAMES 2u

/* The splash must not try to redraw faster than the tick, or it would advance
 * on ticks that arrive unevenly relative to its own clock and stutter. */
_Static_assert(
    VMU_SPLASH_MIN_MS >= VMU_FRAME_US / 1000u,
    "VMU_SPLASH_HZ must not exceed the tick rate");
_Static_assert(VMU_SPLASH_STEPS > 1, "the splash needs at least two frames");
_Static_assert(VMU_SPLASH_HOLD_FRAMES > 0, "the held frame is the whole point");

/* The menu's options. The indices are the same in both menus -- there is one
 * menu view, refilled for the state it is shown in -- so a callback can switch
 * on the index without knowing which menu it came from.
 *
 * The first option always resumes or picks, so OK means "play" on both. */
enum {
    VmuMenuPlay, /* resume the loaded game, or pick one if none is loaded */
    VmuMenuOther, /* pick a different game; only while a game is loaded */
    VmuMenuExit,
};

/* Sent through the dispatcher from the GUI thread, handled on the GUI
 * thread by the dispatcher's own callbacks. */
enum {
    VmuEventExit,
};

typedef struct {
    Gui* gui;
    ViewDispatcher* dispatcher;
    Storage* storage;

    /* The picker. It writes the chosen path here, then calls our callback,
     * which only sets a flag: the run loop does the reading. */
    FileBrowser* browser;
    FuriString* browser_path;

    /* The menu, and the view it lives in. One view for both menus: with no game
     * loaded it offers "select a game" and "exit", and with a game loaded it
     * offers "resume", "select a different game" and "exit". Which one is
     * showing is `has_game`, so the two cannot drift apart. */
    Submenu* menu;
    View* menu_view;

    /* The game screen. */
    View* emulator_view;

    /* The splash. It shows on launch and is gone for good after one press or
     * when it finishes; `splash_done` means "never show it again", so the
     * launch tick cannot restart it. `splash_step` is how far the spiral has
     * been revealed -- a count, not a time, so the same code draws every frame
     * whatever the tick rate. */
    View* splash_view;
    bool splash_done;
    uint32_t splash_step;
    uint32_t splash_next_ms; /* when the next frame is due, paced at VMU_SPLASH_HZ */
    uint32_t splash_hold; /* frames left to show the finished spiral */

    /* The core, and the picture of it the draw callback blits. Both are only
     * touched from the GUI thread (the run loop and the draw callback are the
     * same thread), so there is no lock to get wrong. */
    VmuCore* core;
    VmuStatus status;

    /* Two composed pictures, because composing and blitting are on different
     * threads: the app thread writes the back buffer and then publishes it by
     * flipping the index, so the GUI thread's draw always reads a frame that
     * was finished before the flip. A single buffer let the GUI thread catch it
     * half-overwritten, which showed up as streaked/refresh lines on screen. */
    uint8_t frames[2][VMU_FRAME_BYTES];
    uint8_t back; /* buffer the app thread composes into */
    uint8_t front; /* buffer the GUI thread blits (published) */
    bool frame_on;

    /* Pacing. The panel is not a video display: it holds 1 KiB of framebuffer
     * and every redraw ships the whole thing, so asking for one per VMU frame
     * (60/s) costs ~60 KiB/s of display traffic the link cannot sustain, and
     * it shows as flicker. Worse, a static screen (a "Game Over") is redrawn
     * over and over for pixels that did not change. So the core still steps at
     * 60 Hz, but the picture is only pushed when it differs, and never faster
     * than VMU_DRAW_HZ. */
    uint32_t drawn_at_ms; /* when the panel was last pushed, for the pacing */
    uint8_t shown[VMU_FRAME_BYTES]; /* what is currently on the panel */
    bool shown_valid;

    /* The VMU's own sleep: the game halted the CPU (PCON bit 0) and is waiting
     * for a button. A real VMU goes dark and the card's battery saving is the
     * whole point of it, so the panel is blanked and the backlight turned off
     * rather than kept lit on a stale picture. Released -- the CPU resumes and
     * the picture comes back -- as soon as any button is pressed, which is how
     * the hardware wakes too. */
    bool asleep;

    /* Two states, because "no game" and "paused" are the same screen now: the
     * menu, whose contents depend on whether a game is loaded.
     *
     *   !running           menu    -- `has_game` picks which menu
     *    running           playing -- emulator stepping
     */
    bool running;
    bool in_browser; /* the picker is the front view; suppress the hold gesture */

    /* Back is the emulator's own button during play, not a host shortcut: a tap
     * is the VMU's A. Holding it (VMU_HOLD_BACK_MS) is then the only way to
     * reach the menu. On the menu itself Back is the host's, and leaves on a
     * plain tap. */
    uint32_t back_held_us;
    bool hold_fired; /* this hold already moved up a level; wait for the release */
    /* Only one exit request may ever be in flight. The hold fires once per
     * press, but nothing drains the dispatcher's 16-deep event queue after
     * stop, so a second request could block forever on a full queue. */
    bool exit_sent;

    char path[128];
    bool has_game;
    bool load_pending; /* a chosen file still has to be read into the core */
    char message[96]; /* explains a failed load, under the menu's header */
} VmuApp;

int32_t vmzero_app(void* p);
