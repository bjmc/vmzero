#pragma once

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <gui/view.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/file_browser.h>
#include <input/input.h>
#include <storage/storage.h>

#include "vmu_core.h"
#include "vmu_screen.h"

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

/* How long Back must be held on the emulator to leave the app.
 *
 * The firmware's own Long fires at INPUT_LONG_PRESS_COUNTS * INPUT_PRESS_TICKS
 * = 2 * 150 ms, which is far too short to tell "the game is holding B" from
 * "the player wants the menu". One second separates the two comfortably, and
 * matches the hold the Flipper's own Power menu uses. */
#define VMU_HOLD_BACK_MS 1000u

/* Games live here on the SD card; the browser starts here too. */
#define VMU_APPS_PATH "/ext/apps_data/vmu"
#define VMU_EXTENSION ".vms"

/* The two screens: pick a game, then play it. */
enum {
    VmuViewBrowser,
    VmuViewEmulator,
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

    /* The browser writes the chosen path here, then calls our callback,
     * which only sets a flag: the run loop does the reading. */
    FileBrowser* browser;
    FuriString* browser_path;

    View* emulator_view;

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

    /* Three states over one view, so Welcome and Paused are the same screen:
     *
     *   has_game == false          welcome  -- no .vms chosen yet
     *   has_game && !running       paused   -- loaded, emulator stopped
     *   has_game &&  running       playing  -- emulator stepping
     */
    bool running;
    bool in_browser; /* the picker is the front view; suppress the hold gesture */

    /* Back is the emulator's own button, not a host shortcut: a tap is the
     * VMU's B, which games use. Holding it (VMU_HOLD_BACK_MS) is the only way
     * to reach the app's own controls. */
    uint32_t back_held_us;
    bool hold_fired; /* this hold already moved up a level; wait for the release */
    /* Only one exit request may ever be in flight. The hold fires once per
     * press, but nothing drains the dispatcher's 16-deep event queue after
     * stop, so a second request could block forever on a full queue. */
    bool exit_sent;

    char path[128];
    bool has_game;
    bool load_pending; /* a chosen file still has to be read into the core */
    bool no_games; /* the folder held no .vms, so the picker was skipped */
    char message[96];
} VmuApp;

int32_t vmu_emulator_app(void* p);
