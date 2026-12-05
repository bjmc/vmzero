# VMZero

A Sega VMU (Dreamcast memory card) emulator for the Flipper Zero. It plays the
small LCD games that ship inside VMU save files, drawn at 2x on the Flipper's
screen.

The emulator core is **psp/app/vmu_core.c** from
[PSP2DC](https://github.com/pleft/PSP2DC), itself derived from Falco Girgis's
[libevmu](https://github.com/gyrovorbis/libevmu). Both are MIT-licensed. The
Flipper front end, the canvas renderer and the splash screen are original to
this project.

## Playing

Games are Sega VMU save files with the .VMS extension. Copy them into
**apps_data/vmu** on the SD card; the app creates that folder on first run.
Launch VMZero from the Archive and choose **Select a game...**.

- D-pad steers.
- **Back** is the VMU's A button.
- **OK** is the VMU's B button.
- Hold **Back** for five seconds to leave a game and return to the menu.
- **Back** on the menu quits the app.

A game that finishes by itself returns to the menu, just as it would hand control
back to the Dreamcast BIOS. A game that puts itself to sleep is woken by any
button press. The Flipper has no MODE or SLEEP key, so those two VMU buttons are
not offered.

**Sound** is emulated: the VMU's 6-bit buzzer is mixed down and played through
the Flipper's speaker.

**Saves** work: a game's flash is written to a .sav file beside the .vms and
restored the next time that game is loaded.

## Compatibility

VMZero runs games from the standard VMU game library, including the ones built
into commercial save files. The VMU's clock is set from the Flipper's clock on
every load, so games that show a date or run on a calendar work.

What it cannot do is talk to a Dreamcast, so any game that synchronises with the
console -- unlocking content, or trading between a minigame and the main game --
behaves as it would on a card that has never been in a console.

## Notes

- Builds with uFBT against official firmware, API 88.2 or later.
- Everything runs on the Flipper itself; no companion app is needed.
