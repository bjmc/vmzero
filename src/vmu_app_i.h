#pragma once

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <gui/view_port.h>
#include <input/input.h>
#include <dialogs/dialogs.h>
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
 * any fixed step works -- it only sets how much VMU time passes per host
 * frame.
 *
 * Upstream's PSP front end does not use a fixed step at all: main.c passes
 * the real elapsed milliseconds, clamped to 50 ms:
 *
 *     ms = last_frame_us ? (t - last_frame_us) / 1000 : 16;
 *     if (ms > 50) ms = 50;          // (a stall is not VMU time)
 *
 * A fixed 1/60 s matches that (~17 ms) and is simpler to pace on a 1 ms
 * tick. */
#define VMU_FRAME_US 16667u

/* A stall is not VMU time: upstream clamps the per-frame step to 50 ms. */
#define VMU_MAX_STEP_US 50000u

/* Games live here on the SD card; the file browser starts here too. */
#define VMU_APPS_PATH "/ext/apps_data/vmu"
#define VMU_EXTENSION ".vms"

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    Storage* storage;

    VmuCore* core;
    VmuStatus status;

    char path[128];
    bool has_game;
    bool running; /* cleared to leave the emulator */
    char message[96];
} VmuApp;

int32_t vmu_emulator_app(void* p);
