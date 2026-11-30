# Agent Instructions: VMU Emulator for Flipper Zero

**Project Goal:** Port a minimal VMU emulator core (derived from `psp/app/vmu_core.c` in the `pleft/PSP2DC` repository) to the Flipper Zero. The goal is to run VMU games playably, prioritizing function over perfect accuracy, within the Flipper's strict memory limits (~192KB usable).

**Development Environment:**
- **Build Tool:** `ufbt` (micro Flipper Build Tool). Use `ufbt` for all building and deployment.
- **Simulator:** VS Code with the **Flipper FAP Studio** extension. Use its integrated simulator for rapid iteration before hardware testing.
- **Hardware Interaction:** The `flipperzero-mcp` server (installed via `uvx`). You have access to its tools for file operations, CLI execution, and app launching.
- **Critical Constraint:** The Flipper Zero has ~192KB of usable RAM. Every feature must be evaluated for its memory cost. Accuracy is secondary to playability.

---

## Phase 1: Project Scaffolding & Integration

1.  **Initialize Flipper App:** The project directory should already be initialized. If not, run `ufbt create APPID=vmu_emulator` to generate the boilerplate `application.fam` and `vmu_emulator.c` files.
2.  **Acquire Source:** 
    - Download `psp/app/vmu_core.c` from the `pleft/PSP2DC` GitHub repository.
    - Copy it into the `src/` directory of the project.
    - Check `THIRD_PARTY.md` in the PSP2DC repo for any required license files and copy them to a `licenses/` directory.
    - If `vmu_core.c` includes a header file (e.g., `vmu_core.h`), acquire that as well.
3.  **Set Up Build System:** 
    - Modify `application.fam` to include `vmu_core.c` in the `sources` list.
    - Verify the build with `ufbt`. Resolve any immediate compilation errors (missing headers, etc.).

## Phase 2: Write the Backend Glue Layer

1.  **Analyze the Core API:** Read `vmu_core.c` to identify its public interface. Look for:
    - An initialization function (e.g., `vmu_init()`).
    - A function to load a game ROM (e.g., `vmu_load_rom()`).
    - A function to run a single frame or cycle (e.g., `vmu_run_frame()`).
    - A way to access the framebuffer (e.g., a global array or a `vmu_get_framebuffer()` function).
    - A function to set input state (e.g., `vmu_set_buttons()`).
2.  **Implement Input:** In your main app file, map the Flipper Zero's buttons (D-pad, OK, Back) to the VMU's inputs. Call the core's input function in your main loop.
3.  **Implement Rendering:** 
    - In your main Flipper app loop, call `vmu_run_frame()`.
    - Retrieve the 48x32 monochrome framebuffer.
    - Use the Flipper's Canvas API to draw this framebuffer to the 128x64 screen. A simple approach is to center the 48x32 image or scale it up 2x (to 96x64) to fill the screen.
4.  **Implement Game Loading:** 
    - Use the Flipper's Storage API to open a `.VMS` file from the SD card.
    - Read the file into a memory buffer.
    - Pass this buffer to the core's ROM loading function.

## Phase 3: Iteration & Testing

1.  **Build:** Run `ufbt` to build the application. Fix any errors.
2.  **Simulator Testing:** 
    - Use the **Flipper FAP Studio** simulator to run the app.
    - Verify that the emulator boots and renders a game's title screen.
    - Use the simulator's virtual input to navigate menus.
3.  **Memory Check (Simulator):** Note the static memory footprint from the build output. This is a lower bound; actual usage will be higher.
4.  **Hardware Deployment:** 
    - Use the `flipperzero-mcp` server's `flipperzero_cli_exec` tool to run `ufbt launch`. This will build, upload, and launch the app on the connected Flipper Zero.
    - Alternatively, if the MCP server has a direct file upload tool, use that to push the `.fap` file and then use `flipperzero_app_start` to launch it.

## Phase 4: Optimization (Critical)

1.  **Analyze Memory Usage (Hardware):** 
    - Use the `flipperzero_cli_exec` tool to run `free` on the device to see remaining heap.
    - Run `ps` to see the stack usage of your app's thread.
    - If the app crashes, this is the first place to look.
2.  **Refactor for Size:** If the app is too large or crashes, you must refactor `vmu_core.c`:
    - **Remove any remaining unused code:** Look for references to BIOS, filesystem, audio, or advanced rendering. Remove or stub out these functions.
    - **Optimize data structures:** Look for large static arrays or buffers that can be reduced in size or moved to the heap (carefully).
    - **Reduce stack usage:** If `ps` shows high stack usage, look for large local variables in functions and consider making them static or global.
3.  **Iterate:** Repeat the build, deploy, and memory-check cycle until the app runs stably on hardware.

## Tool Usage Notes for the Agent

- **Building:** Always use `ufbt` in the terminal.
- **Simulator:** You cannot directly control the FAP Studio simulator. The human developer will run the app in the simulator and provide feedback.
- **Hardware Deployment:** Use the `flipperzero-mcp` tools:
    - `flipperzero_cli_exec(command="ufbt launch")` to build and deploy.
    - `flipperzero_app_start(app_name="vmu_emulator")` to launch the app if it's already on the device.
    - `flipperzero_fs_pull(remote_path="/ext/apps/...", local_path="./...")` to retrieve logs or save files if needed.
- **Debugging:** If the app crashes, ask the human to provide the output of `free` and `ps` from the device CLI, or use `flipperzero_cli_exec` to run them yourself.