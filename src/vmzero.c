/* The app: splash, menu, picker and game views, driven from the dispatcher's tick.
 * The event loop runs here while View draws run on the GUI thread, so the core is
 * stepped here and the draw callback only blits finished bytes. */
#include "vmzero_i.h"

#include <furi_hal.h>
#include <string.h>

#define TAG "VMZero"

/* ---- the run loop ------------------------------------------------------- */

/* Buttons are active low except OK, which idles low and reads high: inverting it
 * would report A permanently held, and several games wait for its release before
 * drawing at all. */
static bool vmu_button_pressed(const GpioPin* pin) {
    return !furi_hal_gpio_read(pin);
}

static bool vmu_button_ok_pressed(void) {
    return furi_hal_gpio_read(&gpio_button_ok);
}

/* Back is the VMU's A and OK its B: A is the playing button, and OK sits in the
 * middle of the d-pad where it cannot be pressed while steering. Back is withheld
 * only while the hold gesture claims it. */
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
static void vmu_sound(VmuApp* app);
static void vmu_sound_stop(VmuApp* app);
static void vmu_publish(VmuApp* app, uint32_t now_ms);
static void vmu_show_menu(VmuApp* app);
static void vmu_splash_dismiss(VmuApp* app);
static void vmu_menu_chosen(void* context, uint32_t index);

/* Leaving a game must restore the backlight: the VMU's sleep darkened it, and a
 * dark screen with the app still running looks broken. */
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
    vmu_sound_stop(app); /* a game left making a noise must not keep the speaker */
    app->running = false;
    vmu_show_menu(app);
}

/* Exit once at most: the dispatcher's event queue is not drained after stop(), so
 * a second request could block forever on a full queue. */
static void vmu_request_exit(VmuApp* app) {
    if(app->exit_sent) return;
    app->exit_sent = true;
    view_dispatcher_send_custom_event(app->dispatcher, VmuEventExit);
}

/* Back held while playing stops the game. Holding longer must not repeat, so
 * `hold_fired` fires once per press until Back is released. */
static void vmu_hold_back(VmuApp* app) {
    if(!app->has_game || !app->running) return;
    vmu_stop_playing(app);
}

/* Loads on this thread, between frames: an SD read can take milliseconds. */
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

/* Called by the dispatcher's event loop every VMU_FRAME_US: one frame of VMU
 * time, and a redraw. */
static void vmu_tick(void* context) {
    VmuApp* app = context;
    const uint32_t now = furi_get_tick();

    /* The splash runs on its own 24 Hz clock rather than the tick's 60 Hz, for
     * the reason in VMU_DRAW_HZ. Paced off the clock, not by counting ticks, so
     * the duration holds if the tick rate changes. */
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

    /* The hold gesture, playing only: Back is the game's A there, so this is how a
     * long A press is told from a request for the menu. `hold_fired` withholds A
     * while the gesture is claimed, so one press cannot be both a jump and a jump
     * out. Not while asleep, where the press means "wake and play". */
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

    /* A port interrupt clears HALT inside vmu_core_run(), so running again with
     * the buttons held is what the hardware does. Checked before sleeping so a
     * press landing on this tick is not swallowed. */
    unsigned buttons = vmu_buttons(app);
    if(app->asleep && buttons) vmu_leave_sleep(app);

    /* VMU time follows real time, clamped, as upstream's front end does: a
     * slow frame stretches VMU time rather than speeding the game up. */
    vmu_core_set_buttons(app->core, buttons);
    vmu_core_run(app->core, VMU_FRAME_US);

    /* The game halted the CPU and is waiting for a button: blank the panel and
     * drop the backlight, which is what the hardware does and the point of the
     * sleep. Any button wakes it. */
    if(!app->asleep && vmu_core_halted(app->core)) {
        app->asleep = true;
        /* A sleeping VMU is silent, and the speaker is a shared resource. */
        vmu_sound_stop(app);
        /* Backlight first, then the picture, so the panel is never left lit on a
         * cleared white frame. */
        furi_hal_light_set(LightBacklight, 0x00);
        /* Blank what is shown rather than the game's last frame, which
         * vmu_compose() would copy back into `shown`. */
        memset(app->shown, 0, VMU_FRAME_BYTES);
        app->shown_valid = true;
        app->frame_on = true;
        memset(app->frames[app->front], 0, VMU_FRAME_BYTES);
        view_commit_model(app->emulator_view, true);
        return;
    }
    if(app->asleep) return;

    vmu_sound(app);
    vmu_publish(app, furi_get_tick());
}

/* The VMU's buzzer, on the Flipper's speaker. The core already decodes it: one
 * timer period in units of 1/6 the 32,768 Hz quartz cycle, which is a frequency
 * of 196608/period Hz. No buffer, no sample rate, nothing to allocate.
 *
 * Notes the PWM cannot reach (its ceiling is 42667 Hz) are dropped rather than
 * clamped or octave-folded: everything above 49 kHz is ultrasonic, and the only
 * notes in vmu_pack above the ceiling are 49152, 65536 and 98304 Hz -- the
 * timer's own minimum periods, i.e. a deliberate "as high as possible" from the
 * game. Folding them down would sound like real notes the game never asked for;
 * silence is the truthful answer. Losing them costs no melody, because no
 * audible note is affected. */
static void vmu_sound(VmuApp* app) {
    /* The HAL applies no mute check of its own -- the notification service gates
     * on stealth mode before every sound it makes. Bypassing that would beep a
     * muted Flipper. */
    if(furi_hal_rtc_is_flag_set(FuriHalRtcFlagStealthMode)) {
        vmu_sound_stop(app);
        return;
    }

    unsigned period = 0, pulse = 0;
    if(!vmu_core_tone(app->core, &period, &pulse) || period < VMU_TONE_MIN_PERIOD) {
        vmu_sound_stop(app);
        return;
    }

    if(!app->tone_on) {
        if(!furi_hal_speaker_acquire(0)) return; /* something else owns it */
        app->tone_on = true;
        app->tone_period = 0; /* volume is set fresh below */
    }

    if(period == app->tone_period) return;

    app->tone_period = period;
    furi_hal_speaker_start(VMU_TONE_HZ(period), VMU_TONE_VOLUME);
}

static void vmu_sound_stop(VmuApp* app) {
    if(!app->tone_on) return;
    furi_hal_speaker_stop();
    furi_hal_speaker_release();
    app->tone_on = false;
    app->tone_period = 0;
}

/* Compose on the thread that owns the core and push only what is worth pushing:
 * each redraw ships the whole 1 KiB framebuffer, so frames are capped at
 * VMU_DRAW_HZ and identical ones dropped. The core steps at 60 Hz either way. */
static void vmu_publish(VmuApp* app, uint32_t now_ms) {
    uint8_t* back = app->frames[app->back];

    vmu_screen_render(app->core, back, &app->frame_on);

    if(app->shown_valid && now_ms - app->drawn_at_ms < VMU_DRAW_MIN_MS) {
        return;
    }
    /* A static picture -- a paused game, a "Game Over" -- would otherwise be
     * retransmitted every frame for pixels that cannot change. */
    if(app->shown_valid && memcmp(back, app->shown, VMU_FRAME_BYTES) == 0) {
        return;
    }

    memcpy(app->shown, back, VMU_FRAME_BYTES);
    app->shown_valid = true;
    app->drawn_at_ms = now_ms;
    /* Publish by flipping, so the GUI thread only reads a frame completed before
     * the flip: a single buffer showed as streaking. A View does not redraw on its
     * own; view_dispatcher_add_view() installed the update callback. */
    app->front = app->back;
    app->back ^= 1;
    view_commit_model(app->emulator_view, true);
}

/* Compose and publish unconditionally: both savings have to be bypassed when the
 * picture must change now (a game was loaded or resumed). */
static void vmu_compose(VmuApp* app) {
    vmu_screen_render(app->core, app->frames[app->back], &app->frame_on);
    memcpy(app->shown, app->frames[app->back], VMU_FRAME_BYTES);
    app->shown_valid = true;
    app->drawn_at_ms = furi_get_tick();
    app->front = app->back;
    app->back ^= 1;
}

/* Show a game. Only ever called with one loaded, so there is no "no game"
 * branch to get wrong. */
static void vmu_show_emulator(VmuApp* app) {
    app->in_browser = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
    vmu_compose(app);
    view_commit_model(app->emulator_view, true);
}

/* ---- the menu ----------------------------------------------------------- */

/* One view, two menus: `has_game` decides which, and the option indices mean the
 * same in both (see VmuMenu), so this is the only place that has to know. */
static void vmu_menu_refill(VmuApp* app) {
    submenu_reset(app->menu);

    if(app->has_game) {
        /* The game's name is the header: it is what the options act on. */
        const char* name = strrchr(app->path, '/');
        submenu_set_header(app->menu, name ? name + 1 : app->path);
        submenu_add_item(app->menu, "Resume", VmuMenuPlay, vmu_menu_chosen, app);
        submenu_add_item(app->menu, "Switch game...", VmuMenuOther, vmu_menu_chosen, app);
    } else {
        /* No game to name, so the header is the app's -- unless a load just failed,
         * which leaves no game loaded and so makes this the only place its reason
         * can appear. Otherwise it teaches the gesture the next screen needs. */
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

/* Show the menu. Which one comes from `has_game`, so callers only stop or start
 * playing and ask for this. */
static void vmu_show_menu(VmuApp* app) {
    app->in_browser = false;
    vmu_menu_refill(app);
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewMenu);
}

/* The splash is over: watched to the end, or dismissed by a press. It does not
 * come back -- this is a launch screen, not a screen saver -- so the flag stays
 * set and the tick stops looking. */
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

/* The submenu does not consume Back, so it arrives here: on the menu it leaves
 * the app, and in the picker it goes up a level. A tap is enough on the menu,
 * where Back is not competing with the game's A. */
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

/* The splash view gets a model like the emulator's: a draw callback receives its
 * model, and there is no way to reach the View (and so its context) from the
 * Canvas. */
static void vmu_splash_view_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;
    vmu_splash_draw(canvas, app->splash_step, VMU_SPLASH_STEPS);
}

/* Any press ends the splash: the player asked for the app, not the animation.
 * Consumed rather than passed on, so the press does not also act on the menu. */
static bool vmu_splash_view_input(InputEvent* event, void* context) {
    VmuApp* app = context;
    if(event->type != InputTypePress && event->type != InputTypeShort &&
       event->type != InputTypeLong)
        return false;
    vmu_splash_dismiss(app);
    return true;
}

/* ---- the emulator view -------------------------------------------------- */

/* A draw callback receives its *model*, not the view context, and the model is
 * NULL unless one was allocated. Runs on the GUI thread, so it only blits bytes
 * the app thread already composed. */
static void vmzero_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;

    app->status.asleep = app->asleep;
    vmu_screen_blit(canvas, app->frames[app->front], app->frame_on, &app->status);
}

/* Only OK needs handling here: Back is read as GPIO in vmu_tick, and consuming
 * it here would stop the dispatcher's navigation callback ever seeing it. */
static bool vmzero_input(InputEvent* event, void* context) {
    VmuApp* app = context;

    /* An unconsumed Back reaches the navigation callback, which switches views
     * and repaints once per A press -- and A is most presses in a game. The hold
     * gesture reads the pin directly, so consuming Back costs nothing. */
    if(event->key == InputKeyBack && app->running) return true;

    /* Playing: OK is the VMU's B, which vmu_buttons() already reads as GPIO. */
    return false;
}

/* ---- picking a game ----------------------------------------------------- */

/* Record the path and let the tick load it, so the SD read does not happen inside
 * the browser's own event. Switch to the emulator view now: it draws nothing
 * useful for one frame, and the tick composes straight after. */
static void vmu_browser_chosen(void* context) {
    VmuApp* app = context;
    snprintf(app->path, sizeof(app->path), "%s", furi_string_get_cstr(app->browser_path));
    app->load_pending = true;
    app->in_browser = false;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
}

static bool vmu_custom_event(void* context, uint32_t event) {
    VmuApp* app = context;
    if(event != VmuEventExit) return false;
    view_dispatcher_stop(app->dispatcher);
    return true;
}

/* ---- loading ------------------------------------------------------------ */

/* Read a .VMS straight into the core's own flash: no second buffer, and no
 * card layout, because a game's bytes belong at block 0.
 *
 * The card is sized to this game rather than to the BIOS's 64 KiB maximum. The
 * median game is 15 KiB, so a fixed allocation would waste three quarters of it,
 * and the write path cannot reach past a game's own blocks (see game_blocks), so
 * nothing is lost. Measured on all 126 games in vmu_pack: identical frames, icons
 * and flash bytes versus a fixed 64 KiB card, with random input. */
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

    /* Blocks are the unit the VMU addresses cards in, so round up to one. */
    want = ((uint32_t)storage_file_size(file) + 511u) & ~511u;
    if(want == 0) {
        storage_file_close(file);
        storage_file_free(file);
        snprintf(app->message, sizeof(app->message), "That file is empty");
        return false;
    }
    if(want > VMU_FLASH_BYTES) want = VMU_FLASH_BYTES;

    /* Sized before reading, since the read goes directly into the new card. On
     * failure the old core is already gone, so drop the game rather than leave
     * anything pointing at freed memory. */
    vmu_core_destroy(app->core);
    app->core = vmu_core_create_sized(want);
    if(!app->core) {
        storage_file_close(file);
        storage_file_free(file);
        snprintf(app->message, sizeof(app->message), "Not enough memory");
        return false;
    }

    loaded = storage_file_read(file, vmu_core_flash_mut(app->core), want);
    storage_file_close(file);
    storage_file_free(file);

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

    /* No core yet: it is allocated per game, sized to that game (see
     * vmu_load_game), so the app holds only a few KiB until one is chosen. */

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

    /* Items are added by vmu_menu_refill(), which knows both menus. The submenu's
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

    /* Never hand the Flipper back to the desktop with a dark screen and no light,
     * or with the speaker still claimed. */
    furi_hal_light_set(LightBacklight, 0xff);
    vmu_sound_stop(app);

    vmu_core_destroy(app->core);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    free(app);
    return 0;
}
