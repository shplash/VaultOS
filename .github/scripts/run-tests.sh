#!/usr/bin/env bash
#
# Builds and runs the host-side tests: they need neither the iOS SDK, SDL nor
# either engine, so they run natively with the system compiler. Both workflows
# that produce a binary call this, so the two cannot drift apart.
#
# Usage: run-tests.sh [work-directory]
#   The work directory may be relative (to the repository root) or absolute.
#   Set ASAN=1 and/or UBSAN=1 in the environment for a sanitized build; the
#   options are forwarded to CMake, where tests/CMakeLists.txt applies them
#   to the test targets. CI runs both a plain and a sanitized leg.

set -euo pipefail

cd "$(dirname "$0")/../.."

work="${1:-build-tests}"
# Resolve to an absolute path before use: "./$work/..." is wrong when $work is
# already absolute, and an absolute path stays valid whatever the caller's
# working directory was.
case "$work" in
    /*) ;;
    *) work="$PWD/$work" ;;
esac
mkdir -p "$work"

sanitizer_args=()
if [ -n "${ASAN:-}" ] && [ "${ASAN}" != "0" ]; then
    sanitizer_args+=(-D ASAN=ON)
    # tests/CMakeLists.txt already builds with -fno-sanitize-recover; halt
    # on error as well so a finding cannot pass with only a log report.
    export ASAN_OPTIONS="${ASAN_OPTIONS:-halt_on_error=1}"
fi
if [ -n "${UBSAN:-}" ] && [ "${UBSAN}" != "0" ]; then
    sanitizer_args+=(-D UBSAN=ON)
    # Undefined-behaviour checks recover by default; halt on the first one so
    # a finding fails the run instead of scrolling past.
    export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
fi

# The launcher core is portable C++, and the archive reader it carries needs
# libarchive: tests/CMakeLists.txt builds it, and liblzma, from the same pinned
# releases the application uses, for this machine instead of the device. The
# tests read the translation table out of os/ios/launcher, which is why the
# script runs from the repository root.
# ${sanitizer_args[@]+...} keeps an empty array valid under `set -u` on the
# bash 3.2 macOS ships.
cmake -S tests -B "$work" -D CMAKE_BUILD_TYPE=RelWithDebInfo \
    ${sanitizer_args[@]+"${sanitizer_args[@]}"} > "$work/configure.log" 2>&1 || {
    tail -40 "$work/configure.log"
    exit 1
}

if ! cmake --build "$work" --config RelWithDebInfo --parallel 3 > "$work/build.log" 2>&1; then
    tail -60 "$work/build.log"
    exit 1
fi

"$work/launcher-tests"

# Every size the launcher can hand the games is checked here instead of on a
# device with what it takes to play the intro.
"$work/movie-subtitle-tests"

# Platform/movie/audio/registry checks; without this the binary was built
# (and sanitized in the CI leg) but never actually run.
"$work/platform-tests"
