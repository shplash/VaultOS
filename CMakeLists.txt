# 3.30 is the real floor, not the oldest CMake that can parse this file:
# CMP0169 (introduced in 3.30) governs the FetchContent_Populate pattern used
# for SDL, libarchive/xz and fallout2-ce below, and the Swift/Xcode-generator
# support this build relies on is only exercised on recent CMake. CI runs
# CMake 4.x on the macOS runner, which satisfies this; SDL 2.26.1's own older
# cmake_minimum_required is kept working by CMAKE_POLICY_VERSION_MINIMUM
# (defaulted below, and also passed explicitly by CI).
cmake_minimum_required(VERSION 3.30)

set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

# ---------------------------------------------------------------------------
# CI-matching defaults
#
# A local configure should produce the build CI produces, so the settings CI
# used to be the only place to pass are defaulted here. Every one is set only
# when the caller has not already defined it, so an explicit -D on the command
# line (as CI passes) always wins.
# ---------------------------------------------------------------------------

# The vendored ios-cmake toolchain enables bitcode by default; CI builds
# without it (bitcode is deprecated and the sideload resigning flow does not
# use it). The toolchain reads ENABLE_BITCODE while project() loads it, so the
# default has to be in the cache before project() below.
if(NOT DEFINED ENABLE_BITCODE)
    set(ENABLE_BITCODE OFF CACHE BOOL "Enable bitcode (off, matching CI)")
endif()

# CMake 4 dropped compatibility with cmake_minimum_required below 3.5, which
# SDL 2.26.1 still declares. Default the policy-version floor CI passes so a
# local CMake 4 configure gets past SDL's subdirectory. Ignored by older
# CMake, which does not know the variable.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM "3.5" CACHE STRING
        "Minimum policy version for fetched dependencies (SDL 2.26.1)")
endif()

# Unsigned by design: the IPA is sideloaded and resigned by AltStore,
# SideStore, Feather or LiveContainer with the installer's own identity, and
# the app needs no entitlements. Default signing off exactly as CI passes it;
# a developer who wants a signed device build overrides these with -D.
if(NOT DEFINED CMAKE_XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY)
    set(CMAKE_XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "" CACHE STRING
        "Code signing identity (empty: unsigned, matching CI)")
endif()
if(NOT DEFINED CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED)
    set(CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO" CACHE STRING
        "Allow code signing (NO: unsigned, matching CI)")
endif()
if(NOT DEFINED CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED)
    set(CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED "NO" CACHE STRING
        "Require code signing (NO: unsigned, matching CI)")
endif()

set(EXECUTABLE_NAME vaultos)

# VaultOS is an iOS application: the launcher and both engines ship in one app.
# Configure it with the iOS toolchain; there is no desktop or Android target.
if(NOT IOS AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "ios\\.toolchain\\.cmake")
    message(FATAL_ERROR "VaultOS is built for iOS only: pass -D CMAKE_TOOLCHAIN_FILE=cmake/toolchain/ios.toolchain.cmake -D PLATFORM=OS64.")
endif()

# SwiftUI requires iOS 14 (SwiftUI is 13, file importers are 14). The ios-cmake
# toolchain reads DEPLOYMENT_TARGET and otherwise defaults to iOS 11, so set
# both that and CMake's own deployment target.
set(DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum iOS deployment target")
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "")
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "")

project(${EXECUTABLE_NAME})

# The launcher UI is written in Swift.
set(CMAKE_Swift_LANGUAGE_VERSION 5)
enable_language(Swift)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED YES)
set(CMAKE_CXX_EXTENSIONS NO)

# ---------------------------------------------------------------------------
# Version: one source for the app bundle and the Fallout 2 framework
#
# CI names a release by its tag (-D VAULTOS_VERSION=v1.0.1) and a build by its
# UTC timestamp build number (-D VAULTOS_BUILD=<n>). Both are validated here, at configure
# time, so a tag Apple would reject (release-1.0, v1.0.1.2, v1.0-rc1) fails
# in seconds instead of after the full build. The normalised values below are
# the only version numbers the bundles use; nothing else hardcodes one.
#
# With neither passed (a local build) the defaults are 1.0 / 1: valid bundle
# versions that make no claim to be a particular release.
# ---------------------------------------------------------------------------
set(VAULTOS_VERSION "" CACHE STRING
    "Release version, e.g. 1.0.1 or v1.0.1 (CI passes the release tag)")
set(VAULTOS_BUILD "" CACHE STRING
    "Build number (CI passes a UTC YYYYMMDDHHMM timestamp)")

if(VAULTOS_VERSION)
    string(REGEX REPLACE "^[vV]" "" VAULTOS_MARKETING_VERSION "${VAULTOS_VERSION}")
    # (CMake's regex engine has no {0,2} intervals, hence the two optional
    # groups: this is ^[0-9]+(\.[0-9]+){0,2}$.)
    if(NOT VAULTOS_MARKETING_VERSION MATCHES "^[0-9]+(\\.[0-9]+)?(\\.[0-9]+)?$")
        message(FATAL_ERROR
            "VAULTOS_VERSION '${VAULTOS_VERSION}' is not a valid bundle version: "
            "expected one to three dot-separated numbers, optionally prefixed "
            "with 'v' (e.g. v1.0.1).")
    endif()
else()
    set(VAULTOS_MARKETING_VERSION "1.0")
endif()

if(VAULTOS_BUILD)
    if(NOT VAULTOS_BUILD MATCHES "^[0-9]+(\\.[0-9]+)?(\\.[0-9]+)?$")
        message(FATAL_ERROR
            "VAULTOS_BUILD '${VAULTOS_BUILD}' is not a valid build number: "
            "expected one to three dot-separated numbers (CI passes the "
            "workflow run number).")
    endif()
    set(VAULTOS_BUILD_NUMBER "${VAULTOS_BUILD}")
else()
    set(VAULTOS_BUILD_NUMBER "1")
endif()

option(ASAN "Enable address sanitizer" OFF)
option(UBSAN "Enable undefined behaviour sanitizer" OFF)

add_executable(${EXECUTABLE_NAME} MACOSX_BUNDLE)

# PRIVATE, not PUBLIC: nothing links against the executable, so these flags
# are for this target only and must not leak into anything that ever does.
# (The Fallout 2 framework is a separate target and is not sanitised by these
# options; the host tests apply their own in tests/CMakeLists.txt.)
if(ASAN)
    target_compile_options(${EXECUTABLE_NAME} PRIVATE "-fsanitize=address;-fsanitize-recover=address")
    target_link_options(${EXECUTABLE_NAME} PRIVATE "-fsanitize=address;-fsanitize-recover=address")
endif()
if(UBSAN)
    target_compile_options(${EXECUTABLE_NAME} PRIVATE "-fsanitize=undefined")
    target_link_options(${EXECUTABLE_NAME} PRIVATE "-fsanitize=undefined")
endif()

target_include_directories(${EXECUTABLE_NAME} PUBLIC src)

# The commit this build came from, so the engine log can name the source it was
# made from. Passed by CI as -D VAULTOS_BUILD_SHA=<sha>; empty in a local build.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/os/ios/engine/vaultos_build_sha.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/vaultos_build_sha.h"
    @ONLY
)
target_include_directories(${EXECUTABLE_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# ---------------------------------------------------------------------------
# Fallout 1 CE engine
#
# The launcher is the executable and the Fallout 1 engine is linked into it,
# entered through os/ios/engine/engine_fallout1.cc. SDL_main lives in
# os/ios/host/HostMain.mm: the launcher runs first, then the chosen engine.
# ---------------------------------------------------------------------------

set(FALLOUT1_ENGINE_SOURCES
    "src/game/actions.cc"
    "src/game/actions.h"
    "src/game/amutex.cc"
    "src/game/amutex.h"
    "src/game/anim.cc"
    "src/game/anim.h"
    "src/game/art.cc"
    "src/game/art.h"
    "src/game/automap.cc"
    "src/game/automap.h"
    "src/game/bmpdlog.cc"
    "src/game/bmpdlog.h"
    "src/game/cache.cc"
    "src/game/cache.h"
    "src/game/combat_defs.h"
    "src/game/combat.cc"
    "src/game/combat.h"
    "src/game/combatai.cc"
    "src/game/combatai.h"
    "src/game/config.cc"
    "src/game/config.h"
    "src/game/credits.cc"
    "src/game/credits.h"
    "src/game/critter.cc"
    "src/game/critter.h"
    "src/game/cycle.cc"
    "src/game/cycle.h"
    "src/game/display.cc"
    "src/game/display.h"
    "src/game/editor.cc"
    "src/game/editor.h"
    "src/game/elevator.cc"
    "src/game/elevator.h"
    "src/game/endgame.cc"
    "src/game/endgame.h"
    "src/game/fontmgr.cc"
    "src/game/fontmgr.h"
    "src/game/game_vars.h"
    "src/game/game.cc"
    "src/game/game.h"
    "src/game/gconfig.cc"
    "src/game/gconfig.h"
    "src/game/gdebug.cc"
    "src/game/gdebug.h"
    "src/game/gdialog.cc"
    "src/game/gdialog.h"
    "src/game/gmemory.cc"
    "src/game/gmemory.h"
    "src/game/gmouse.cc"
    "src/game/gmouse.h"
    "src/game/gmovie.cc"
    "src/game/gmovie.h"
    "src/game/graphlib.cc"
    "src/game/graphlib.h"
    "src/game/gsound.cc"
    "src/game/gsound.h"
    "src/game/heap.cc"
    "src/game/heap.h"
    "src/game/intface.cc"
    "src/game/intface.h"
    "src/game/inventry.cc"
    "src/game/inventry.h"
    "src/game/item.cc"
    "src/game/item.h"
    "src/game/light.cc"
    "src/game/light.h"
    "src/game/lip_sync.cc"
    "src/game/lip_sync.h"
    "src/game/loadsave.cc"
    "src/game/loadsave.h"
    "src/game/main.cc"
    "src/game/main.h"
    "src/game/mainmenu.cc"
    "src/game/mainmenu.h"
    "src/game/map_defs.h"
    "src/game/map.cc"
    "src/game/map.h"
    "src/game/message.cc"
    "src/game/message.h"
    "src/game/moviefx.cc"
    "src/game/moviefx.h"
    "src/game/object_types.h"
    "src/game/object.cc"
    "src/game/object.h"
    "src/game/options.cc"
    "src/game/options.h"
    "src/game/palette.cc"
    "src/game/palette.h"
    "src/game/party.cc"
    "src/game/party.h"
    "src/game/perk_defs.h"
    "src/game/perk.cc"
    "src/game/perk.h"
    "src/game/pipboy.cc"
    "src/game/pipboy.h"
    "src/game/protinst.cc"
    "src/game/protinst.h"
    "src/game/proto_types.h"
    "src/game/proto.cc"
    "src/game/proto.h"
    "src/game/queue.cc"
    "src/game/queue.h"
    "src/game/reaction.cc"
    "src/game/reaction.h"
    "src/game/roll.cc"
    "src/game/roll.h"
    "src/game/scripts.cc"
    "src/game/scripts.h"
    "src/game/safe_text.h"
    "src/game/select.cc"
    "src/game/select.h"
    "src/game/selfrun.cc"
    "src/game/selfrun.h"
    "src/game/sfxcache.cc"
    "src/game/sfxcache.h"
    "src/game/sfxlist.cc"
    "src/game/sfxlist.h"
    "src/game/skill_defs.h"
    "src/game/skill.cc"
    "src/game/skill.h"
    "src/game/skilldex.cc"
    "src/game/skilldex.h"
    "src/game/stat_defs.h"
    "src/game/stat.cc"
    "src/game/stat.h"
    "src/game/textobj.cc"
    "src/game/textobj.h"
    "src/game/tile.cc"
    "src/game/tile.h"
    "src/game/trait.cc"
    "src/game/trait.h"
    "src/game/version.cc"
    "src/game/version.h"
    "src/game/wordwrap.cc"
    "src/game/wordwrap.h"
    "src/game/worldmap_walkmask.cc"
    "src/game/worldmap_walkmask.h"
    "src/game/worldmap.cc"
    "src/game/worldmap.h"
    "src/int/audio.cc"
    "src/int/audio.h"
    "src/int/audiof.cc"
    "src/int/audiof.h"
    "src/int/datafile.cc"
    "src/int/datafile.h"
    "src/int/dialog.cc"
    "src/int/dialog.h"
    "src/int/export.cc"
    "src/int/export.h"
    "src/int/intlib.cc"
    "src/int/intlib.h"
    "src/int/intrpret.cc"
    "src/int/intrpret.h"
    "src/int/memdbg.cc"
    "src/int/memdbg.h"
    "src/int/mousemgr.cc"
    "src/int/mousemgr.h"
    "src/int/movie.cc"
    "src/int/movie.h"
    "src/int/nevs.cc"
    "src/int/nevs.h"
    "src/int/pcx.cc"
    "src/int/pcx.h"
    "src/int/region.cc"
    "src/int/region.h"
    "src/int/share1.cc"
    "src/int/share1.h"
    "src/int/sound.cc"
    "src/int/sound.h"
    "src/int/support/intextra.cc"
    "src/int/support/intextra.h"
    "src/int/widget.cc"
    "src/int/widget.h"
    "src/int/window.cc"
    "src/int/window.h"
    "src/plib/assoc/assoc.cc"
    "src/plib/assoc/assoc.h"
    "src/plib/color/color.cc"
    "src/plib/color/color.h"
    "src/plib/db/db.cc"
    "src/plib/db/db.h"
    "src/plib/db/lzss.cc"
    "src/plib/db/lzss.h"
    "src/plib/gnw/button.cc"
    "src/plib/gnw/button.h"
    "src/plib/gnw/debug.cc"
    "src/plib/gnw/debug.h"
    "src/plib/gnw/dxinput.cc"
    "src/plib/gnw/dxinput.h"
    "src/plib/gnw/grbuf.cc"
    "src/plib/gnw/grbuf.h"
    "src/plib/gnw/input.cc"
    "src/plib/gnw/input.h"
    "src/plib/gnw/gnw_types.h"
    "src/plib/gnw/gnw.cc"
    "src/plib/gnw/gnw.h"
    "src/plib/gnw/intrface.cc"
    "src/plib/gnw/intrface.h"
    "src/plib/gnw/kb.cc"
    "src/plib/gnw/kb.h"
    "src/plib/gnw/memory.cc"
    "src/plib/gnw/memory.h"
    "src/plib/gnw/mouse.cc"
    "src/plib/gnw/mouse.h"
    "src/plib/gnw/rect.cc"
    "src/plib/gnw/rect.h"
    "src/plib/gnw/svga_types.h"
    "src/plib/gnw/svga.cc"
    "src/plib/gnw/svga.h"
    "src/plib/gnw/text.cc"
    "src/plib/gnw/text.h"
    "src/plib/gnw/vcr.cc"
    "src/plib/gnw/vcr.h"
    "src/plib/gnw/winmain.h"
    "src/movie_lib.cc"
    "src/movie_lib.h"
)

set(FALLOUT1_RUNTIME_SOURCES
    "src/audio_engine.cc"
    "src/audio_engine.h"
    "src/fps_limiter.cc"
    "src/fps_limiter.h"
    "src/platform_compat.cc"
    "src/platform_compat.h"
    "src/pointer_registry.cc"
    "src/pointer_registry.h"
    "src/plib/gnw/touch.cc"
    "src/plib/gnw/touch.h"
)

target_sources(${EXECUTABLE_NAME} PUBLIC
    ${FALLOUT1_ENGINE_SOURCES}
    ${FALLOUT1_RUNTIME_SOURCES}
)

if(IOS)
    # The launcher application owns the process entry point (os/ios/host) and
    # links the Fallout 1 engine through its adapter. src/platform/ios/paths.mm
    # is replaced by engine_paths.cc, which returns the installation the
    # launcher selected instead of always using the Documents folder.
    target_sources(${EXECUTABLE_NAME} PUBLIC
        "src/platform/ios/paths.h"
        "src/launcher/launcher.h"
        "src/launcher/launcher_archive.cc"
        "src/launcher/launcher_archive.h"
        "src/launcher/launcher_core.cc"
        "src/launcher/launcher_disc.cc"
        "src/launcher/launcher_disc.h"
        "os/ios/host/HostMain.mm"
        "os/ios/host/host.h"
        "os/ios/engine/engine_glue.cc"
        "os/ios/engine/engine_glue.h"
        "os/ios/engine/engine_paths.cc"
        "os/ios/engine/engine_present.h"
        "os/ios/engine/engine_present.mm"
        "os/ios/engine/engine_fallout1.cc"
        "os/ios/engine/engine_fallout1_globals.cc"
        "os/ios/engine/fallout_engine.h"
        "os/ios/launcher/LauncherBridge.mm"
        "os/ios/launcher/LauncherHost.swift"
        "os/ios/launcher/LauncherModel.swift"
        "os/ios/launcher/LauncherText.swift"
        "os/ios/launcher/LauncherView.swift"
        "os/ios/launcher/VaultTheme.swift"
    )

    target_include_directories(${EXECUTABLE_NAME} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/os/ios"
        "${CMAKE_CURRENT_SOURCE_DIR}/os/ios/engine"
    )

    target_link_libraries(${EXECUTABLE_NAME} z)
    target_link_libraries(${EXECUTABLE_NAME} "-framework Metal" "-framework QuartzCore" "-framework UIKit")
endif()

if(APPLE)
    if(IOS)
        # Any MP3 in assets/audio is bundled as a theme track, so a song can be
        # dropped in without editing this list. The launcher looks for
        # "fallout1 music" for Fallout, "fallout2 music" for Fallout 2, and
        # "intro music" as the shared fallback used by any game without a theme of
        # its own.
        file(GLOB MUSIC_RESOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/audio/*.mp3")
        file(GLOB FONT_RESOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/fonts/*")
        # The font's OFL notice travels once, as Notices/OFL.txt below; the
        # copy beside the font in the source tree is not bundled a second
        # time at the bundle root.
        list(REMOVE_ITEM FONT_RESOURCES "${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt")

        set(RESOURCES
            "os/ios/AppIcon.xcassets"
            "os/ios/LaunchScreen.storyboard"
            # Apple's privacy manifest: it has to land in the .app root,
            # which is where MACOSX_PACKAGE_LOCATION "Resources" puts these
            # on iOS (the artwork below is verified at the bundle root).
            "os/ios/PrivacyInfo.xcprivacy"
            # The home screen artwork for each game, bundled so the launcher
            # needs no network to show it. These names are the ones
            # LauncherView's artwork(for:) asks the bundle for.
            "${CMAKE_SOURCE_DIR}/assets/artwork/fallout1.webp"
            "${CMAKE_SOURCE_DIR}/assets/artwork/fallout2.jpeg"
            ${MUSIC_RESOURCES}
            ${FONT_RESOURCES}
        )

        target_sources(${EXECUTABLE_NAME} PUBLIC ${RESOURCES})
        set_source_files_properties(${RESOURCES} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")

        # The licences the app has to hand out with itself, in their own folder.
        file(GLOB NOTICE_RESOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/os/ios/Notices/*")
        target_sources(${EXECUTABLE_NAME} PUBLIC ${NOTICE_RESOURCES})
        set_source_files_properties(${NOTICE_RESOURCES} PROPERTIES MACOSX_PACKAGE_LOCATION "Notices")

        set_target_properties(${EXECUTABLE_NAME} PROPERTIES
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/os/ios/Info.plist"
            XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME "AppIcon"
            XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.shplash.vaultos"
            XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
            # The Fallout 2 framework resolves SDL through the executable's
            # exported symbols, so those symbols must survive into the IPA.
            # That is deliberate symbol exposure (see the ENABLE_EXPORTS note
            # below and the README): internal names and paths ship in every
            # IPA because the framework binds to this image's SDL at load.
            XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT "NO"
            Swift_MODULE_NAME "VaultOS"
            XCODE_ATTRIBUTE_PRODUCT_MODULE_NAME "VaultOS"
            XCODE_ATTRIBUTE_SWIFT_VERSION "5.0"
            XCODE_ATTRIBUTE_SWIFT_OBJC_BRIDGING_HEADER "${CMAKE_SOURCE_DIR}/src/launcher/launcher.h"
            # Shown in Settings and under the home screen icon. From the
            # single validated source above, so the app and the framework
            # cannot drift apart.
            XCODE_ATTRIBUTE_MARKETING_VERSION "${VAULTOS_MARKETING_VERSION}"
            XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "${VAULTOS_BUILD_NUMBER}"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${VAULTOS_MARKETING_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${VAULTOS_BUILD_NUMBER}"
        )

        set(MACOSX_BUNDLE_BUNDLE_NAME "VaultOS")
        set(MACOSX_BUNDLE_DISPLAY_NAME "VaultOS")
    endif()

    # Substituted into os/ios/Info.plist by CMake (${MACOSX_BUNDLE_*}).
    set(MACOSX_BUNDLE_GUI_IDENTIFIER "com.shplash.vaultos")
    set(MACOSX_BUNDLE_SHORT_VERSION_STRING "${VAULTOS_MARKETING_VERSION}")
    set(MACOSX_BUNDLE_BUNDLE_VERSION "${VAULTOS_BUILD_NUMBER}")
endif()

add_subdirectory("third_party/sdl2")

add_subdirectory("third_party/adecode")
target_link_libraries(${EXECUTABLE_NAME} adecode::adecode)

add_subdirectory("third_party/fpattern")
target_link_libraries(${EXECUTABLE_NAME} fpattern::fpattern)

# The importer unpacks 7z and RAR archives with libarchive.
add_subdirectory("third_party/libarchive")
target_link_libraries(${EXECUTABLE_NAME} archive::archive)

target_link_libraries(${EXECUTABLE_NAME} ${SDL2_LIBRARIES})
target_include_directories(${EXECUTABLE_NAME} PRIVATE ${SDL2_INCLUDE_DIRS})

if(IOS)
    # Fallout 2 CE is built as Fallout2Engine.framework and loaded with dlopen
    # only when the player selects it. Both engines define thousands of identical
    # C++ symbols (namespace fallout, global state, SDL entry points), so one
    # executable cannot hold both: the framework gives the second engine its own
    # image, globals and shutdown path, still inside this application.
    #
    # SDL is deliberately NOT duplicated: the executable owns the one SDL instance
    # and the UIKit classes it installs. Exporting the executable's symbols (and
    # force-loading all of SDL so none of it is dropped by the linker) lets the
    # framework bind to that same SDL, so the process has one event pump.
    #
    # This is intentional symbol exposure, not an oversight: ENABLE_EXPORTS,
    # -export_dynamic, -force_load SDL and STRIP_INSTALLED_PRODUCT=NO (above)
    # ship a fully symbolised executable, internal names and paths included,
    # because the framework resolves SDL from it at load time. The RelWithDebInfo
    # CI build keeps that debuggable too. Do not "fix" it by stripping without
    # giving the framework another way to bind SDL.
    set_target_properties(${EXECUTABLE_NAME} PROPERTIES ENABLE_EXPORTS TRUE)
    target_link_options(${EXECUTABLE_NAME} PRIVATE
        "-Wl,-export_dynamic"
        "-Wl,-force_load,$<TARGET_FILE:SDL2-static>"
    )

    include(FetchContent)

    # Pinned upstream revision:
    #   alexbatalov/fallout2-ce e97087b9582f37075db347a89898887320753f8b
    #     "Remove pause window", 2025-02-16
    FetchContent_Declare(fallout2_ce
        GIT_REPOSITORY "https://github.com/alexbatalov/fallout2-ce"
        GIT_TAG "e97087b9582f37075db347a89898887320753f8b"
        GIT_PROGRESS TRUE
    )

    FetchContent_GetProperties(fallout2_ce)
    if(NOT fallout2_ce_POPULATED)
        # Populate rather than MakeAvailable: upstream's CMakeLists builds a
        # second application bundle with its own SDL, which is the last thing
        # wanted here. CMP0169 turns the single-argument form into an error in
        # future CMake; keep it working on purpose.
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 OLD)
        endif()
        FetchContent_Populate(fallout2_ce)
    endif()

    if(NOT EXISTS "${fallout2_ce_SOURCE_DIR}/src/main.cc")
        message(FATAL_ERROR "Fallout 2 CE sources are missing from ${fallout2_ce_SOURCE_DIR}.")
    endif()

    # Only upstream's engine sources are wanted: its CMakeLists would build a
    # second application bundle with its own copies of SDL, zlib and fpattern.
    # Every translation unit under src/ is compiled except win32.cc, which owns
    # the standalone entry point and gProgramIsActive (the adapter provides
    # both), and platform/ios/paths.mm (a .mm file, provided by
    # engine_paths.cc).
    file(GLOB FALLOUT2_CE_SOURCES CONFIGURE_DEPENDS
        "${fallout2_ce_SOURCE_DIR}/src/*.cc"
    )
    list(REMOVE_ITEM FALLOUT2_CE_SOURCES
        "${fallout2_ce_SOURCE_DIR}/src/win32.cc"
        "${fallout2_ce_SOURCE_DIR}/src/main.cc"
        "${fallout2_ce_SOURCE_DIR}/src/movie.cc"
        "${fallout2_ce_SOURCE_DIR}/src/game_movie.cc"
        "${fallout2_ce_SOURCE_DIR}/src/combat.cc"
        "${fallout2_ce_SOURCE_DIR}/src/input.cc"
        "${fallout2_ce_SOURCE_DIR}/src/mouse.cc"
        "${fallout2_ce_SOURCE_DIR}/src/touch.cc"
        "${fallout2_ce_SOURCE_DIR}/src/loadsave.cc"
        "${fallout2_ce_SOURCE_DIR}/src/svga.cc"
    )

    if(NOT FALLOUT2_CE_SOURCES)
        message(FATAL_ERROR "Fallout 2 CE source files were not found.")
    endif()

    add_library(Fallout2Engine SHARED
        ${FALLOUT2_CE_SOURCES}
        "os/ios/engine/engine_fallout2_main.cc"
        "os/ios/engine/engine_fallout2_game_movie.cc"
        "os/ios/engine/engine_fallout2_movie.cc"
        "os/ios/engine/engine_fallout2_combat.cc"
        "os/ios/engine/engine_fallout2_input.cc"
        "os/ios/engine/engine_fallout2_loadsave.cc"
        "os/ios/engine/engine_fallout2_mouse.cc"
        "os/ios/engine/engine_fallout2_touch.cc"
        "os/ios/engine/engine_fallout2_svga.cc"
        "os/ios/engine/engine_glue.cc"
        "os/ios/engine/engine_paths.cc"
        "os/ios/engine/engine_fallout2.cc"
        "os/ios/engine/engine_fallout2_globals.cc"
    )

    # The framework does not link SDL (it resolves SDL from the application at
    # load time), so it cannot inherit SDL's include directories from the
    # SDL2-static target: SDL 2.26 generates its headers into the build tree,
    # and ${SDL2_INCLUDE_DIRS} names only the source and build roots.
    #
    # Fallout 1's source directory goes last for the headers both engines share,
    # such as the subtitle row: Fallout 2's own come first, so every name it
    # already had keeps resolving to its own copy.
    target_include_directories(Fallout2Engine PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/os/ios/engine"
        "${fallout2_ce_SOURCE_DIR}/src"
        "$<TARGET_PROPERTY:SDL2-static,INTERFACE_INCLUDE_DIRECTORIES>"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )

    # zlib comes from the iOS SDK; fpattern is shared with the engine already in
    # the executable (static, so each image gets its own copy).
    target_link_libraries(Fallout2Engine fpattern::fpattern z)

    # SDL symbols intentionally remain undefined in the framework; they are
    # resolved from the launcher executable when the framework is loaded. Every
    # other dependency must be linked normally above.
    target_link_options(Fallout2Engine PRIVATE "-Wl,-undefined,dynamic_lookup")

    # The framework's Info.plist takes its version, build and minimum OS
    # from the same single source as the app bundle, so the two cannot drift
    # (they used to hardcode 1.0 / 1 / 14.0 here). @ONLY leaves the
    # ${MACOSX_FRAMEWORK_*} placeholders for CMake's own plist substitution.
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/os/ios/engine/FrameworkInfo.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/FrameworkInfo.plist"
        @ONLY
    )

    set_target_properties(Fallout2Engine PROPERTIES
        FRAMEWORK TRUE
        MACOSX_FRAMEWORK_IDENTIFIER "com.shplash.vaultos.Fallout2Engine"
        MACOSX_FRAMEWORK_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/FrameworkInfo.plist"
        MACOSX_FRAMEWORK_SHORT_VERSION_STRING "${VAULTOS_MARKETING_VERSION}"
        MACOSX_FRAMEWORK_BUNDLE_VERSION "${VAULTOS_BUILD_NUMBER}"
        INSTALL_NAME_DIR "@rpath"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.shplash.vaultos.Fallout2Engine"
        XCODE_ATTRIBUTE_MARKETING_VERSION "${VAULTOS_MARKETING_VERSION}"
        XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "${VAULTOS_BUILD_NUMBER}"
        XCODE_ATTRIBUTE_SKIP_INSTALL YES
        # Unsigned, like the app: the whole bundle is resigned on install.
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
        XCODE_ATTRIBUTE_CODE_SIGNING_REQUIRED NO
    )

    add_dependencies(${EXECUTABLE_NAME} Fallout2Engine)

    if(TARGET sdl_headers_copy)
        add_dependencies(Fallout2Engine sdl_headers_copy)
    endif()
endif()

if(APPLE)
    if(IOS)
        install(TARGETS ${EXECUTABLE_NAME} DESTINATION "Payload")

        # The framework has to live in the application's Frameworks directory,
        # so install it after the application bundle, inside the bundle CPack
        # packages. A POST_BUILD copy cannot be used: the Xcode generator
        # leaves ${EFFECTIVE_PLATFORM_NAME} unexpanded in the shell command,
        # so the source path would not exist.
        install(TARGETS Fallout2Engine
            FRAMEWORK
            DESTINATION "Payload/${EXECUTABLE_NAME}.app/Frameworks"
        )

        set(CPACK_GENERATOR "ZIP")
        set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
        set(CPACK_PACKAGE_FILE_NAME "vaultos")
        set(CPACK_ARCHIVE_FILE_EXTENSION "ipa")
    endif()

    include(CPack)
endif()
