# Double Shot

Windows builds include File > Double Shot setup. Pair the handheld's melonDSX
tab once, then use the normal input configuration. The remote SDL controller
is selected while connected and the D-pad is the default directional control.
The existing controller profile returns when the remote disconnects.
L2/R2 (LT/RT) are also exposed to the hotkey mapper as trigger axes, without
changing existing shoulder/button/stick mappings. Screen-rotation hotkeys keep
the streamed bottom screen and its touch coordinates aligned with the PC's
existing rotation. Portrait views preserve their aspect ratio with side bars.

The host supplies the bottom screen and audio, touch, microphone, supported
motion/rumble, and DSi camera routing. Rumble and motion were confirmed on the
Ally. Camera routing has offline coverage; physical camera testing remains open.
Camera-dependent games need a DSi configuration and a compatible capture device.

Use one Double Shot emulator host at a time because hosts share the connection
port. The shared receiver is a separate app. Existing connection records remain
in the emulator's portable/user configuration and are not included in packages.

This release includes opaque black top/fullscreen menus and dropdowns. Audio
plays on both the PC and Ally. The verified host fix drains complete audio
packets before video work, with a separate bounded queue to avoid worker-timer
starvation and shared-lock drops. Existing volume controls remain unchanged.
The shared receiver does not need updating for this host-side fix.

The transport dependencies are bundled in externals/double-shot; no sibling
workspace is required. Original SPDX/license notices are retained. Other host
platforms keep their existing input/video paths; this Windows transport is not
silently enabled there. No console firmware, NAND, game, save, key or pairing
record belongs in a release ZIP.
