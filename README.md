# melonDSX

<p align="center"><img src="res/melonDSX.png" alt="melonDSX" width="160"></p>

melonDSX is a Windows build of the melonDS Nintendo DS emulator (version 1.1) with extra features for local play, private rooms and handheld second-screen streaming.

## Credits

melonDSX is a separate build derived from melonDS, created by Arisotura (StapleButter) and the melonDS developers and contributors. Their work is the foundation of this project, and their copyright notices, license and full commit history are kept. melonDSX is not an official melonDS release and is not affiliated with or supported by the melonDS project, so please do not ask them for help with it.

The Wii–DS Link, private-room and related work builds on a community fork of melonDS by ATEMVEGETA. Thank you to them as well.

## Download

Get the latest zip from [Releases](../../releases), extract the **entire** zip into a folder, and run `melonDSX.exe`. Keep the DLLs and the `plugins` folder beside it. Your settings are stored in the `portable` folder (`portable/melonDS.toml`, the same format as melonDS). To update, copy that file into the new folder.

## What's different from melonDS

- **Double Shot:** stream the bottom screen to a Windows handheld, with touch, motion, rumble, microphone and DSi camera routing, controller mapping and audio on both the PC and the handheld. See [DOUBLE-SHOT.md](DOUBLE-SHOT.md).
- **DoubleShot GamePad Edition:** use a real Wii U GamePad (through an ESP32-C5-Zero adapter) as the full bottom screen, with touch, corrected microphone delivery, supported DS rumble and motion, and DSi camera input. See [GAMEPAD-EDITION.md](GAMEPAD-EDITION.md).
- **Private rooms:** System > Multiplayer > Private Room connects directly by IP address and a shared passphrase. Choose Wii–DS (with a matching DolphinX Wii–DS Link build), DS–DS for two players with separate game copies, or DS Download Play for single-card play. See [WII-DS.md](WII-DS.md).
- Individual input mapping controls, with L2/R2 triggers available to hotkeys.
- Saved fullscreen placement, bottom-screen rotation that keeps touch aligned, and opaque black fullscreen menus.
- Direct launch of installed DSiWare titles.
- Easy Piano and Guitar Grip accessory support, and a Slot-2 startup catalog ([SLOT2-STARTUP.md](SLOT2-STARTUP.md)).
- Update check: **Help > Check for updates...** and a quiet check at startup. It only opens the release page and never installs anything. See [UPDATES.md](UPDATES.md).

## Known limits

- Windows x64 only.
- Use one Double Shot emulator at a time, because hosts share the connection port.
- Rumble and motion were confirmed on a handheld. DSi camera routing has offline test coverage, and physical camera testing is still open.
- Camera-dependent games need a DSi configuration and a compatible capture device.

## What you must provide

No games, BIOS, firmware or saves are included. Firmware boot needs a dump from a DS or DS Lite. DS firmware from a DSi or 3DS only works for direct boot. Dump your own from hardware you own.

## Building

See [BUILD.md](BUILD.md) and [WII-DS-BUILD.md](WII-DS-BUILD.md). The Windows preset builds the Qt frontend as `melonDSX.exe`.

## Issues

Bug reports are welcome in this repository's Issues. Please say whether you used Double Shot, a private room or Wii–DS Link, and include your build version from Help > About.

## License

[GNU General Public License v3.0 or later](LICENSE), the same as melonDS. Third-party components keep their own licenses.
