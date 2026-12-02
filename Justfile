# Inspect available recipes
default:
    @just --list

# Build the FAP (debug by default). Pass extra args via ARGS, e.g. `just build -f`
build *ARGS:
    uv run ufbt {{ARGS}}

# Build, upload and launch on a connected Flipper Zero
launch *ARGS:
    uv run ufbt launch {{ARGS}}

# Regenerate compile_commands.json for editor integration
cdb:
    uv run ufbt cdb

# Verify every game in vmu_pack/ (needs `just upstream` first)
check:
    tools/check.sh
    tools/check.sh asan

# Lint the app's own sources (the vendored core keeps upstream's style)
lint:
    uv run ufbt lint 2>&1 | grep -E "src/(vmu_emu|vmu_screen|vmu_app_i)" || true

# Re-apply the venv patch that makes MCP-injected presses reach the GUI
patch-mcp:
    uv run python tools/patch_mcp.py

# Shallow-clone upstream PSP2DC into scratch/upstream for reference
upstream *ARGS:
    git clone --depth 1 {{ARGS}} https://github.com/pleft/PSP2DC scratch/upstream

# Wipe build outputs only; scratch/ (upstream clone, card images) is kept
clean:
    rm -rf dist build

# Also remove scratch/ helpers (harnesses, card images) when they are stale
scratch-clean:
    find scratch -mindepth 1 ! -name '.gitkeep' -delete

# Wipe everything: build outputs, scratch/, and the shared ufbt SDK cache
distclean: clean scratch-clean
    rm -rf ~/.ufbt/build
