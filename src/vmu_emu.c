/*
 * The app: a ViewDispatcher with the SDK's file browser and the emulator
 * screen, driven from the dispatcher's tick callback.
 *
 * TWO threads, and the split matters:
 *
 *  - view_dispatcher_run() pumps the dispatcher's event loop on the *app*
 *    thread (FuriEventLoop owns no thread of its own), so vmu_tick() -- and
 *    therefore vmu_core_run() -- runs there.
 *  - a View's draw callback is invoked by the GUI thread.
 *
 * So the app thread renders the VMU picture into a back buffer and the GUI thread
 * only blits those bytes. The core is never read while it is being stepped.
 * The tick is a real timer in the dispatcher's event loop, not the
 * low-priority "only if idle" tick, so it keeps its 60 Hz cadence.
 *
 * The file browser is the SDK's `file_browser` view module rather than a
 * modal `dialog_file_browser_show()`: a modal dialog blocks this thread
 * entirely, which froze the emulator and made Back unreachable.
 */
#include "vmu_app_i.h"

#include <furi_hal.h>
#include <string.h>

#define TAG "VmuEmu"

/* ---- the run loop ------------------------------------------------------- */

/* The Flipper's buttons are active low, with one exception: the firmware's
 * input service declares all of them `.inverted = true` and reads
 * `gpio ^ inverted` (applications/services/input/input.c) -- except OK, which
 * is `.inverted = false`. The OK pin idles at 0 and reads 1 while pressed, so
 * inverting it reports A as permanently held, which several games respond to
 * by waiting for release before they ever draw (Breakout, SpaceInvaders). */
static bool vmu_button_pressed(const GpioPin* pin) {
    return !furi_hal_gpio_read(pin);
}

static bool vmu_button_ok_pressed(void) {
    return furi_hal_gpio_read(&gpio_button_ok);
}

/* Back is the VMU's A and OK is its B.
 *
 * A is the button games are played with, and OK sits in the middle of the
 * d-pad: pressing it while steering means moving a thumb off the d-pad, which
 * is the wrong place for the primary button. Back is on the edge of the case
 * and falls under the left thumb.
 *
 * The host's own gesture stays on Back (holding it opens the menu), because
 * that is the Flipper's idiom and the gesture is a command to the emulator
 * rather than to the game. So Back is the host's while it is being held for
 * that gesture, and the game's A the rest of the time. OK is gated by nothing:
 * unhandled OK reaches no dispatcher behaviour, so the game may always see B. */
static unsigned vmu_buttons(const VmuApp* app) {
    unsigned bits = 0;
    if(vmu_button_pressed(&gpio_button_up)) bits |= VMU_BTN_UP;
    if(vmu_button_pressed(&gpio_button_down)) bits |= VMU_BTN_DOWN;
    if(vmu_button_pressed(&gpio_button_left)) bits |= VMU_BTN_LEFT;
    if(vmu_button_pressed(&gpio_button_right)) bits |= VMU_BTN_RIGHT;
    if(vmu_button_ok_pressed()) bits |= VMU_BTN_B;
    if(!app->hold_fired && vmu_button_pressed(&gpio_button_back)) bits |= VMU_BTN_A;
    return bits;
}

static bool vmu_load_game(VmuApp* app, const char* path);
static void vmu_publish(VmuApp* app, uint32_t now_ms);

/* Leaving a game -- paused, unloaded, or woken out of the VMU's sleep -- must
 * always restore the backlight: the sleep darkened it, and a dark Flipper with
 * a visible screen looks broken. */
static void vmu_leave_sleep(VmuApp* app) {
    if(!app->asleep) return;
    app->asleep = false;
    furi_hal_light_set(LightBacklight, 0xff);
    app->shown_valid = false; /* force a repaint of whatever comes next */
}

/* Back held for VMU_HOLD_BACK_MS moves up one level:
 *
 *   playing -> paused    (game stays loaded: OK resumes it)
 *   paused  -> welcome   (game unloaded)
 *   welcome -> exit
 *
 * Holding longer than that must not skip levels, so the hop happens once per
 * press and `hold_fired` blocks the rest until Back is released. */
static void vmu_hold_back(VmuApp* app) {
    vmu_leave_sleep(app);
    if(app->has_game && app->running) {
        app->running = false;
        app->status.paused = true;
    } else if(app->has_game) {
        app->running = false;
        app->status.paused = false;
        app->has_game = false;
        app->status.title = NULL;
        snprintf(app->message, sizeof(app->message), "OK: pick a .vms");
    } else if(!app->exit_sent) {
        /* Once only: view_dispatcher_send_custom_event() furi_checks the put,
         * and the queue is not drained after stop. */
        app->exit_sent = true;
        view_dispatcher_send_custom_event(app->dispatcher, VmuEventExit);
    }
    view_commit_model(app->emulator_view, true);
}

/* A file picked in the browser is read here, on this thread, between frames:
 * SD reads can take milliseconds. */
static void vmu_start_pending_load(VmuApp* app) {
    if(!app->load_pending) return;
    app->load_pending = false;
    vmu_leave_sleep(app);
    app->has_game = vmu_load_game(app, app->path);
    app->running = app->has_game;
    app->status.paused = false;
    /* vmu_load_game() explains a failure in app->message, and that text only
     * shows while there is no game -- so leave it exactly as it set it. A load
     * that worked must not inherit a stale error. */
    if(app->has_game) app->message[0] = '\0';
    view_commit_model(app->emulator_view, true);
}

/* Called by the dispatcher's event loop every VMU_FRAME_US. This is the whole
 * emulator: one frame of VMU time, and a redraw. */
static void vmu_tick(void* context) {
    VmuApp* app = context;

    vmu_start_pending_load(app);

    /* Watch the host's own gesture: Back held. This runs whether or not a game
     * is running, so the menu is reachable from a paused screen too.
     *
     * Not while the picker is in front: holding Back there is how you navigate
     * up, and the gesture would also swallow the game's A mid-press. A game is
     * never running while the picker is, so nothing is lost by skipping it.
     *
     * Back is the game's A during play, so the gesture has to take the key away
     * from the game while it is being held: `hold_fired` stops vmu_buttons()
     * reporting A, which is what keeps a long A press from being both a jump in
     * the game and a jump out of it. The A already reported on the frames before
     * the threshold stands, exactly as a real button held on the hardware would
     * until the host decides it was a gesture.
     *
     * Not while the game is asleep: the press that wakes it is the player asking
     * to play, so it must not also count towards the menu. Counting from the
     * next press is what keeps a long wake press from becoming a menu press. */
    if(!app->in_browser && !app->asleep && vmu_button_pressed(&gpio_button_back)) {
        app->back_held_us += VMU_FRAME_US;
        if(!app->hold_fired && app->back_held_us >= VMU_HOLD_BACK_MS * 1000u) {
            app->hold_fired = true;
            vmu_hold_back(app);
        }
    } else {
        app->back_held_us = 0;
        app->hold_fired = false;
    }

    if(!app->has_game || !app->running) return;

    /* Waking is the game's own business: a port interrupt clears HALT inside
     * vmu_core_run(), so simply running again with the buttons pressed is what
     * the hardware does. Checked before sleeping so a press that arrives on the
     * same tick is not swallowed. */
    unsigned buttons = vmu_buttons(app);
    if(app->asleep && buttons) vmu_leave_sleep(app);

    /* VMU time follows real time, clamped, as upstream's front end does: a
     * slow frame stretches VMU time rather than speeding the game up. */
    vmu_core_set_buttons(app->core, buttons);
    vmu_core_run(app->core, VMU_FRAME_US);

    /* The game halted the CPU and is waiting for a button. Stop stepping and
     * blank the panel: that is what the hardware does, and it is the point of
     * the sleep. Any button above wakes it. */
    if(!app->asleep && vmu_core_halted(app->core)) {
        app->asleep = true;
        /* Backlight off first, then blank the picture, so the panel is never
         * left lit on a cleared white frame. */
        furi_hal_light_set(LightBacklight, 0x00);
        /* Blank what is shown, not the game's last frame: vmu_compose() would
         * copy the live picture back into `shown`. */
        memset(app->shown, 0, VMU_FRAME_BYTES);
        app->shown_valid = true;
        app->frame_on = true;
        memset(app->frames[app->front], 0, VMU_FRAME_BYTES);
        view_commit_model(app->emulator_view, true);
        return;
    }
    if(app->asleep) return;

    vmu_publish(app, furi_get_tick());
}

/* Compose a frame on this thread -- the one that owns the core -- and push it
 * to the panel only if it is worth pushing.
 *
 * Two savings, both needed: the panel ships its whole 1 KiB framebuffer per
 * redraw, so frames are capped at VMU_DRAW_HZ, and a frame identical to what is
 * already displayed is dropped. The core still steps at 60 Hz either way; this
 * only governs what the display is asked to do. */
static void vmu_publish(VmuApp* app, uint32_t now_ms) {
    uint8_t* back = app->frames[app->back];

    vmu_screen_render(app->core, back, &app->frame_on);

    if(app->shown_valid && now_ms - app->drawn_at_ms < VMU_DRAW_MIN_MS) {
        return;
    }
    /* A static picture -- a paused game, a "Game Over" screen -- would
     * otherwise be retransmitted every frame for pixels that cannot change. */
    if(app->shown_valid && memcmp(back, app->shown, VMU_FRAME_BYTES) == 0) {
        return;
    }

    memcpy(app->shown, back, VMU_FRAME_BYTES);
    app->shown_valid = true;
    app->drawn_at_ms = now_ms;
    /* Publish by flipping: the GUI thread's draw only ever reads a frame that
     * was complete before the flip. A single buffer let the draw catch it
     * half-overwritten, which showed on screen as streaking.
     *
     * A View does not redraw on its own; view_dispatcher_add_view() installed
     * the update callback that turns this into a GUI redraw. */
    app->front = app->back;
    app->back ^= 1;
    view_commit_model(app->emulator_view, true);
}

/* Force the next publish through, ignoring both savings: needed when the
 * picture must change now (a game was loaded, paused or resumed). App thread
 * only, like the tick. */
static void vmu_compose(VmuApp* app) {
    if(app->has_game) {
        vmu_screen_render(app->core, app->frames[app->back], &app->frame_on);
        memcpy(app->shown, app->frames[app->back], VMU_FRAME_BYTES);
        app->shown_valid = true;
        app->drawn_at_ms = furi_get_tick();
        app->front = app->back;
        app->back ^= 1;
    } else {
        app->frame_on = false;
        app->shown_valid = false;
    }
}

/* Pause, resume or load: all three land on the emulator view with the model
 * redrawn, and all three must clear `in_browser`. */
static void vmu_show_emulator(VmuApp* app) {
    app->in_browser = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
    vmu_compose(app);
    view_commit_model(app->emulator_view, true);
}

/* ---- the emulator view -------------------------------------------------- */

/* A View's draw callback receives its *model*, not the view context, and the
 * model is NULL unless one was allocated (see view_allocate_model below).
 *
 * This runs on the GUI thread, so it must not read app->core while the app
 * thread may be stepping it: it only blits the bytes vmu_tick() composed. */
static void vmu_emulator_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;

    app->status.message = app->has_game ? NULL : app->message;
    app->status.asleep = app->asleep;
    vmu_screen_blit(
        canvas, app->has_game ? app->frames[app->front] : NULL, app->frame_on, &app->status);
}

/* Only OK is an event, because it is the one emulator control that is not just
 * a button the game polls: Back is the game's B (read as GPIO in vmu_tick) and
 * holding it is the menu, also read in vmu_tick. Nothing here consumes Back,
 * so the dispatcher's Back navigation cannot take the player out of a game. */
static bool vmu_emulator_input(InputEvent* event, void* context) {
    VmuApp* app = context;

    /* Back is the game's A while a game is playing, so the host's Back must not
     * act on it as well. An unconsumed Back reaches the dispatcher's navigation
     * callback, which shows the welcome screen and therefore repaints the whole
     * panel -- once per A press, and A is most presses in a game.
     *
     * Consuming it costs nothing: the hold gesture in vmu_tick() reads the pin
     * directly rather than this event, so the menu is still reachable, and so
     * is waking a sleeping game, which also reads the pins. */
    if(event->key == InputKeyBack && app->has_game && app->running) return true;

    if(event->type != InputTypeShort) return false;
    if(event->key != InputKeyOk) return false;

    /* Welcome: OK always opens the picker. Picking is the only way in, even
     * when exactly one game is installed -- choosing for the player would
     * leave no way to see that selection exists. */
    if(!app->has_game) {
        view_dispatcher_switch_to_view(app->dispatcher, VmuViewBrowser);
        app->in_browser = true;
        return true;
    }
    if(!app->running) {
        app->running = true;
        app->status.paused = false;
        vmu_show_emulator(app);
        return true;
    }
    /* Playing: OK is the VMU's A, which vmu_buttons() already reads as GPIO. */
    return false;
}

/* ---- picking a game ----------------------------------------------------- */

/* On this thread, from the browser: record the path and let the tick load it,
 * so the SD read does not happen inside the browser's own event. */
static void vmu_browser_chosen(void* context) {
    VmuApp* app = context;
    snprintf(app->path, sizeof(app->path), "%s", furi_string_get_cstr(app->browser_path));
    app->load_pending = true;
    vmu_show_emulator(app);
}

/* Back in the browser (which does not consume it at its start folder) arrives
 * here as "navigate up": show the welcome screen rather than leaving, so there
 * is always one obvious way out from the top level. */
static bool vmu_navigation_event(void* context) {
    VmuApp* app = context;
    vmu_show_emulator(app);
    return true;
}

static bool vmu_custom_event(void* context, uint32_t event) {
    VmuApp* app = context;
    if(event != VmuEventExit) return false;
    view_dispatcher_stop(app->dispatcher);
    return true;
}

/* ---- loading ------------------------------------------------------------ */

/* Read a .VMS straight into the core's own flash: no second buffer, and no
 * card layout, because a game's bytes belong at block 0. */
static bool vmu_load_game(VmuApp* app, const char* path) {
    File* file = storage_file_alloc(app->storage);
    DateTime now;
    uint32_t want;
    size_t loaded;
    const char* name;

    if(!storage_file_open(file, path, FSAM_READ, FSOM_OPEN_EXISTING)) {
        storage_file_free(file);
        snprintf(app->message, sizeof(app->message), "Cannot open that file");
        return false;
    }
    want = (uint32_t)storage_file_size(file);
    if(want > vmu_core_flash_len(app->core)) want = vmu_core_flash_len(app->core);
    loaded = storage_file_read(file, vmu_core_flash_mut(app->core), want);
    storage_file_close(file);
    storage_file_free(file);

    if(!loaded) {
        snprintf(app->message, sizeof(app->message), "That file is empty");
        return false;
    }

    furi_hal_rtc_get_datetime(&now);
    vmu_core_reset(app->core);
    vmu_core_set_datetime(
        app->core, now.year, now.month, now.day, now.hour, now.minute, now.second);
    name = strrchr(path, '/');
    app->status.title = name ? name + 1 : path;
    FURI_LOG_I(TAG, "loaded %s (%u of %u bytes)", path, (unsigned)loaded, (unsigned)want);
    return true;
}

/* ---- the app ------------------------------------------------------------ */

int32_t vmu_emulator_app(void* p) {
    UNUSED(p);
    VmuApp* app = malloc(sizeof(VmuApp));

    if(!app) return -1;
    memset(app, 0, sizeof(VmuApp));
    app->storage = furi_record_open(RECORD_STORAGE);
    app->gui = furi_record_open(RECORD_GUI);

    app->core = vmu_core_create_sized(VMU_FLASH_BYTES);
    if(!app->core) {
        FURI_LOG_E(TAG, "no memory for the emulator");
        furi_record_close(RECORD_GUI);
        furi_record_close(RECORD_STORAGE);
        free(app);
        return -1;
    }

    storage_common_mkdir(app->storage, VMU_APPS_PATH);

    app->dispatcher = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->dispatcher, app);
    view_dispatcher_set_custom_event_callback(app->dispatcher, vmu_custom_event);
    view_dispatcher_set_navigation_event_callback(app->dispatcher, vmu_navigation_event);
    /* The emulator runs from this tick: real timer, on this thread. */
    view_dispatcher_set_tick_event_callback(app->dispatcher, vmu_tick, VMU_FRAME_US / 1000);

    app->browser_path = furi_string_alloc();
    app->browser = file_browser_alloc(app->browser_path);
    file_browser_configure(app->browser, VMU_EXTENSION, VMU_APPS_PATH, false, true, NULL, false);
    /* configure() + start(): start() allocates the worker the view's input
     * handler relies on; without it the first keypress crashes. */
    furi_string_set_str(app->browser_path, VMU_APPS_PATH);
    file_browser_start(app->browser, app->browser_path);
    file_browser_set_callback(app->browser, vmu_browser_chosen, app);
    view_dispatcher_add_view(app->dispatcher, VmuViewBrowser, file_browser_get_view(app->browser));

    app->emulator_view = view_alloc();
    view_allocate_model(app->emulator_view, ViewModelTypeLockFree, sizeof(VmuApp*));
    *(VmuApp**)view_get_model(app->emulator_view) = app;
    view_set_context(app->emulator_view, app);
    view_set_draw_callback(app->emulator_view, vmu_emulator_draw);
    view_set_input_callback(app->emulator_view, vmu_emulator_input);
    view_dispatcher_add_view(app->dispatcher, VmuViewEmulator, app->emulator_view);

    view_dispatcher_attach_to_gui(app->dispatcher, app->gui, ViewDispatcherTypeFullscreen);

    /* A welcome screen first, not a file list: starting the app should not
     * drop the player into the picker. OK opens it. */
    snprintf(app->message, sizeof(app->message), "OK: pick a .vms");
    app->status.title = NULL;
    app->status.paused = false;
    app->status.asleep = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
    view_dispatcher_run(app->dispatcher);

    view_dispatcher_remove_view(app->dispatcher, VmuViewEmulator);
    view_free(app->emulator_view);
    view_dispatcher_remove_view(app->dispatcher, VmuViewBrowser);
    file_browser_stop(app->browser); /* frees the worker that start() allocated */
    file_browser_free(app->browser);
    furi_string_free(app->browser_path);
    view_dispatcher_free(app->dispatcher);

    /* The game may have left the backlight dark when it slept; never hand the
     * Flipper back to the desktop with a lit screen and no light. */
    furi_hal_light_set(LightBacklight, 0xff);

    vmu_core_destroy(app->core);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    free(app);
    return 0;
}
