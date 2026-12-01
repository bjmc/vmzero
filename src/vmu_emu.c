/*
 * The emulator: owns the VmuCore, runs it at 60 Hz, and keeps the screen and
 * the input in the GUI thread's view port.
 *
 * One thread, like most Flipper games: the run loop sits in the app's main
 * function and the GUI thread calls our draw callback with the same core, so
 * there is no shared state to lock. The input callback only records the
 * buttons to hold, because a ViewPort input callback runs on the GUI thread
 * and must not block.
 */
#include "vmu_app_i.h"

#include <string.h>
#include <strings.h>

#define TAG "VmuEmu"

/* Read a .VMS straight into the core's own flash: no second buffer, and no
 * card layout, because a game's bytes belong at block 0. */
static bool vmu_load_game(VmuApp* app, const char* path) {
    File* file = storage_file_alloc(app->storage);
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
    FURI_LOG_I(TAG, "loaded %s (%u of %u bytes)", path, (unsigned)loaded, (unsigned)want);
    return true;
}

/* Flipper buttons -> VMU buttons. D-pad and OK map naturally; Back would be
 * the VMU's B, but it is also how the player leaves, so it does not. */
static unsigned vmu_buttons(void) {
    unsigned bits = 0;
    if(furi_hal_gpio_read(&gpio_button_up)) bits |= VMU_BTN_UP;
    if(furi_hal_gpio_read(&gpio_button_down)) bits |= VMU_BTN_DOWN;
    if(furi_hal_gpio_read(&gpio_button_left)) bits |= VMU_BTN_LEFT;
    if(furi_hal_gpio_read(&gpio_button_right)) bits |= VMU_BTN_RIGHT;
    if(furi_hal_gpio_read(&gpio_button_ok)) bits |= VMU_BTN_A;
    return bits;
}

static void vmu_draw_callback(Canvas* canvas, void* context) {
    VmuApp* app = context;
    app->status.message = app->has_game ? NULL : app->message;
    vmu_screen_draw(canvas, app->has_game ? app->core : NULL, &app->status);
}

static void vmu_input_callback(InputEvent* event, void* context) {
    VmuApp* app = context;
    /* A long Back press leaves whether or not a game is running; with no
     * game, a short Back does too (there is nothing else to do there). */
    if(event->type == InputTypeLong && event->key == InputKeyBack) app->running = false;
    if(event->type == InputTypeShort && event->key == InputKeyBack && !app->has_game)
        app->running = false;
}

/* The first .vms in a folder, so the app still starts when dialogs are not
 * available (the simulator's bridge, or a bare device). */
static bool vmu_first_game(Storage* storage, const char* dir, char* out, size_t out_len) {
    File* file = storage_file_alloc(storage);
    FileInfo info;
    char name[64];
    bool found = false;

    if(storage_dir_open(file, dir)) {
        while(storage_dir_read(file, &info, name, sizeof(name))) {
            size_t n = strlen(name);
            if(info.flags & FSF_DIRECTORY) continue;
            if(n <= 4 || strcasecmp(name + n - 4, VMU_EXTENSION) != 0) continue;
            snprintf(out, out_len, "%s/%s", dir, name);
            found = true;
            break;
        }
        storage_dir_close(file);
    }
    storage_file_free(file);
    return found;
}

static bool vmu_choose_game(VmuApp* app) {
    DialogsApp* dialogs = furi_record_open(RECORD_DIALOGS);
    DialogsFileBrowserOptions options;
    FuriString* start = furi_string_alloc_set(VMU_APPS_PATH);
    FuriString* chosen = furi_string_alloc();
    bool ok = false;

    if(dialogs) {
        dialog_file_browser_set_basic_options(&options, VMU_EXTENSION, NULL);
        options.base_path = VMU_APPS_PATH;
        options.hide_ext = false;
        ok = dialog_file_browser_show(dialogs, chosen, start, &options);
        if(ok) snprintf(app->path, sizeof(app->path), "%s", furi_string_get_cstr(chosen));
        furi_record_close(RECORD_DIALOGS);
    }
    furi_string_free(chosen);
    furi_string_free(start);

    if(!ok) ok = vmu_first_game(app->storage, VMU_APPS_PATH, app->path, sizeof(app->path));
    return ok;
}

int32_t vmu_emulator_app(void* p) {
    UNUSED(p);
    VmuApp* app = malloc(sizeof(VmuApp));
    DateTime clock;
    uint32_t now, elapsed, fps_tick, fps_frames, last_frame = 0;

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

    furi_hal_rtc_get_datetime(&clock);
    storage_common_mkdir(app->storage, VMU_APPS_PATH);
    app->status.title = NULL;
    app->has_game = vmu_choose_game(app);
    if(!app->has_game) {
        snprintf(app->message, sizeof(app->message), "Put a .vms in " VMU_APPS_PATH);
    }
    app->has_game = app->has_game && vmu_load_game(app, app->path);
    if(app->has_game) {
        const char* name = strrchr(app->path, '/');
        vmu_core_reset(app->core);
        vmu_core_set_datetime(
            app->core, clock.year, clock.month, clock.day, clock.hour, clock.minute, clock.second);
        app->status.title = name ? name + 1 : app->path;
    }

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, vmu_draw_callback, app);
    view_port_input_callback_set(app->view_port, vmu_input_callback, app);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    app->running = true;
    fps_tick = furi_get_tick();
    fps_frames = 0;
    while(app->running) {
        /* VMU time is measured as the real time since the last frame, as
         * upstream's front end does, so a slow render stretches VMU time
         * rather than silently speeding the game up. A stall is clamped out
         * of VMU time, and so is a first frame with no baseline. */
        uint32_t start = furi_get_tick() * 1000u;
        if(app->has_game) {
            uint32_t step = last_frame ? start - last_frame : VMU_FRAME_US;
            if(step > VMU_MAX_STEP_US) step = VMU_MAX_STEP_US;
            vmu_core_set_buttons(app->core, vmu_buttons());
            vmu_core_run(app->core, step);
            view_port_update(app->view_port);
            fps_frames++;
        }
        last_frame = start;
        /* Sleep out the rest of a 60 Hz interval. A frame that overran
         * simply starts the next one late: VMU time follows real time. */
        now = furi_get_tick() * 1000u;
        elapsed = now - start;
        if(elapsed < VMU_FRAME_US) furi_delay_us(VMU_FRAME_US - elapsed);

        now = furi_get_tick();
        if(now - fps_tick >= furi_kernel_get_tick_frequency()) {
            app->status.fps = fps_frames;
            fps_frames = 0;
            fps_tick = now;
        }
    }

    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    vmu_core_destroy(app->core);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    free(app);
    return 0;
}
