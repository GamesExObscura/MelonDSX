# melonDSX update checks

Use **Help → Check for updates...** for a manual check. melonDSX also checks
once per application launch, after the initial game-opening dialogs finish.
Opening separate screens or additional local instances in the same process
does not create additional automatic checks.

A newer stable release produces one startup notification. The automatic
notification is nonmodal, does not request keyboard focus, and waits for an
existing modal dialog to close. It does not pause emulation. Current versions,
offline checks, API errors and unpublished repositories stay quiet at startup.
A manual check explains the result, including when no public release exists.
Repeated clicks during a request share that request.

**Open release page** opens the release on GitHub in the user's browser.
The checker does not download, install or run an update, and does not modify
saves or configuration. Install the full release ZIP with its DLLs and plugins
when updating, and retain the existing portable profile and game data.

## Release source and version

The only update source is
[GamesExObscura/MelondsX](https://github.com/GamesExObscura/MelondsX), using
`https://api.github.com/repos/GamesExObscura/MelondsX/releases/latest`.
The repository and a published stable release must be public for unauthenticated
users to check it. Before publication, GitHub returns 404; this is handled as
no public release, not as evidence that the installed build is up to date.
Commits and source uploads alone do not constitute an application release.

melonDSX's current release version is **1.1.0**. It is independent of the
upstream melonDS **1.1** engine version, which remains credited in About.
The window title, About, Windows file metadata and update checker use the
fork release version.

For this release:

1. Publish the repository at the address above.
2. Publish a stable GitHub Release tagged **v1.1.0** and attach
   `melonDSX-Windows-x64.zip`.
3. For the next release, change `MELONDSX_VERSION` in the root CMake file
   to **1.1.1**, rebuild and package it, then publish **v1.1.1** as the latest
   stable release with the new ZIP. Users running 1.1.0 will be notified.

The build version can also be supplied with
`cmake -S . -B build -DMELONDSX_VERSION=1.1.0`. Update the source default for
published releases so source builds report the same version. GitHub tags
must be numeric versions such as `v1.0.1` or `1.0.1`; comparison is numeric,
so 1.10.0 sorts after 1.9.0. Drafts, prereleases, invalid versions and older
releases do not produce a startup update notification.

## Networking and Windows packaging

Checks use Qt's existing asynchronous network support on the UI event loop,
with a ten-second timeout and a one-MiB response limit. The emulation loop,
input processing, audio and multiplayer transports are unchanged. HTTPS
certificate verification is kept enabled. Redirects are not followed, and
release links are constructed from the fixed repository and validated tag;
URLs embedded in API JSON are not opened. Requests contain the application
version and normal GitHub API headers, with no ROM/save data, room addresses,
passphrases or authentication tokens.

The Windows ZIP includes `plugins/tls/qschannelbackend.dll` from the matching
Qt installation. It uses Windows TLS and the system certificate store, so no
separate OpenSSL installation is required. Keep this plugin with the release.

Validation covers numeric comparison, drafts/prereleases, malformed responses,
rate limits, missing releases, network/TLS errors, response limits, fixed
repository links, manual-check coalescing, one-time startup behavior and
notification timing. Private offscreen frontend tests verify the actual Help
action, separate screens and continued game frames. A live verified HTTPS
request confirms the unpublished-repository case. New-release notifications
are tested with simulated GitHub responses until a newer public release exists.
