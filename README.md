<p align="center">
  <img src="assets/appicon.png" width="187" alt="VaultOS Icon">
</p>

<h1 align="center">VaultOS</h1>

<p align="center">
  Fallout and Fallout 2, on iOS
</p>

<p align="center">
  <a href="https://github.com/shplash/vaultos/stargazers">
    <img src="https://img.shields.io/github/stars/shplash/vaultos?style=for-the-badge&label=stars&color=729864">
  </a>

  <a href="https://raw.githubusercontent.com/shplash/shplash-repo/main/apps.json">
    <img src="https://img.shields.io/badge/AltSource-Get-729864?style=for-the-badge">
  </a>

  <br>

  <a href="https://github.com/shplash/vaultos/releases/latest">
    <img src="https://img.shields.io/github/v/release/shplash/vaultos?style=for-the-badge&label=release&color=0A84FF">
  </a>

  <a href="https://github.com/shplash/vaultos/releases/latest/download/VaultOS.ipa">
    <img src="https://img.shields.io/badge/Download-IPA-0A84FF?style=for-the-badge">
  </a>
</p>

## Features

- Both games in one app, each with its own install and saves
- Runs natively: no JIT, no entitlements
- Your own game files, from an archive or the game CD; it ships no game data
- Touch controls you can move, resize, fade and colour
- Language packs and savegame backups handled in the launcher
- New and improved mechanics to accommodate both a small screen and touch controls

## Install

1. Add the [AltStore source](https://raw.githubusercontent.com/shplash/shplash-repo/main/apps.json)
   to AltStore or SideStore, and install VaultOS from there.
2. Or get the latest [release](https://github.com/shplash/vaultos/releases) and sideload the IPA
   with AltStore, SideStore, Feather, LiveContainer or TrollStore.

If LiveContainer doesn't let you select the zip, try turning its **Fix File Picker** option on.

## Requirements

- iOS 14 or newer
- Your own copy of Fallout and/or Fallout 2. Nothing is included or downloaded.

## Building from source

VaultOS is an iOS app, so it builds on a Mac only. You need:

- macOS with **Xcode 16.4** (the version CI pins; other recent Xcodes will
  probably work, but 16.4 is the tested toolchain)
- **CMake 3.30 or newer** (CI runs CMake 4.x; `CMakeLists.txt` enforces the
  3.30 floor)
- A network connection for the first configure: SDL, fallout2-ce, adecode,
  fpattern, libarchive and xz are fetched at pinned revisions (see
  [third_party](third_party/README.md))

This is the configure command CI runs (`.github/workflows/build.yml`), with
the commit SHA filled in from your checkout and the CI run number left out —
locally the version defaults to 1.0, build 1:

```sh
cmake -B build -G Xcode \
  -D CMAKE_BUILD_TYPE=RelWithDebInfo \
  -D CMAKE_TOOLCHAIN_FILE=cmake/toolchain/ios.toolchain.cmake \
  -D PLATFORM=OS64 \
  -D DEPLOYMENT_TARGET=14.0 \
  -D ENABLE_BITCODE=0 \
  -D CMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -D VAULTOS_BUILD_SHA="$(git rev-parse HEAD)" \
  -D CMAKE_XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY="" \
  -D CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
  -D CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED=NO

cmake --build build --config RelWithDebInfo --parallel 3

# Package the unsigned IPA (build/vaultos.ipa) and check its contents:
(cd build && cpack -C RelWithDebInfo)
bash .github/scripts/verify-ipa.sh build/vaultos.ipa
```

The bitcode, policy-version and signing settings above are also the defaults
in `CMakeLists.txt`, so a shorter configure with just the toolchain and
`PLATFORM=OS64` produces the same build; they are shown because they are what
CI passes. A release build additionally passes `-D VAULTOS_VERSION=<tag>`
(e.g. `v1.0.1`) and `-D VAULTOS_BUILD=<build number>` (CI uses a UTC `YYYYMMDDHHMM` timestamp, monotonic across workflows); the version is validated
at configure time and must be one to three dot-separated numbers, optionally
`v`-prefixed.

Two deliberate properties of the result:

- **Unsigned.** No signing identity, no entitlements. The IPA is meant to be
  resigned on install by AltStore, SideStore, Feather or LiveContainer.
- **Symbolised.** The executable exports its symbols and is not stripped,
  because the Fallout 2 engine framework resolves SDL from the executable at
  load time instead of carrying a second copy. Internal names and paths are
  therefore visible in every IPA.

The host tests need no iOS SDK: `bash .github/scripts/run-tests.sh`.

## Game files

Import the game once: a ZIP, 7z or RAR of the game folder, or the game CD as an
ISO, IMG, BIN or CUE. Either the folder itself, or one folder around it
(`Fallout/`, `Fallout2/`).

| Game | The game files |
| --- | --- |
| **Fallout** | `master.dat` `critter.dat` `data/` |
| **Fallout 2** | `master.dat` `critter.dat` `patch000.dat` `data/` |

Each game keeps its own files and saves: `Documents/` for Fallout,
`Documents/Fallout2/` for Fallout 2, both show up in the Files app. Saves live in
`data/SAVEGAME` inside that folder, one `SLOT01`, `SLOT02`… per save.

## In the launcher

- **IMPORT GAME** takes the game from an archive or from its disc
- **LANGUAGE FILES** adds a translation pack you supply
- **BACK UP** writes a numbered backup into `Backups/` in the game's folder and opens the share sheet in case you want it elsewhere, **IMPORT** restores one

## Notes

Unofficial. Fallout is a trademark of Bethesda Softworks, not affiliated with
Bethesda or Interplay.

VaultOS is a modified version of Alexander Batalov's Fallout Community Edition
engines ([Fallout CE](https://github.com/alexbatalov/fallout1-ce),
[Fallout 2 CE](https://github.com/alexbatalov/fallout2-ce)).

The code is under the [Sustainable Use License](LICENSE.md). Every third-party
part, and its notice, is in [third_party](third_party/README.md) and in the app's
`Notices` folder.

## Support

<p align="left">
  <a href="https://ko-fi.com/shplash">
    <img src="https://img.shields.io/badge/ko--fi-Support-FF5E5B?style=for-the-badge" alt="Support on Ko-fi">
  </a>
</p>

Support this projects development as well as future projects :)
