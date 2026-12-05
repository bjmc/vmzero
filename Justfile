# Inspect available recipes
default:
    @just --list

# Build the FAP (debug by default). Pass extra args via ARGS, e.g. `just build -f`
build *ARGS:
    uv run ufbt {{ARGS}}

# Build, upload and launch on a connected Flipper Zero. The upload is verified
# against the device's own MD5: `ufbt launch` exits 0 even when it installed
# nothing, which once left a stale binary running while the log said success.
launch *ARGS:
    uv run python tools/launch.py {{ARGS}}

# Regenerate compile_commands.json for editor integration
cdb:
    uv run ufbt cdb

# Unit tests for the emulator core. Host-only: vmu_core.c has no SDK
# dependency, so no Flipper and no game files are needed. Add `asan` for the
# sanitizer build.
test MODE="":
    mkdir -p build/test
    {{ if MODE == "asan" \
       { "cc -std=c99 -Wall -Wextra -g -fsanitize=address,undefined -I src -o build/test/core_asan tests/test_core.c src/vmu_core.c && ./build/test/core_asan" } \
       else \
       { "cc -std=c99 -Wall -Wextra -O1 -g -I src -o build/test/core tests/test_core.c src/vmu_core.c && ./build/test/core" } }}

# Verify every game in vmu_pack/ (needs `just upstream` first)
check:
    tools/check.sh
    tools/check.sh asan

# Report drift between the vendored files and upstream PSP2DC
vendor:
    tools/vendor-check.sh

# Lint the app's own sources (the vendored core keeps upstream's style)
lint:
    uv run ufbt lint 2>&1 | grep -E "src/(vmzero|vmu_screen)" || true

# Print the splash spiral's brush table for each candidate stroke width.
# Copy the row you want into vmu_brush[] in src/vmu_splash.c -- the values are
# half-widths, so a row of 2 paints 5 px.
brush *ARGS:
    uv run python tools/brush_table.py {{ARGS}}

# Re-apply the venv patch that makes MCP-injected presses reach the GUI
patch-mcp:
    uv run python tools/patch_mcp.py

# Decode a saved screenshot to 1:1 ASCII (lossless: the panel is 128x64 mono).
# Always decode the SAVED file -- asking the device again returns a *different*
# frame, and a running game repaints at 60 Hz, so the picture will not match.
screen PNG *ARGS:
    uv run python tools/screen.py {{PNG}} {{ARGS}}

# Capture the screen once and decode that same frame (no drift).
# Single-width with doubled rows: a 256-wide dump wraps in most terminals.
look *ARGS:
    uv run python tools/look.py --auto --double {{ARGS}}

# Stream the device's log over USB, surviving the reboot a crash causes.
#
# Attaching a terminal alone shows the CLI, not the log: logs reach USB only
# while the CLI's `log` command runs (it is what registers the handler). So we
# send `log info` (or `just logs LEVEL`) on every attach, and reattach because a
# crash re-enumerates the port under a new name.
#
# Ctrl+C quits. Output is echoed and appended to scratch/crash.txt.
logs LEVEL="info":
    uv run python tools/logwatch.py {{LEVEL}}

# Track upstream PSP2DC at its HEAD, so bug fixes made there can be picked up.
# Both `just check` (upstream's card-add-game.py) and `just vendor` (drift) need
# it; they say so and exit if it is missing, so this is never a silent failure.
# Not a submodule on purpose: the app catalog clones at a commit_sha, and a
# submodule would put an external repo in the path of rebuilding a published
# app. The vendored files are what make the app self-contained.
upstream *ARGS:
    git clone --depth 1 {{ARGS}} https://github.com/pleft/PSP2DC scratch/upstream

# Fetch upstream HEAD into the existing clone. `--depth 1` is kept, so HEAD can
# be re-fetched, but an older commit cannot be checked out -- if the report below
# shows changes you want to review against the previous state, reclone instead.
upstream-update:
    git -C scratch/upstream fetch --depth 1 origin
    git -C scratch/upstream reset --hard FETCH_HEAD
    @git -C scratch/upstream log -1 --format='upstream now at %h (%ad) %s' --date=short
    tools/vendor-check.sh || true

# Shallow-clone the app catalog, whose tools/bundle.py defines the submission
# rules. `just catalog-check` needs it; it is cloned only on demand.
catalog:
    [ -d scratch/catalog ] || git clone --depth 1 https://github.com/flipperdevices/flipper-application-catalog scratch/catalog

# Check the repo against the Apps Catalog's submission rules, without needing
# the repo to be public: bundle.py itself cannot run until origin+commit_sha
# resolve, so this re-implements its checks over the working tree.
catalog-check: catalog
    uv run python tools/catalog_check.py

# Check that vmzero.png is a valid 10x10 1-bit icon and show it large enough to
# judge -- at 10x10 a wrong pixel is invisible at 1:1.
icon PNG="vmzero.png":
    uv run python tools/iconcheck.py {{PNG}}

# Wipe build outputs only; scratch/ (upstream clone, card images) is kept
clean:
    rm -rf dist build

# Also remove scratch/ helpers (harnesses, card images) when they are stale
scratch-clean:
    find scratch -mindepth 1 ! -name '.gitkeep' -delete

# Wipe everything: build outputs, scratch/, and the shared ufbt SDK cache
distclean: clean scratch-clean
    rm -rf ~/.ufbt/build
