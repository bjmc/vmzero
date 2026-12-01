/*
 * The app: a ViewDispatcher with the SDK's file browser and the emulator
 * screen, driven from the dispatcher's tick callback.
 *
 * One thread. The dispatcher runs on the app's own thread and delivers both
 * draw callbacks and the periodic tick there, so the core is never touched
 * from two places and there is nothing to lock. The tick is a real timer in
 * the dispatcher's event loop, not the low-priority "only if idle" tick, so
 * it keeps its 60 Hz cadence.
 *
 * The file browser is the SDK's `file_browser` view module rather than a
 * modal `dialog_file_browser_show()`: a modal dialog blocks this thread
 * entirely, which froze the emulator and made Back unreachable.
 */
#include "vmu_app_i.h"

#include <string.h>

#define TAG "VmuEmu"

/* ---- the run loop ------------------------------------------------------- */

/* The Flipper's buttons are active low: the firmware's input service declares
 * every one `.inverted = true` and reads `gpio ^ inverted`
 * (applications/services/input/input.c), so 1 means *not* pressed. */
static bool vmu_button_pressed(const GpioPin* pin) {
    return !furi_hal_gpio_read(pin);
}

/* D-pad and OK map naturally; the VMU's B, MODE and SLEEP are unreached for
 * now, since Back is how the player leaves. */
static unsigned vmu_buttons(void) {
    unsigned bits = 0;
    if(vmu_button_pressed(&gpio_button_up)) bits |= VMU_BTN_UP;
    if(vmu_button_pressed(&gpio_button_down)) bits |= VMU_BTN_DOWN;
    if(vmu_button_pressed(&gpio_button_left)) bits |= VMU_BTN_LEFT;
    if(vmu_button_pressed(&gpio_button_right)) bits |= VMU_BTN_RIGHT;
    if(vmu_button_pressed(&gpio_button_ok)) bits |= VMU_BTN_A;
    return bits;
}

static bool vmu_load_game(VmuApp* app, const char* path);

/* Called by the dispatcher's event loop every VMU_FRAME_US. This is the whole
 * emulator: one frame of VMU time, and a redraw. */
static void vmu_tick(void* context) {
    VmuApp* app = context;

    /* A file picked in the browser is read here, on this thread, between
     * frames: SD reads can take milliseconds. */
    if(app->load_pending) {
        app->load_pending = false;
        app->has_game = vmu_load_game(app, app->path);
        view_commit_model(app->emulator_view, true);
    }

    if(!app->has_game) return;

    /* VMU time follows real time, clamped, as upstream's front end does: a
     * slow frame stretches VMU time rather than speeding the game up. */
    vmu_core_set_buttons(app->core, vmu_buttons());
    vmu_core_run(app->core, VMU_FRAME_US);
    /* A View does not redraw on its own; view_dispatcher_add_view() installed
     * the update callback that turns this into a GUI redraw. */
    view_commit_model(app->emulator_view, true);
}

/* ---- the emulator view -------------------------------------------------- */

/* A View's draw callback receives its *model*, not the view context, and the
 * model is NULL unless one was allocated (see view_allocate_model below). */
static void vmu_emulator_draw(Canvas* canvas, void* model) {
    VmuApp* app = *(VmuApp**)model;

    app->status.message = app->has_game ? NULL : app->message;
    vmu_screen_draw(canvas, app->has_game ? app->core : NULL, &app->status);
}

static bool vmu_emulator_input(InputEvent* event, void* context) {
    VmuApp* app = context;

    if(event->type != InputTypeShort) return false;
    if(event->key == InputKeyBack) {
        view_dispatcher_send_custom_event(app->dispatcher, VmuEventExit);
        return true;
    }
    /* With no game, OK opens the picker. Back leaves, as everywhere else. */
    if(event->key == InputKeyOk && !app->has_game) {
        view_dispatcher_switch_to_view(app->dispatcher, VmuViewBrowser);
        return true;
    }
    return false;
}

/* ---- picking a game ----------------------------------------------------- */

/* On this thread, from the browser: record the path and let the tick load it,
 * so the SD read does not happen inside the browser's own event. */
static void vmu_browser_chosen(void* context) {
    VmuApp* app = context;
    snprintf(app->path, sizeof(app->path), "%s", furi_string_get_cstr(app->browser_path));
    app->load_pending = true;
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
}

/* Back in the browser (which does not consume it at its start folder) arrives
 * here as "navigate up": leave the app. */
static bool vmu_navigation_event(void* context) {
    VmuApp* app = context;
    view_dispatcher_send_custom_event(app->dispatcher, VmuEventExit);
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
    view_dispatcher_switch_to_view(app->dispatcher, VmuViewEmulator);
    view_dispatcher_run(app->dispatcher);

    view_dispatcher_remove_view(app->dispatcher, VmuViewEmulator);
    view_free(app->emulator_view);
    view_dispatcher_remove_view(app->dispatcher, VmuViewBrowser);
    file_browser_stop(app->browser); /* frees the worker that start() allocated */
    file_browser_free(app->browser);
    furi_string_free(app->browser_path);
    view_dispatcher_free(app->dispatcher);

    vmu_core_destroy(app->core);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    free(app);
    return 0;
}
