/*
 * The app: a ViewDispatcher with three views -- a menu, the SDK's file browser,
 * and the game -- driven from the dispatcher's tick callback.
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
 * The menu is one view for both of its states, and which state it is in follows
 * from whether a game is loaded: see vmu_menu_refill().
 *
 * The file browser is the SDK's `file_browser` view module rather than a
 * modal `dialog_file_browser_show()`: a modal dialog blocks this thread
 * entirely, which froze the emulator and made Back unreachable.
 */
#include "vmzero_i.h"

#include <furi_hal.h>
#include <string.h>

#define TAG "VMZero"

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
static void vmu_show_menu(VmuApp* app);
static void vmu_splash_dismiss(VmuApp* app);
static void vmu_menu_chosen(void* context, uint32_t index);

/* Leaving a game -- to the menu, to another game, or woken out of the VMU's
 * sleep -- must always restore the backlight: the sleep darkened it, and a dark
 * Flipper with a visible screen looks broken. */
static void vmu_leave_sleep(VmuApp* app) {
    if(!app->asleep) return;
    app->asleep = false;
    furi_hal_light_set(LightBacklight, 0xff);
    app->shown_valid = false; /* force a repaint of whatever comes next */
}

/* Stop playing and show the menu. The game stays loaded, so the menu offers to
 * resume it; `has_game` is what decides which menu is drawn. */
static void vmu_stop_playing(VmuApp* app) {
    vmu_leave_sleep(app);
    app->running = false;
    vmu_show_menu(app);
}

/* Exit once, and only once: view_dispatcher_send_custom_event() furi_checks the
 * put, and the queue is not drained after stop, so a second request could block
 * forever on a full queue. */
static void vmu_request_exit(VmuApp* app) {
    if(app->exit_sent) return;
    app->exit_sent = true;
    view_dispatcher_send_custom_event(app->dispatcher, VmuEventExit);
}

/* Back held for VMU_HOLD_BACK_MS while playing stops the game and shows the
 * menu. It does nothing else: leaving the app is the menu's job, and the menu
 * gets there with a tap, because Back is only the game's A while a game runs.
 *
 * Holding longer than that must not repeat, so the hop happens once per press
 * and `hold_fired` blocks the rest until Back is released. */
static void vmu_hold_back(VmuApp* app) {
    if(!app->has_game || !app->running) return;
    vmu_stop_playing(app);
}

/* A file picked in the browser is read here, on this thread, between frames:
 * SD reads can take milliseconds. */
static void vmu_start_pending_load(VmuApp* app) {
    if(!app->load_pending) return;
    app->load_pending = false;
    vmu_leave_sleep(app);
    app->has_game = vmu_load_game(app, app->path);
    app->running = app->has_game;
    /* vmu_load_game() explains a failure in app->message, which the menu shows
     * under its header. A load that worked must not inherit a stale error. */
    if(app->has_game) app->message[0] = '\0';
    view_commit_model(app->emulator_view, true);
}

/* Called by the dispatcher's event loop every VMU_FRAME_US. This is the whole
 * emulator: one frame of VMU time, and a redraw. */
static void vmu_tick(void* context) {
    VmuApp* app = context;
    const uint32_t now = furi_get_tick();

    /* The launch splash owns the screen until it is finished or dismissed, and
     * it advances on the splash's own clock -- 24 Hz, not the tick's 60 Hz. The
     * emulator learned this the hard way (see VMU_DRAW_HZ): every redraw ships
     * the panel's whole 1 KiB framebuffer, and asking for 60 of those a second
     * is more than the display link carries. The surplus does not add frames,
     * it shows up as flicker. The splash has the same budget, so it gets the
     * same ceiling; it is drawn over 0.7 s and then held, and 24 fps is smooth.
     *
     * Paced off `furi_get_tick()` rather than by counting ticks, so the
     * animation still lands on VMU_SPLASH_US if the tick rate ever changes. */
    if(!app->splash_done && now >= app->splash_next_ms) {
        app->splash_next_ms = now + VMU_SPLASH_MIN_MS;
        if(app->splash_step < VMU_SPLASH_STEPS) {
            app->splash_step++;
            view_commit_model(app->splash_view, true);
        } else if(app->splash_hold > 0) {
            /* The whole spiral is on screen. Nothing about it changes, so there
             * is nothing to push -- just spend the frames it is held for. */
            app->splash_hold--;
        } else {
            vmu_splash_dismiss(app);
            return;
        }
    }

    vmu_start_pending_load(app);

    /* Watch the host's own gesture: Back held while playing. Only while
     * playing, because Back is the game's A and the gesture exists solely to
     * tell a long A press from a request for the menu. On the menu Back belongs
     * to the host and leaves on a tap (VmuMenu), so nothing is waiting on this
     * there.
     *
     * The gesture has to take the key away from the game while it is being
     * held: `hold_fired` stops vmu_buttons() reporting A, which is what keeps a
     * long A press from being both a jump in the game and a jump out of it. The
     * A already reported on the frames before the threshold stands, exactly as
     * a real button held on the hardware would until the host decides it was a
     * gesture.
     *
     * Not while the game is asleep: the press that wakes it is the player asking
     * to play, so it must not also count towards the menu. Counting from the
     * next press is what keeps a long wake press from becoming a menu press. */
    bool watching = app->has_game && app->running && !app->in_browser && !app->asleep;
    if(watching && vmu_button_pressed(&gpio_button_back)) {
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
 * picture must change now (a game was loaded or resumed). App thread only, like
 * the tick. */
static void vmu_compose(VmuApp* app) {
    vmu_screen_render(app->core, app->frames[app->back], &app->frame_on);
    memcpy(app->shown, app->frames[app->back], VMU_FRAME_BYTES);
    app->shown_valid = true;
    app->drawn_at_ms = furi_get_tick();
    app->front = app->back;
    app->back ^= 1;
}

/* Show a game: the emulator view, with the picture composed now.
 *
 * Only ever called with a game loaded -- the menu owns the no-game and paused
 * cases -- so there is no "no game" branch to get wrong. */
static void vmu_show_emulator(VmuApp* app) {
    app->in_browser = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
    vmu_compose(app);
    view_commit_model(app->emulator_view, true);
}

/* ---- the menu ----------------------------------------------------------- */

/* One view, two menus. Which one is drawn follows from `has_game`, and the
 * option indices mean the same thing in both (VmuMenu in vmzero_i.h), so this
 * is the only place that has to know the difference. */
static void vmu_menu_refill(VmuApp* app) {
    submenu_reset(app->menu);

    if(app->has_game) {
        /* The game's own name is the header: it is what the options act on. */
        const char* name = strrchr(app->path, '/');
        submenu_set_header(app->menu, name ? name + 1 : app->path);
        submenu_add_item(app->menu, "Resume", VmuMenuPlay, vmu_menu_chosen, app);
        submenu_add_item(app->menu, "Switch game...", VmuMenuOther, vmu_menu_chosen, app);
    } else {
        /* No game to name, so the header is the app's -- unless a load just
         * failed, in which case the reason is worth more than the name. A
         * failure leaves no game loaded, so this is the branch that has to
         * show it.
         *
         * Otherwise the header teaches the gesture the next screen needs: a
         * player who starts a game with nothing but a tap cannot otherwise
         * learn that leaving it takes a hold. */
        if(app->message[0]) {
            submenu_set_header(app->menu, app->message);
        } else {
            submenu_set_header(app->menu, "hold Back to exit game");
        }
        submenu_add_item(app->menu, "Select a game...", VmuMenuPlay, vmu_menu_chosen, app);
    }
    submenu_add_item(app->menu, "Exit", VmuMenuExit, vmu_menu_chosen, app);

    /* The first option is the reason the menu was opened, so it starts there. */
    submenu_set_selected_item(app->menu, VmuMenuPlay);
}

/* Show the menu. Which menu that is comes from `has_game`, so callers only have
 * to stop or start playing and ask for this. */
static void vmu_show_menu(VmuApp* app) {
    app->in_browser = false;
    vmu_menu_refill(app);
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewMenu);
}

/* The splash is over: it was watched to the end, or dismissed by a press. It
 * does not come back -- this is a launch screen, not a screen saver -- so the
 * flag stays set and the tick stops looking at it. */
static void vmu_splash_dismiss(VmuApp* app) {
    app->splash_done = true;
    app->splash_step = VMU_SPLASH_STEPS;
    vmu_show_menu(app);
}

/* An option was chosen. */
static void vmu_menu_chosen(void* context, uint32_t index) {
    VmuApp* app = context;

    switch(index) {
    case VmuMenuPlay:
        if(app->has_game) {
            /* Resume: the core was left exactly where the game stopped, so
             * there is nothing to reload. */
            app->running = true;
            vmu_show_emulator(app);
        } else {
            view_dispatcher_switch_to_view(app->dispatcher, VmuViewBrowser);
            app->in_browser = true;
        }
        break;
    case VmuMenuOther:
        view_dispatcher_switch_to_view(app->dispatcher, VmuViewBrowser);
        app->in_browser = true;
        break;
    case VmuMenuExit:
        vmu_request_exit(app);
        break;
    default:
        break;
    }
}

/* Back on the menu leaves the app, and Back in the picker returns to the menu.
 * Both arrive here: the submenu does not consume Back, so the dispatcher's
 * navigation callback sees it.
 *
 * A plain tap is enough on the menu -- the menu is not a game, so Back is not
 * competing with an A press and needs no hold. */
static bool vmu_navigation_event(void* context) {
    VmuApp* app = context;
    if(app->in_browser) {
        vmu_show_menu(app);
    } else {
        vmu_request_exit(app);
    }
    return true;
}

/* ---- the splash --------------------------------------------------------- */

/* The splash draw callback gets a model like the emulator's, because a View's
 * draw callback is handed its model and there is no way to reach the View (and
 * so its context) from the Canvas. */
static void vmu_splash_view_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;
    vmu_splash_draw(canvas, app->splash_step, VMU_SPLASH_STEPS);
}

/* Any press ends the splash: the player has asked for the app, not for the
 * animation, and making them wait out a second for a title is the sort of thing
 * a splash screen is disliked for. Consumed rather than passed on, so the press
 * that dismisses the splash does not also act on the menu underneath. */
static bool vmu_splash_view_input(InputEvent* event, void* context) {
    VmuApp* app = context;
    if(event->type != InputTypePress && event->type != InputTypeShort &&
       event->type != InputTypeLong)
        return false;
    vmu_splash_dismiss(app);
    return true;
}

/* ---- the emulator view -------------------------------------------------- */

/* A View's draw callback receives its *model*, not the view context, and the
 * model is NULL unless one was allocated (see view_allocate_model below).
 *
 * This runs on the GUI thread, so it must not read app->core while the app
 * thread may be stepping it: it only blits the bytes vmu_tick() composed. */
static void vmzero_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;

    app->status.asleep = app->asleep;
    vmu_screen_blit(canvas, app->frames[app->front], app->frame_on, &app->status);
}

/* Only OK is an event, because it is the one emulator control that is not just
 * a button the game polls: Back is the game's A (read as GPIO in vmu_tick) and
 * holding it is the menu, also read in vmu_tick. Nothing here consumes Back,
 * so the dispatcher's Back navigation cannot take the player out of a game. */
static bool vmzero_input(InputEvent* event, void* context) {
    VmuApp* app = context;

    /* Back is the game's A while a game is playing, so the host's Back must not
     * act on it as well. An unconsumed Back reaches the dispatcher's navigation
     * callback, which switches views and therefore repaints the whole panel --
     * once per A press, and A is most presses in a game.
     *
     * Consuming it costs nothing: the hold gesture in vmu_tick() reads the pin
     * directly rather than this event, so the menu is still reachable, and so
     * is waking a sleeping game, which also reads the pins. */
    if(event->key == InputKeyBack && app->running) return true;

    /* Playing: OK is the VMU's B, which vmu_buttons() already reads as GPIO. */
    return false;
}

/* ---- picking a game ----------------------------------------------------- */

/* On this thread, from the browser: record the path and let the tick load it,
 * so the SD read does not happen inside the browser's own event. The emulator
 * view is where the game will be, so switch to it now: it draws nothing useful
 * for one frame, and the tick loads and composes straight after. */
static void vmu_browser_chosen(void* context) {
    VmuApp* app = context;
    snprintf(app->path, sizeof(app->path), "%s", furi_string_get_cstr(app->browser_path));
    app->load_pending = true;
    app->in_browser = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
}

/* Back in the browser (which does not consume it at its start folder) arrives
 * here as "navigate up": return to the menu rather than leaving, so the picker
 * is never a dead end. The menu is refilled from `has_game`, so going back from
 * the picker after a failed load still offers the right options. */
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
    FURI_LOG_I(TAG, "loaded %s (%u of %u bytes)", path, (unsigned)loaded, (unsigned)want);
    return true;
}

/* ---- the app ------------------------------------------------------------ */

int32_t vmzero_app(void* p) {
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
    view_set_draw_callback(app->emulator_view, vmzero_draw);
    view_set_input_callback(app->emulator_view, vmzero_input);
    view_dispatcher_add_view(app->dispatcher, VmuViewEmulator, app->emulator_view);

    app->splash_view = view_alloc();
    view_allocate_model(app->splash_view, ViewModelTypeLockFree, sizeof(VmuApp*));
    *(VmuApp**)view_get_model(app->splash_view) = app;
    view_set_context(app->splash_view, app);
    view_set_draw_callback(app->splash_view, vmu_splash_view_draw);
    view_set_input_callback(app->splash_view, vmu_splash_view_input);
    view_dispatcher_add_view(app->dispatcher, VmuViewSplash, app->splash_view);

    /* The menu. Items are added by vmu_menu_refill(), which knows both menus.
     * Only the dispatcher-level navigation callback is ours here: the submenu's
     * own input callback and context must be left alone, or D-pad and OK stop
     * working. */
    app->menu = submenu_alloc();
    app->menu_view = submenu_get_view(app->menu);
    view_dispatcher_add_view(app->dispatcher, VmuViewMenu, app->menu_view);

    view_dispatcher_attach_to_gui(app->dispatcher, app->gui, ViewDispatcherTypeFullscreen);

    /* The splash first: the app's one drawing of itself. The menu is built when
     * the splash ends, not here, so nothing is refilled twice. */
    app->status.asleep = false;
    app->splash_step = 0;
    app->splash_hold = VMU_SPLASH_HOLD_FRAMES;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewSplash);
    view_dispatcher_run(app->dispatcher);

    view_dispatcher_remove_view(app->dispatcher, VmuViewSplash);
    view_free(app->splash_view);
    view_dispatcher_remove_view(app->dispatcher, VmuViewMenu);
    view_dispatcher_remove_view(app->dispatcher, VmuViewEmulator);
    view_free(app->emulator_view);
    submenu_free(app->menu);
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
