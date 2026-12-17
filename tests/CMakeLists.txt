# The host tests: the launcher is portable C++ and needs neither the iOS SDK
# nor either engine, so it is tested natively. The archive reader it carries
# needs libarchive, which is built here from the same pinned release the
# application uses, for this machine instead of the device.
cmake_minimum_required(VERSION 3.20 FATAL_ERROR)

project(vaultos_tests C CXX)

# Keep third-party subprojects from registering their own tests; only the
# VaultOS tests below are added to CTest.
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED YES)
set(CMAKE_CXX_EXTENSIONS NO)

# The tests write their own 7z fixtures, which the LZMA encoders do.
set(VAULTOS_ARCHIVE_FIXTURES ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libarchive" libarchive)

add_executable(launcher-tests
    launcher_validation_test.cc
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/launcher/launcher_archive.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/launcher/launcher_core.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/launcher/launcher_disc.cc"
)
target_include_directories(launcher-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_compile_options(launcher-tests PRIVATE -Wall -Wextra)

target_link_libraries(launcher-tests archive::archive z)
target_compile_definitions(launcher-tests PRIVATE
    VAULTOS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")

add_executable(movie-subtitle-tests movie_subtitle_test.cc)
target_include_directories(movie-subtitle-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_compile_options(movie-subtitle-tests PRIVATE -Wall -Wextra)

add_executable(platform-tests
    platform_test.cc
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/platform_compat.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/pointer_registry.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/fps_limiter.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/audio_engine.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/movie_lib.cc"
    sdl_stub.cc
    stubs/SDL.h
)
target_include_directories(platform-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src" "${CMAKE_CURRENT_SOURCE_DIR}/stubs")
target_compile_options(platform-tests PRIVATE -Wall -Wextra)

option(ASAN "Build tests with AddressSanitizer" OFF)
option(UBSAN "Build tests with UndefinedBehaviorSanitizer" OFF)

# Sanitizers apply to every test binary, without recover mode, so the first
# defect fails the run. CI enables them via -DASAN=ON -DUBSAN=ON.
foreach(test_target launcher-tests movie-subtitle-tests platform-tests)
    if(ASAN)
        target_compile_options(${test_target} PRIVATE -fsanitize=address -fno-sanitize-recover=address)
        target_link_options(${test_target} PRIVATE -fsanitize=address -fno-sanitize-recover=address)
    endif()
    if(UBSAN)
        target_compile_options(${test_target} PRIVATE -fsanitize=undefined -fno-sanitize-recover=undefined)
        target_link_options(${test_target} PRIVATE -fsanitize=undefined -fno-sanitize-recover=undefined)
    endif()
endforeach()

enable_testing()
add_test(NAME launcher-tests COMMAND launcher-tests)
add_test(NAME movie-subtitle-tests COMMAND movie-subtitle-tests)
add_test(NAME platform-tests COMMAND platform-tests)
