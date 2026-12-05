# VMZero

A Sega VMU (Dreamcast memory card) emulator for the Flipper Zero. It plays the
small LCD games that ship inside VMU save files, drawn at 2x on the Flipper's
screen.

The emulator core is [`psp/app/vmu_core.c`](https://github.com/pleft/PSP2DC)
from PSP2DC, itself derived from Falco Girgis's
[libevmu](https://github.com/gyrovorbis/libevmu). All three are MIT-licensed;
see [`LICENSE`](LICENSE), and the notices at the top of the vendored files.
The Flipper front end, the canvas renderer and the splash screen are original
to this project.

## Screenshots

![The splash screen](screenshots/splash.png)

## Build and install

Needs [`uv`](https://docs.astral.sh/uv/) and a Flipper Zero connected by USB.

```sh
uv sync       # ufbt, the SDK, and the build dependencies
just build    # build dist/vmzero.fap
just launch   # build, upload to the Flipper, and start it
```

`just build` on its own leaves the `.fap` in `dist/`; copy it to
`/ext/apps/Games/` to install it by hand. `just` with no arguments lists the
other targets, including `just check` (emulator tests) and `just vendor`
(report drift from upstream).

## Playing

Put `.VMS` games in `/ext/apps_data/vmu/` -- the app creates the folder on first
run. Launch **VMZero** from the Archive and choose _Select a game..._.

D-pad steers, **Back** is the VMU's A, **OK** is its B. **Hold Back for five
seconds** to leave a game and return to the menu; **Back** on the menu quits the
app.

A game that finishes by itself returns to the menu as well. The Flipper has no
MODE or SLEEP key, so those two VMU buttons are not offered; a press of any
button wakes a game that has gone to sleep.
