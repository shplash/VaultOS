# Third-party notices

What this repository carries or fetches that it did not write, and the terms each
part comes under. The [Sustainable Use License](../LICENSE.md) covers the code
this project wrote; it does not relicense anything listed here. Every notice
that ships in the app is also in the app's own `Notices` folder, listed by
[Notices/README.txt](../os/ios/Notices/README.txt). Build-time-only parts (the
CMake toolchain) are listed here but are not in the app, so they have no
`Notices` copy.

Most code dependencies are **fetched at build time** at pinned revisions; only
their `CMakeLists.txt` wrapper and licence text live in this repository. That
is stated per part below — nothing fetched is "bundled as source" here.

## Fallout Community Edition engines

VaultOS is a modified version of Alexander Batalov's
[Fallout CE](https://github.com/alexbatalov/fallout1-ce) and
[Fallout 2 CE](https://github.com/alexbatalov/fallout2-ce) engines, under the
Sustainable Use License (see [LICENSE.md](../LICENSE.md), including its
licensor note). The Fallout 1 engine sources are carried in this tree under
`src/` with the launcher, iOS port and touch controls added here. The
Fallout 2 engine is fetched at build time by the top-level `CMakeLists.txt`,
pinned by full commit
(`e97087b9582f37075db347a89898887320753f8b`), and built as
`Fallout2Engine.framework`; only its engine sources are compiled, not its own
application bundle.

## SDL

[SDL](https://github.com/libsdl-org/SDL) **2.26.1**, under the zlib licence in
[sdl2/LICENSE](sdl2/LICENSE). Fetched at build time by
[sdl2/CMakeLists.txt](sdl2/CMakeLists.txt), pinned by full commit SHA
(`f17058b562c8a1090c0c996b42982721ace90903`, the commit the `release-2.26.1`
tag points at); the repository carries only the wrapper and the licence.

## fpattern

[fpattern](https://github.com/alexbatalov/fpattern) v1.9, under the MIT licence
in [fpattern/LICENSE](fpattern/LICENSE). Fetched at build time by
[fpattern/CMakeLists.txt](fpattern/CMakeLists.txt), pinned by full commit
(`8523173ec252c3b796fcdfca0fcc6329642fbbe3`); the repository carries only the
wrapper and the licence.

## adecode

[adecode](https://github.com/alexbatalov/adecode) 1.0.0 decodes the games' ACM
audio. It is fetched at build time by [adecode/CMakeLists.txt](adecode/CMakeLists.txt),
pinned by full commit (`e4a8b0f3b66826e0b7779a25d79df8497f8f8087`), under the
MIT licence in the app's `Notices/adecode-LICENSE.txt`.

## libarchive and liblzma

The importer unpacks 7z and RAR archives with [libarchive](https://github.com/libarchive/libarchive)
3.8.11, under the BSD 2-Clause licence in [libarchive/LICENSE](libarchive/LICENSE),
and decodes their LZMA streams with xz's [liblzma](https://github.com/tukaani-project/xz)
5.8.4, under 0BSD. Both are fetched at build time and built from source by
[libarchive/CMakeLists.txt](libarchive/CMakeLists.txt), pinned by versioned
URL and SHA256 checksum.

## zlib

zlib is **not** carried or fetched: the app links the zlib that ships with the
iOS SDK (`-lz`), under the zlib licence in the app's
`Notices/zlib-LICENSE.txt`.

## ios-cmake toolchain

`cmake/toolchain/ios.toolchain.cmake` is the vendored
[ios-cmake](https://github.com/leetal/ios-cmake) toolchain, under the
BSD-3-Clause licence; its copyright and licence header is retained at the top
of the file. It is a build-time tool only and does not ship in the app.

## github-mark

The launcher's GitHub mark, from [Primer Octicons](https://github.com/primer/octicons):
`mark-github-24.svg`. Copyright GitHub, Inc., under the MIT licence. It is a
vector asset in `os/ios/AppIcon.xcassets`, so the launcher needs no network to
draw it.

## donate-mark

The `donate-heart` icon, from [Boxicons](https://github.com/atisawd/boxicons) by way of
[SVG Repo](https://www.svgrepo.com/svg/334622/donate-heart/), under CC BY 4.0. The
attribution that licence asks for is in [boxicons/LICENSE](boxicons/LICENSE).

## Anton

`assets/fonts/Anton-Regular.ttf` is the launcher's display face, under the SIL
Open Font License. Its notice sits beside the font in
[assets/fonts/OFL.txt](../assets/fonts/OFL.txt) and ships in the app as
`Notices/OFL.txt` (once; the font glob no longer bundles a second copy).

## Artwork

`assets/artwork/` holds one still from each game (`fallout1.webp`,
`fallout2.jpeg`), used only to name the two games in the launcher and shipped
in the IPA for that purpose. The stills belong to Bethesda Softworks; this is
an unofficial fan project, not affiliated with Bethesda or Interplay (see the
note at the end of the README). No licence for the stills is recorded in this
repository beyond that attribution.

## Music

`assets/audio/intro music.mp3` is the music the launcher plays. **Its
provenance and licence are not recorded anywhere in this repository**, so no
claim is made here that it needs no attribution: that was asserted previously
without a source. The repository owner should confirm where the track came
from and under what terms it may be redistributed, and record that here (and
in `Notices/` if attribution is required) before relying on it.
