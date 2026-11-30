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

# Wipe build outputs (dist/) and local experiments (scratch/), keeping the ufbt SDK cache
clean:
    rm -rf dist
    find scratch -mindepth 1 ! -name '.gitkeep' -delete

# Wipe everything, including the shared ufbt SDK build cache in ~/.ufbt
distclean: clean
    rm -rf ~/.ufbt/build
