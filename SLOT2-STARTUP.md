# Slot-2 startup setup

When opening a recognized dual-slot DS game, melonDSX asks whether to use a
GBA cartridge. **Yes** opens the GBA ROM browser. After selecting a ROM, the
normal cartridge loader reads its corresponding save and then boots the DS
game. **No** skips the GBA game and uses the title's accessory preset, if it
has one, or an empty slot. **Cancel** abandons the launch and resumes the
previous game. Canceling the browser returns to the question.

**Config → Interface settings → Show Slot-2 startup prompt** turns this
question on or off for all games. It is enabled by default and is remembered
after restarting. With it off, accessory presets still apply, and an already
inserted GBA game is retained when starting a title that would ask for one.
The checkbox is saved with **OK**; **Cancel** leaves its previous value.
Manual cartridge selection remains available.

The former hot swap hotkey now toggles the separate **Easy Piano virtual
keyboard**. Its binding is labelled **Toggle Easy Piano keyboard** under
**Config → Input and hotkeys → General hotkeys**. Existing keyboard and
controller assignments carry over. Press once to show the keyboard and again
to hide it. The Easy Piano accessory must already be inserted, usually by
the game's startup preset. The hotkey does not replace the current cartridge.
**File → Hot swap GBA slot...** still opens the cartridge selection dialog.

The question, browser, drive selection and archive-member selection work
with the controller's **D-pad** and configured DS **A/B/X** buttons. Sticks
do not navigate these menus. The question uses A to choose and B to cancel
the launch. In the browser X opens the drive list.

Recognized accessory titles insert their accessory before boot without a
question. The built-in catalog uses US cartridge IDs, including US releases
shared with other regions. It supplies presets for supported rumble titles,
the DS Browser's memory expansion, Tony Hawk's Motion, Easy Piano, Guitar
Hero/Band Hero and Lunar Knights' solar sensor. Inserting an accessory does
not automatically open the optional Easy Piano keyboard window or change
your input bindings.

Open a DS game, then use **File → GBA slot startup preset...** to save a
different choice for that game:

- Automatic: use the built-in rule where available.
- Empty slot: start without a Slot-2 cartridge and without a question.
- Ask for a GBA cartridge: show the question even for an unlisted title.
- Keep manually inserted cartridge: preserve the current Slot-2 cartridge.
- An accessory: insert that accessory before the next launch.

Settings are stored in the existing portable profile by cartridge game code,
so renaming a ROM or loading it from an archive does not lose its preset.
Homebrew without a retail code uses its file identity. Saved presets apply
when loading the game again, including command-line launches from frontends
such as LaunchBox. Ordinary resets retain the current Slot-2 cartridge and
do not show the question again.

An explicitly supplied GBA cartridge on the command line takes priority over
startup presets and skips the question. Slot-2 setup is bypassed in DSi mode.
Unlisted games retain existing manually inserted cartridges; a previous
automatically selected accessory is cleared rather than carried into an
unrelated game. Manual insertion and the existing hot swap menu remain
available. Games that inspect Slot-2 only at startup may need a reset after
a manual swap. Only one cartridge or accessory occupies Slot-2 at a time.

## Implementation and validation

Startup setup is confined to the Qt frontend's game-opening paths. It reads
a small ROM header, including from archives and Zstandard streams, and uses
the existing emulator-thread cartridge operations. It does not alter the
emulation loop, controller input processing, audio or multiplayer transport.
Pending GBA saves use the existing checked flush before replacement.

The catalog combines cartridge identity metadata from
[libretro's No-Intro database](https://github.com/libretro/libretro-database/blob/master/metadat/no-intro/Nintendo%20-%20Nintendo%20DS.dat),
its [rumble metadata](https://github.com/libretro/libretro-database/blob/master/metadat/rumble/Nintendo%20-%20Nintendo%20DS.dat),
and dual-slot/Guitar Grip feature data from the GPL-3.0-or-later
[DSperate compatibility catalog](https://github.com/beebono/DSperate/blob/main/src/core/slot2/compat.cpp).
The built-in table is a recognition list, not a claim that every listed
game's individual bonus has been tested. Per-game overrides cover additional
titles and can suppress an unwanted question.

Automated frontend checks use copied Mario Kart DS, Pearl, Easy Piano,
Tony Hawk's Motion and Super Princess Peach ROMs, with copied Pokémon saves.
They cover controller selection, cancellation, preset persistence, archive
and compressed loading, explicit GBA overrides and all accessory types.
They verify cartridge setup and running frames, not completion of every
game's accessory activities. Screen capture is not used.
