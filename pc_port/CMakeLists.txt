cmake_minimum_required(VERSION 3.16)
project(SilentHillPC C CXX)

# pc_port is not always the top-level project: the Android APK adds it with
# add_subdirectory, so CMAKE_SOURCE_DIR points at android_port/app/jni there.
# Subdirectories (maps/) need pc_port's own location, and CMAKE_CURRENT_*
# would give them their own, so anchor it once here and inherit it downward.
set(SH_PC_PORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(SH_PC_PORT_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# No CMAKE_BUILD_TYPE meant -O0 for the whole game (engine, PsyCross and every
# map DLL), and release-nightly.ps1 ships this build dir -- so every release so
# far was unoptimized. RelWithDebInfo keeps -g for the open crash
# investigations. Callers who pass -DCMAKE_BUILD_TYPE explicitly still win.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
    message(STATUS "CMAKE_BUILD_TYPE unset -> defaulting to RelWithDebInfo")
endif()

# The decomp is MIPS-faithful C: it type-puns through incompatible pointers and
# relies on signed arithmetic wrapping the way the PSX did. Both are UB that an
# optimizer is free to exploit, and -O0 was masking it. These two flags cost
# almost nothing and keep the generated code honest to what the source means.
add_compile_options(-fno-strict-aliasing -fwrapv)

# Build everything position-independent. On Linux the map overlays are .so
# shared objects that link the static psycross_static archive; linking a
# static (non-PIC) archive into a shared object fails, so force PIC globally.
# Harmless on Windows/MinGW (PE code is already position-independent).
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# =============================================================================
# Options
# =============================================================================
option(SH_USE_OPENGL "Use OpenGL renderer (via PsyCross)" ON)
option(SH_DEBUG "Enable debug output" OFF)
option(SH_ASAN "Enable AddressSanitizer for memory corruption detection" OFF)

# Features that assume a desktop userland (system libcurl, libjpeg, ffmpeg
# shared objects on a search path, a writable CWD next to the binary). None of
# those hold inside an APK, so they default off for Android and stay on
# everywhere else. Explicit -D on the command line still wins.
if(ANDROID OR IOS OR EMSCRIPTEN)
    set(SH_DESKTOP_FEATURE_DEFAULT OFF)
else()
    set(SH_DESKTOP_FEATURE_DEFAULT ON)
endif()
# FMV ffmpeg fallback (native h264/h265/vp9/av1 in mp4/mkv/webm/avi override files).
# ON by default and free to be: ffmpeg is loaded at runtime, so this costs only the
# headers at build time and nothing is bundled or linked. See the ffmpeg section below.
option(SH_FMV_FFMPEG "Enable ffmpeg FMV fallback decoder (h264/h265/vp9/av1, mp4/mkv/webm)" ${SH_DESKTOP_FEATURE_DEFAULT})

# =============================================================================
# Version defines - default to USA
# =============================================================================
set(SH_VERSION "USA" CACHE STRING "Game version (USA, EUR, JAP0, JAP1, JAP2)")

# =============================================================================
# AddressSanitizer (optional, for debugging memory corruption)
# =============================================================================
if(SH_ASAN)
    message(STATUS "AddressSanitizer ENABLED")
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()

# =============================================================================
# PsyCross (PSY-Q Hardware Abstraction Layer)
# Build this BEFORE setting game-specific defines so they don't pollute PsyCross
# =============================================================================

# PGXP: COMPILE-TIME OFF. The intent was for this to be compiled in
# and runtime-gated by g_PsxUsePgxp (driven by config.cfg `use_pgxp`),
# but flipping USE_PGXP=1 introduced regressions on the runtime-OFF
# path that runtime gating could not contain:
#   1. The shader's GTE_PERSPECTIVE_CORRECTION macro is selected at
#      compile time (#if USE_PGXP) — its 2D path used z=0.5 instead
#      of z=0.0, producing Z-fight / edge bleed-through.
#   2. The gte_stsxy* macro family in inline_c.h is also #if USE_PGXP
#      gated — when on, screen XY values flow through g_FP_SXYZ
#      (FP-truncated short, NO Lm_G1/Lm_G2 ±1024 clamp) instead of
#      MFC2() with PSX clamping. Far prims could escape the screen-
#      space envelope, producing huge-pixelated 2D plane artifacts.
#
# To make this fully optional in a built binary (the goal), the
# preprocessor branches above need to become runtime branches that
# read g_PsxUsePgxp. Until that's done, USE_PGXP=0 here so the
# runtime config option `use_pgxp = 0` actually behaves as if PGXP
# isn't present at all.
#
# To re-enable for testing: flip back to 1 here, rebuild, set
# `use_pgxp = 1` in config.cfg.
add_definitions(-DUSE_PGXP=0)

# Silent Hill doesn't read rendered pixels back from VRAM. Disabling the
# framebuffer-to-VRAM store prevents rendered pixel data from overwriting
# CLUT / texture data that coexists at the same VRAM addresses.
add_definitions(-DPSYX_SKIP_FRAMEBUFFER_STORE)

set(PSYCROSS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/PsyCross" CACHE PATH "Path to PsyCross")

if(NOT EXISTS "${PSYCROSS_DIR}/CMakeLists.txt")
    set(PSYCROSS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../PsyCross")
endif()

if(NOT EXISTS "${PSYCROSS_DIR}/CMakeLists.txt")
    set(PSYCROSS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../PsyCross")
endif()

# Emscripten ships SDL2 as a compiler port rather than a package, so give it
# the same target name the mobile builds use; PsyCross links it PUBLIC and
# the game inherits it from there.
if(EMSCRIPTEN AND NOT TARGET SDL2)
    add_library(SDL2 INTERFACE)
    target_compile_options(SDL2 INTERFACE "-sUSE_SDL=2")
    target_link_options(SDL2 INTERFACE "-sUSE_SDL=2")
    target_include_directories(SDL2 INTERFACE
        "${EMSCRIPTEN_SYSROOT}/include/SDL2" "${EMSCRIPTEN_SYSROOT}/include")
endif()

if(EXISTS "${PSYCROSS_DIR}/CMakeLists.txt")
    add_subdirectory(${PSYCROSS_DIR} ${CMAKE_CURRENT_BINARY_DIR}/psycross)
    message(STATUS "PsyCross found at: ${PSYCROSS_DIR}")
else()
    message(FATAL_ERROR "PsyCross not found. Set PSYCROSS_DIR to the PsyCross repo path.")
endif()

# =============================================================================
# SDL2
# =============================================================================
find_package(SDL2 QUIET)
if(NOT SDL2_FOUND)
    # Try pkg-config
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 sdl2)
    endif()
endif()

# =============================================================================
# Source files - decomp game code
# =============================================================================
set(DECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")

# Main executable sources (exclude PSX-specific files)
file(GLOB MAIN_SOURCES
    "${DECOMP_DIR}/src/main/*.c"
)
# Remove PSX-only files: main.c (replaced by main_pc.c), memcpy.c (MIPS asm)
list(FILTER MAIN_SOURCES EXCLUDE REGEX "(main|memcpy)\\.c$")

# BODYPROG engine sources
file(GLOB_RECURSE BODYPROG_SOURCES
    "${DECOMP_DIR}/src/bodyprog/*.c"
)
# Remove duplicate: func_80032CE8 is defined in both bodyprog_80032D1C.c and sys/fs_screens.c
list(FILTER BODYPROG_SOURCES EXCLUDE REGEX "bodyprog_80032D1C\\.c$")
# Remove JPN-only text_draw_jp.c (conflicts with text_draw.c for USA build)
list(FILTER BODYPROG_SOURCES EXCLUDE REGEX "text_draw_jp\\.c$")

# Screen overlay sources
file(GLOB_RECURSE SCREEN_SOURCES
    "${DECOMP_DIR}/src/screens/*.c"
)
# Remove JPN-only anti-modchip overlays (undefined symbols on USA)
list(FILTER SCREEN_SOURCES EXCLUDE REGEX "(hp_safe1|s__safe2)\\.c$")

# Map overlay sources
# On PSX, only one map overlay is loaded at a time. Statically linking all maps
# causes 500+ symbol collisions (shared AI, particle, player code #included in each).
# For now, compile only the starting map (map0_s00).
set(MAP_SOURCES
    "${DECOMP_DIR}/src/maps/map0_s00/player.c"
    "${DECOMP_DIR}/src/maps/map0_s00/map0_s00_2.c"
    "${DECOMP_DIR}/src/maps/map0_s00/map0_s00_anim_info.c"
    "${DECOMP_DIR}/src/maps/map0_s00/map0_s00_events_data.c"
    "${DECOMP_DIR}/src/maps/map0_s00/map0_s00_header.c"
    "${DECOMP_DIR}/src/maps/map0_s00/Chara_Cheryl.c"
    "${DECOMP_DIR}/src/maps/map0_s00/Chara_Stalker.c"
    "${DECOMP_DIR}/src/maps/map0_s00/particle.c"
)
# Extracted per-map cutscene data (voice cmds, timers, camera waypoints)
# generated by tools/extract_map_data.py from disc_extract/VIN/MAP*.BIN.
set(MAP0_S00_EXTRACTED "${CMAKE_CURRENT_SOURCE_DIR}/build_gen/extracted_data/map0_s00_extracted_data.c")
if(EXISTS "${MAP0_S00_EXTRACTED}")
    list(APPEND MAP_SOURCES "${MAP0_S00_EXTRACTED}")
endif()
# Each map overlay was compiled with its own define on PSX
set_source_files_properties(${MAP_SOURCES} PROPERTIES
    COMPILE_FLAGS "-DMAP0_S00 -DSH_MAP_NAME=map0_s00"
)

# PC port specific sources
# CONFIGURE_DEPENDS so adding a file under pc_port/src is picked up by a plain
# `cmake --build .` (the documented build command) instead of linking without it.
file(GLOB_RECURSE PC_PORT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

# =============================================================================
# Executable
# =============================================================================
# Exclude map overlay stub since we now compile map0_s00 which provides g_MapOverlayHeader
list(FILTER PC_PORT_SOURCES EXCLUDE REGEX "map_overlay_stub\\.c$")
# PC PORT: drop the combat_target.c aiming shim; the real decompiled func_8005CD38
# (src/bodyprog/bodyprog_combat_8005BF38.c) now provides target selection.
list(FILTER PC_PORT_SOURCES EXCLUDE REGEX "combat_target\\.c$")
# iOS has neither of pc_ra_http.c's backends. ios_port/src/ios_ra_http.m
# implements the same two entry points over NSURLSession; compiling both would
# be a duplicate-symbol link error.
# The browser build has no dlsym and no blocking HTTP: web_ra.c does the
# transport with fetch() and a generated table answers the symbol lookups.
if(IOS OR EMSCRIPTEN)
    list(FILTER PC_PORT_SOURCES EXCLUDE REGEX "pc_ra_http\\.c$")
endif()

# Neither mobile target ships OpenAL — Android never had it, and Apple removed
# its OpenAL framework — so the legacy AL renderer is left out of the build
# entirely and the software stack (xa_player_software.c + PsyX_SPUSoftware,
# both SDL-sinked) becomes the only audio path. SH_NO_OPENAL collapses
# xa_player_dispatch.c onto it — see the comment there.
if(ANDROID OR IOS OR EMSCRIPTEN)
    list(FILTER PC_PORT_SOURCES EXCLUDE REGEX "xa_player\\.c$")
endif()

# Windows: compile the .rc so the exe carries an application icon (Explorer,
# taskbar, title bar). windres resolves the ICON path relative to the .rc dir.
if(WIN32)
    enable_language(RC)
    # windres resolves the ICON path relative to its include dirs, not the .rc
    # location, so point it at res/ explicitly.
    # res/ for the icon; binary dir for the generated sh_version.h.
    set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -I \"${CMAKE_CURRENT_SOURCE_DIR}/res\" -I \"${CMAKE_CURRENT_BINARY_DIR}\"")
    set(SH_APP_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/res/app.rc")
    # The .rc embeds app_icon.ico and includes the generated sh_version.h;
    # neither is visible to the generator's dep scan, so list them explicitly.
    # sh_version.h is rewritten every build, so the version resource (and only
    # the resource) recompiles each build.
    set_source_files_properties(${SH_APP_RESOURCES} PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/app_icon.ico;${CMAKE_CURRENT_BINARY_DIR}/sh_version.h")
endif()

# =============================================================================
# RetroAchievements (rcheevos) — optional, ON when the submodule is present
# =============================================================================
# rcheevos is self-contained (libc only): the achievement runtime, the RA web
# API layer, and the disc hasher that identifies the user's real PSX dump.
# Excluded: rc_libretro.c (needs libretro.h) and rc_client_raintegration.c
# (Windows RAIntegration dev toolkit — not used by a player-facing client).
set(SH_RCHEEVOS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rcheevos")
# Both mobile targets opt back in even though they are in the mobile bucket:
# what put RA behind SH_DESKTOP_FEATURE_DEFAULT is the system-libcurl dependency
# of pc_ra_http.c, and each replaces that transport with one the platform
# already ships -- NSURLSession on iOS (a whole separate file), HttpURLConnection
# through JNI on Android (a branch inside pc_ra_http.c, so the shared
# dlsym-based Pc_RaSymbolLookup is kept rather than duplicated). rcheevos itself
# is libc-only and always could have built.
if(IOS OR ANDROID OR EMSCRIPTEN)
    set(SH_RA_DEFAULT ON)
else()
    set(SH_RA_DEFAULT ${SH_DESKTOP_FEATURE_DEFAULT})
endif()
option(SH_ENABLE_RETROACHIEVEMENTS "Build RetroAchievements support (rcheevos)" ${SH_RA_DEFAULT})
if(SH_ENABLE_RETROACHIEVEMENTS AND EXISTS "${SH_RCHEEVOS_DIR}/src/rc_client.c")
    file(GLOB RCHEEVOS_SOURCES
        "${SH_RCHEEVOS_DIR}/src/rcheevos/*.c"
        "${SH_RCHEEVOS_DIR}/src/rapi/*.c"
        "${SH_RCHEEVOS_DIR}/src/rhash/*.c"
        "${SH_RCHEEVOS_DIR}/src/rc_client.c"
        "${SH_RCHEEVOS_DIR}/src/rc_client_external.c"
        "${SH_RCHEEVOS_DIR}/src/rc_compat.c"
        "${SH_RCHEEVOS_DIR}/src/rc_util.c"
        "${SH_RCHEEVOS_DIR}/src/rc_version.c"
    )
    add_library(rcheevos_static STATIC ${RCHEEVOS_SOURCES})
    target_include_directories(rcheevos_static PUBLIC
        "${SH_RCHEEVOS_DIR}/include"
        "${SH_RCHEEVOS_DIR}/src"
    )
    # Third-party: don't inherit the port's warning set.
    if(NOT MSVC)
        target_compile_options(rcheevos_static PRIVATE -w)
    endif()
    set(SH_HAVE_RETROACHIEVEMENTS ON)
else()
    set(SH_HAVE_RETROACHIEVEMENTS OFF)
    message(STATUS "RetroAchievements: disabled (rcheevos submodule missing — run: git submodule update --init --recursive)")
endif()

# Lua 5.4 — vendored under third_party/lua/src, compiled into a static lib for
# the randomizer scripting layer. The standalone programs (lua.c/luac.c) and the
# amalgamation/test files are not vendored, so a plain src/*.c glob is safe. The
# generic ISO-C luaconf (no LUA_USE_* platform define) keeps it portable and
# sandboxes out dynamic C-library loading, which user scripts must not do.
set(SH_LUA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua")
# Not on iOS: loslib.c implements os.execute with system(), which the iPhoneOS
# SDK marks unavailable, so the library will not compile at all there. Lua only
# backs the randomizer's optional scripting layer, and running shell commands is
# something a sandboxed app could not do even if it built. SH_HAVE_LUA OFF is an
# already-supported configuration (it is what a missing submodule produces).
if(IOS)
    set(SH_HAVE_LUA OFF)
    message(STATUS "Lua scripting: disabled (iOS — loslib needs system(), which the SDK forbids)")
elseif(EXISTS "${SH_LUA_DIR}/src/lua.h")
    file(GLOB LUA_SOURCES "${SH_LUA_DIR}/src/*.c")
    add_library(lua_static STATIC ${LUA_SOURCES})
    target_include_directories(lua_static PUBLIC "${SH_LUA_DIR}/src")
    if(NOT MSVC)
        target_compile_options(lua_static PRIVATE -w)
    endif()
    set(SH_HAVE_LUA ON)
else()
    set(SH_HAVE_LUA OFF)
    message(STATUS "Lua scripting: disabled (third_party/lua missing)")
endif()

# Android has no executable entry point available to an APK: SDLActivity's Java
# shim dlopen()s a shared object and calls SDL_main inside it, so the same
# sources have to link as libmain.so instead. Everything downstream keeps
# referring to the SilentHillPC target either way.
if(ANDROID)
    add_library(SilentHillPC SHARED
        ${PC_PORT_SOURCES}
        ${MAIN_SOURCES}
        ${BODYPROG_SOURCES}
        ${SCREEN_SOURCES}
        ${MAP_SOURCES}
    )
    # SDLActivity's default getLibraries() loads "main".
    set_target_properties(SilentHillPC PROPERTIES OUTPUT_NAME "main")
elseif(IOS)
    # iOS does have a real executable entry point, unlike Android, but it has to
    # be inside an .app bundle for the loader to accept it. SDL2's UIKit backend
    # provides UIApplicationMain and calls the game's main() from it, so the
    # sources are unchanged. Info.plist is configured by ios_port/CMakeLists.txt,
    # which owns the bundle metadata.
    add_executable(SilentHillPC MACOSX_BUNDLE
        ${PC_PORT_SOURCES}
        ${MAIN_SOURCES}
        ${BODYPROG_SOURCES}
        ${SCREEN_SOURCES}
        ${MAP_SOURCES}
        ${SH_IOS_SOURCES}
    )
else()
add_executable(SilentHillPC
    ${PC_PORT_SOURCES}
    ${MAIN_SOURCES}
    ${BODYPROG_SOURCES}
    ${SCREEN_SOURCES}
    ${MAP_SOURCES}
    ${SH_APP_RESOURCES}
)
endif()

# Export symbols from the executable so map overlay DLLs can link against it.
# On Linux, ENABLE_EXPORTS adds -rdynamic so dlopen'd libraries see exe symbols.
# On Windows/MinGW, we additionally need --export-all-symbols because MinGW
# only exports __declspec(dllexport)-marked symbols by default.
#
# Not with SH_STATIC_MAPS: every overlay is linked in, so nothing resolves
# against the exe at runtime and the export table has nothing to serve.
# (Dropping it does not measurably shrink the binary — that is dominated by
# .bss, see the note on the static path below — but there is no reason to emit
# an export entry for all 43 overlays' globals.)
if(NOT SH_STATIC_MAPS)
set_target_properties(SilentHillPC PROPERTIES ENABLE_EXPORTS ON)
endif()
if(MINGW)
    if(NOT SH_STATIC_MAPS)
        target_link_options(SilentHillPC PRIVATE "-Wl,--export-all-symbols")
    endif()
    # Build as a GUI (windows) subsystem app so Windows doesn't spawn a console
    # window at launch. We keep the standard C entry (SDL_MAIN_HANDLED is set, so
    # main() is the real entry); force -emainCRTStartup because the windows
    # subsystem default entry is WinMainCRTStartup, which we don't provide.
    # External-console mode calls AllocConsole() at runtime (see main_pc.c).
    target_link_options(SilentHillPC PRIVATE "-Wl,--subsystem,windows" "-Wl,-emainCRTStartup")
endif()

# Shipped runtime assets: pc_port/assets/ mirrors the game folder layout
# (assets/gamedata/image/decal.png -> <build>/gamedata/image/decal.png), so a fresh build
# folder runs with them. release-nightly.ps1 and the CI stage steps package the
# same directory — add new custom assets there, never to the build folder.
add_custom_command(TARGET SilentHillPC POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:SilentHillPC>"
    COMMENT "Copying shipped runtime assets (pc_port/assets/)"
)

# ANGLE runtime, for the renderer=d3d11 / vulkan / d3d9 / software backends.
# Optional by design: the game only loads these when the config asks for a
# translated backend, and falls back to native OpenGL with a logged warning when
# they are absent, so a build without them is complete and shippable.
#
# They are not vendored because ANGLE is ~15 MB of binary with its own release
# cadence and license. Drop libEGL.dll + libGLESv2.dll (and d3dcompiler_47.dll
# if your Windows lacks it) into pc_port/angle/ and they are deployed beside the
# exe. Prebuilt weekly x64/arm64 Windows builds:
#   https://github.com/mmozeiko/build-angle/releases/latest
# An Electron release zip is an equally good source of the same two DLLs.
# copy_directory rather than a file(GLOB) of *.dll: the glob is evaluated once at
# configure time, so a DLL added to angle/ afterwards is silently never deployed,
# and ANGLE's Vulkan backend needs companions that are not DLLs at all
# (vk_swiftshader_icd.json). Copying the directory keeps the deployed set equal
# to the source set without a reconfigure.
# macOS: the same directory holds libEGL.dylib + libGLESv2.dylib for the
# renderer=metal backend (ANGLE's Metal device). make_app.sh moves them into
# Contents/Frameworks when packaging the app.
if((WIN32 OR APPLE) AND EXISTS "${CMAKE_SOURCE_DIR}/angle")
    add_custom_command(TARGET SilentHillPC POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/angle" "$<TARGET_FILE_DIR:SilentHillPC>"
        COMMENT "Copying ANGLE runtime (translated render backends)"
    )
    message(STATUS "ANGLE runtime found - translated render backends (D3D11/Vulkan/Metal) will be available")
else()
    message(STATUS "No pc_port/angle/ - only the native OpenGL backend will be selectable at runtime")
endif()

# SDL3 under the SDL2 API (pc_port/sdl/README.md): the exe still links SDL2, and
# sdl2-compat's SDL2.dll beside it forwards every call to SDL3, whose libusb
# build carries the Switch 2 controller driver. Copied file by file so the
# README and licences stay out of the build folder.
option(SH_SDL3_RUNTIME "Run on SDL3 through sdl2-compat (pc_port/sdl/)" ON)
if(WIN32 AND SH_SDL3_RUNTIME AND EXISTS "${CMAKE_SOURCE_DIR}/sdl/SDL3.dll")
    add_custom_command(TARGET SilentHillPC POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/sdl/SDL2.dll"
                "${CMAKE_SOURCE_DIR}/sdl/SDL3.dll"
                "${CMAKE_SOURCE_DIR}/sdl/libusb-1.0.dll"
                "$<TARGET_FILE_DIR:SilentHillPC>"
        COMMENT "Copying SDL3 runtime (sdl2-compat + SDL3 + libusb)"
    )
endif()

# Game-specific defines (only on our target, NOT PsyCross)
target_compile_definitions(SilentHillPC PRIVATE
    VER_${SH_VERSION}
    SH_PC_PORT
    SKIP_ASM
    $<$<OR:$<BOOL:${ANDROID}>,$<BOOL:${IOS}>,$<BOOL:${EMSCRIPTEN}>>:SH_NO_OPENAL>
    # Saves every iOS-conditional TU repeating the TargetConditionals dance.
    $<$<BOOL:${IOS}>:SH_IOS>
)

# static_assert -> _Static_assert only for C files (breaks C++ std headers)
file(GLOB_RECURSE ALL_C_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${DECOMP_DIR}/src/*.c"
)
set_source_files_properties(${ALL_C_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "static_assert=_Static_assert"
)
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/xa_player.c" APPEND PROPERTY
    COMPILE_DEFINITIONS
        "XaPlayer_PlayWithParams=PcLegacyXa_PlayWithParams"
        "XaPlayer_Play=PcLegacyXa_Play"
        "XaPlayer_Stop=PcLegacyXa_Stop"
        "XaPlayer_Update=PcLegacyXa_Update"
        "XaPlayer_SetVolume=PcLegacyXa_SetVolume"
        "XaPlayer_SetPauseHold=PcLegacyXa_SetPauseHold"
        "Xa_IsVoiceAudioDraining=PcLegacyXa_IsVoiceAudioDraining"
        "Xa_VoiceGapHold=PcLegacyXa_VoiceGapHold"
        "XaPlayer_SetMasterVolume=PcLegacyXa_SetMasterVolume"
        "XaPlayer_PlayFile=PcLegacyXa_PlayFile"
        "XaPlayer_StopFile=PcLegacyXa_StopFile"
        "XaPlayer_FileAudible=PcLegacyXa_FileAudible"
)
if(SH_DEBUG)
    target_compile_definitions(SilentHillPC PRIVATE SH_DEBUG=1)
endif()

# =============================================================================
# Build identification
# =============================================================================
# Regenerated on EVERY build so the running exe can log exactly which commit
# it was built from ([SH] build line in SilentHill.log) — user crash logs were
# untriageable because nothing identified the game build (the PsyCross
# "Build date" stamp only changes when PsyCross itself recompiles).
add_custom_target(gen_build_info ALL
    COMMAND ${CMAKE_COMMAND}
        -DOUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/sh_build_info.h
        -DVER_FILE=${CMAKE_CURRENT_BINARY_DIR}/sh_version.h
        -DGIT_DIR=${DECOMP_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_build_info.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/sh_build_info.h ${CMAKE_CURRENT_BINARY_DIR}/sh_version.h
    COMMENT "Generating sh_build_info.h + sh_version.h"
)
add_dependencies(SilentHillPC gen_build_info)
target_include_directories(SilentHillPC PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

# The commented config.cfg template, compiled in so the game can write it when
# the file is missing (a package without one, or a deleted one).
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/sh_config_default.inc
    COMMAND ${CMAKE_COMMAND}
        -DIN_FILE=${CMAKE_SOURCE_DIR}/config.cfg
        -DOUT_FILE=${CMAKE_BINARY_DIR}/sh_config_default.inc
        -P ${CMAKE_SOURCE_DIR}/cmake/embed_default_config.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/config.cfg ${CMAKE_SOURCE_DIR}/cmake/embed_default_config.cmake
    COMMENT "Generating sh_config_default.inc"
)
add_custom_target(gen_default_config DEPENDS ${CMAKE_BINARY_DIR}/sh_config_default.inc)
add_dependencies(SilentHillPC gen_default_config)
target_include_directories(SilentHillPC PRIVATE ${CMAKE_BINARY_DIR})

# =============================================================================
# Include paths
# =============================================================================
target_include_directories(SilentHillPC PRIVATE
    # PC port compatibility headers (searched FIRST to override psyq/)
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/psyq_compat"
    # PC port source (for fmv/ includes)
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    # Original decomp headers
    "${DECOMP_DIR}/include"
    "${DECOMP_DIR}/include/decomp"
    # PsyCross PSX-compatible headers
    "${PSYCROSS_DIR}/include/psx"
    "${PSYCROSS_DIR}/include"
)
# OpenAL headers (xa_player.c uses AL directly). Set by build.sh on macOS to
# point at Homebrew openal-soft; unset on the Windows/MSYS2 build (no-op).
if(OPENAL_INCLUDE_DIR)
    target_include_directories(SilentHillPC PRIVATE "${OPENAL_INCLUDE_DIR}")
endif()

# =============================================================================
# libjpeg (for FMV playback - MJPG decoding)
# =============================================================================
find_package(PkgConfig QUIET)
# Linux takes the static archive when there is one: the shared library's name
# and symbol versions differ between distributions (Debian and Ubuntu ship
# libjpeg.so.8 with LIBJPEG_8.0, Fedora libjpeg.so.62 with LIBJPEG_6.2), so a
# binary linked against one would not start on the other.
if(UNIX AND NOT APPLE)
    find_library(JPEG_LIBRARY NAMES libjpeg.a jpeg turbojpeg)
else()
    find_library(JPEG_LIBRARY NAMES jpeg turbojpeg)
endif()
find_path(JPEG_INCLUDE_DIR jpeglib.h)

# =============================================================================
# Linking
# =============================================================================
target_link_libraries(SilentHillPC PRIVATE
    psycross_static
)

# Lua scripting (randomizer): link the vendored interpreter + flag its presence.
if(SH_HAVE_LUA)
    target_link_libraries(SilentHillPC PRIVATE lua_static)
    target_compile_definitions(SilentHillPC PRIVATE SH_LUA=1)
endif()

# RetroAchievements: the runtime plus the platform HTTP backend it posts through
# (WinHTTP ships with Windows; libcurl is the Linux/macOS standard).
if(SH_HAVE_RETROACHIEVEMENTS)
    target_link_libraries(SilentHillPC PRIVATE rcheevos_static)
    target_compile_definitions(SilentHillPC PRIVATE SH_RETROACHIEVEMENTS=1)
    if(EMSCRIPTEN)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(SH_RA_SYMTAB "${CMAKE_CURRENT_BINARY_DIR}/ra_symtab_web.c")
        file(GLOB SH_RA_SYMFILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/gamedata/ra/sym.*.txt")
        add_custom_command(OUTPUT "${SH_RA_SYMTAB}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_ra_symtab.py"
                    -o "${SH_RA_SYMTAB}" ${SH_RA_SYMFILES}
            DEPENDS ${SH_RA_SYMFILES} "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_ra_symtab.py"
            COMMENT "Generating the RetroAchievements symbol table"
            VERBATIM)
        target_sources(SilentHillPC PRIVATE "${SH_RA_SYMTAB}")
    elseif(IOS)
        # NSURLSession lives in Foundation, already linked for the rest of the
        # iOS platform sources. Nothing else to pull in.
        #
        # -export_dynamic is not optional here: Pc_RaSymbolLookup rebuilds the
        # PSX address map by dlsym'ing the decomp's globals out of the running
        # image, and Mach-O only resolves what the link left in the export
        # table. The PE build gets this from --export-all-symbols; without the
        # equivalent the map comes up empty and every achievement reads zero.
        target_link_options(SilentHillPC PRIVATE "-Wl,-export_dynamic")
    elseif(WIN32)
        target_link_libraries(SilentHillPC PRIVATE winhttp)
    else()
        find_package(CURL)
        if(CURL_FOUND)
            target_link_libraries(SilentHillPC PRIVATE CURL::libcurl)
            target_compile_definitions(SilentHillPC PRIVATE SH_RA_HAVE_CURL=1)
        else()
            message(STATUS "RetroAchievements: libcurl not found — RA will be inert on this build")
        endif()
    endif()
endif()

# On Linux/ELF the map overlay .so files no longer link their own copy of
# PsyCross (see maps/CMakeLists.txt) — they import the entire PsyCross runtime
# from this executable at dlopen so there is a single, initialized instance of
# its singleton state (glad GL table, GTE registers, vertex/split buffers).
# A static archive only contributes the object files the exe itself references,
# so a PsyCross function a map calls but the exe never does would be missing
# from the dynamic symbol table. Force the WHOLE archive in so -rdynamic
# (ENABLE_EXPORTS) exports the complete public PsyCross API to dlopen'd maps.
# Android never loads map overlays (SH_BUILD_MAP_DLLS stays OFF there — the
# platform only dlopen()s from the APK's own lib dir), so nothing external has
# to resolve PsyCross symbols and forcing the whole archive in would only bloat
# the .so.
if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_link_options(SilentHillPC PRIVATE
        "LINKER:--whole-archive"
        "$<TARGET_FILE:psycross_static>"
        "LINKER:--no-whole-archive"
    )
elseif(APPLE AND SH_BUILD_MAP_DLLS)
    # Same for macOS: the map dylibs resolve PsyCross from the exe through
    # -undefined dynamic_lookup (maps/CMakeLists.txt), so all of it must be here.
    target_link_options(SilentHillPC PRIVATE
        "LINKER:-force_load,$<TARGET_FILE:psycross_static>")
endif()

if(SDL2_FOUND)
    target_link_libraries(SilentHillPC PRIVATE SDL2::SDL2)
    # The code includes <SDL2/SDL.h>, which needs the dir CONTAINING SDL2/ on
    # the search path. On Linux/Windows the SDL2 include dir is .../include
    # (so SDL2/ resolves). Homebrew's SDL2Config points it at .../include/SDL2
    # (the subdir itself), so only <SDL.h> would resolve — add the parent so
    # the SDL2/ prefix works there too. Harmless on Linux/Windows.
    get_target_property(_sdl2_incs SDL2::SDL2 INTERFACE_INCLUDE_DIRECTORIES)
    if(_sdl2_incs)
        foreach(_d IN LISTS _sdl2_incs)
            if(_d MATCHES "/SDL2$")
                get_filename_component(_parent "${_d}" DIRECTORY)
                target_include_directories(SilentHillPC PRIVATE "${_parent}")
            endif()
        endforeach()
    endif()
elseif(SDL2_LIBRARIES)
    target_link_libraries(SilentHillPC PRIVATE ${SDL2_LIBRARIES})
    target_include_directories(SilentHillPC PRIVATE ${SDL2_INCLUDE_DIRS})
    # Same <SDL2/SDL.h> prefix fix for the pkg-config path.
    foreach(_d IN LISTS SDL2_INCLUDE_DIRS)
        if(_d MATCHES "/SDL2$")
            get_filename_component(_parent "${_d}" DIRECTORY)
            target_include_directories(SilentHillPC PRIVATE "${_parent}")
        endif()
    endforeach()
endif()

# SH_FMV_MJPEG drives the libjpeg-backed AVI override decoder in fmv_player.cpp.
# The disc's own STR/MDEC FMVs never touch it, so a platform without libjpeg
# (Android) just loses the override and still plays every cutscene.
if(ANDROID OR IOS OR EMSCRIPTEN)
    message(STATUS "libjpeg: skipped (mobile) — MJPG AVI overrides disabled, disc STR FMVs unaffected")
elseif(JPEG_LIBRARY)
    target_link_libraries(SilentHillPC PRIVATE ${JPEG_LIBRARY})
    target_compile_definitions(SilentHillPC PRIVATE SH_FMV_MJPEG)
    if(JPEG_INCLUDE_DIR)
        target_include_directories(SilentHillPC PRIVATE ${JPEG_INCLUDE_DIR})
    endif()
else()
    target_link_libraries(SilentHillPC PRIVATE jpeg)
    target_compile_definitions(SilentHillPC PRIVATE SH_FMV_MJPEG)
endif()

# =============================================================================
# ffmpeg (optional FMV fallback: h264/h265/vp9/av1 in mp4/mkv/webm/avi)
# =============================================================================
# Headers only — the libs are resolved at runtime by fmv_player.cpp through
# dll_loader, so nothing ffmpeg lands in the exe's import table and we bundle no
# ffmpeg binaries (we cannot redistribute the GPL prebuilts, and an import-table
# dependency would stop the exe launching for every user without the DLLs).
# Users who want container overrides drop shared libs whose major versions match
# the headers this was built against next to the exe, or install them system-wide
# (fmv_player.cpp derives the soname it looks for from those same headers).
# Missing headers only cost the feature, never the build, so a plain checkout
# still compiles.
#
# ffmpeg 6.0 (libavcodec 60) is the floor: the decoder uses AVChannelLayout and
# swr_alloc_set_opts2, which do not exist before ffmpeg 5.1, and 6.0 is the
# oldest release we actually validate against. Newer majors are accepted.
set(SH_FFMPEG_MIN_AVCODEC_MAJOR 60)
set(SH_FFMPEG_PREFIX "" CACHE PATH
    "Prefix holding ffmpeg development headers to build against (uses <prefix>/include)")
if(SH_FMV_FFMPEG)
    set(FFMPEG_HEADER_DIRS "")
    set(FFMPEG_HEADERS_FOUND FALSE)
    if(SH_FFMPEG_PREFIX)
        # An explicit prefix is a deliberate override (side-installed headers that
        # must win over whatever the system offers), so pkg-config is skipped
        # entirely rather than allowed to contradict it.
        if(EXISTS "${SH_FFMPEG_PREFIX}/include/libavcodec/avcodec.h")
            set(FFMPEG_HEADER_DIRS "${SH_FFMPEG_PREFIX}/include")
            set(FFMPEG_HEADERS_FOUND TRUE)
        else()
            message(STATUS "SH_FFMPEG_PREFIX=${SH_FFMPEG_PREFIX} has no "
                "include/libavcodec/avcodec.h")
        endif()
    else()
        if(PkgConfig_FOUND OR PKG_CONFIG_FOUND)
            pkg_check_modules(FFMPEG
                libavformat>=60 libavcodec>=${SH_FFMPEG_MIN_AVCODEC_MAJOR}
                libavutil>=58 libswscale>=7 libswresample>=4)
        endif()
        if(FFMPEG_FOUND)
            # pkg-config omits -I for compiler-default include dirs, so an EMPTY
            # FFMPEG_INCLUDE_DIRS means "already on the search path", not "missing".
            set(FFMPEG_HEADER_DIRS ${FFMPEG_INCLUDE_DIRS})
            set(FFMPEG_HEADERS_FOUND TRUE)
        else()
            find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h)
            if(FFMPEG_INCLUDE_DIR)
                set(FFMPEG_HEADER_DIRS ${FFMPEG_INCLUDE_DIR})
                set(FFMPEG_HEADERS_FOUND TRUE)
            endif()
        endif()
    endif()

    # The major is ALWAYS read from the header the compiler will actually open,
    # never from pkg-config's claim: a .pc whose includedir points at a different
    # tree reports one version while the compiler silently gets another, and the
    # runtime soname fmv_player.cpp derives comes from the header, not the .pc.
    set(_ff_major 0)
    set(_ff_header_root "")
    if(FFMPEG_HEADERS_FOUND)
        foreach(_dir IN LISTS FFMPEG_HEADER_DIRS)
            if(EXISTS "${_dir}/libavcodec/avcodec.h")
                set(_ff_header_root "${_dir}")
                break()
            endif()
        endforeach()
        if(NOT _ff_header_root)
            find_path(FFMPEG_DEFAULT_INCLUDE_DIR libavcodec/avcodec.h)
            if(FFMPEG_DEFAULT_INCLUDE_DIR)
                set(_ff_header_root "${FFMPEG_DEFAULT_INCLUDE_DIR}")
            endif()
        endif()

        # version_major.h since ffmpeg 5.0, version.h before that.
        set(_ff_version_header "${_ff_header_root}/libavcodec/version_major.h")
        if(NOT EXISTS "${_ff_version_header}")
            set(_ff_version_header "${_ff_header_root}/libavcodec/version.h")
        endif()
        if(_ff_header_root AND EXISTS "${_ff_version_header}")
            file(STRINGS "${_ff_version_header}" _ff_major_lines
                 REGEX "^#define[ \t]+LIBAVCODEC_VERSION_MAJOR[ \t]+[0-9]+")
            if(_ff_major_lines)
                list(GET _ff_major_lines 0 _ff_major_line)
                string(REGEX REPLACE "^.*LIBAVCODEC_VERSION_MAJOR[ \t]+([0-9]+).*$" "\\1"
                       _ff_major "${_ff_major_line}")
            endif()
        endif()
        if(_ff_major LESS SH_FFMPEG_MIN_AVCODEC_MAJOR)
            message(STATUS "ffmpeg headers at ${_ff_header_root} are libavcodec major "
                "${_ff_major}; ${SH_FFMPEG_MIN_AVCODEC_MAJOR}+ (ffmpeg 6.0+) required")
            set(FFMPEG_HEADERS_FOUND FALSE)
        endif()
    endif()

    if(FFMPEG_HEADERS_FOUND)
        if(FFMPEG_HEADER_DIRS)
            target_include_directories(SilentHillPC PRIVATE ${FFMPEG_HEADER_DIRS})
        endif()
        target_compile_definitions(SilentHillPC PRIVATE SH_FMV_FFMPEG)
        message(STATUS "ffmpeg FMV fallback ENABLED (runtime-loaded, libavcodec major "
            "${_ff_major}, headers: ${_ff_header_root})")
    else()
        message(WARNING "SH_FMV_FFMPEG=ON but ffmpeg 6.0+ development headers were not found "
            "(MSYS2: pacman -S mingw-w64-x86_64-ffmpeg; Debian/Ubuntu: apt install libavcodec-dev "
            "libavformat-dev libavutil-dev libswscale-dev libswresample-dev). Building WITHOUT the "
            "ffmpeg FMV fallback; mp4/mkv/webm overrides will be ignored.")
    endif()
endif()

if(WIN32)
    target_link_libraries(SilentHillPC PRIVATE opengl32 winmm m)
elseif(ANDROID)
    # CMake counts Android as UNIX, but there is no desktop libGL to find here:
    # PsyX_render.h selects RENDERER_OGLES/OGLES_VERSION 3 on __ANDROID__, so
    # the GL entry points come from libGLESv3. android/log is what SH_DBG's
    # eprintf maps to on this platform.
    target_link_libraries(SilentHillPC PRIVATE GLESv3 EGL android log m)
elseif(IOS)
    # SDL owns the entry point here. main_pc.c leaves SDL_MAIN_HANDLED undefined
    # on iOS, so SDL_main.h renames the game's main() to SDL_main, and the real
    # main() — the one that calls UIApplicationMain and stands up the app
    # delegate — lives in SDL_uikit_main.c inside SDL2main. Without linking it
    # the binary has no entry point at all ("Undefined symbols: _main").
    if(TARGET SDL2main)
        target_link_libraries(SilentHillPC PRIVATE SDL2main)
    else()
        message(FATAL_ERROR
            "SDL2main target not found. iOS needs it for UIApplicationMain — "
            "check that ios_port/CMakeLists.txt added the SDL submodule first.")
    endif()
    # Also GLES (PsyX_render.h selects RENDERER_OGLES on TARGET_OS_IPHONE), but
    # reached through a framework rather than a library, and with no EGL — SDL
    # creates the context via EAGL. The rest are what SDL2's UIKit, CoreAudio
    # and MFi-controller backends pull in.
    target_link_libraries(SilentHillPC PRIVATE
        "-framework OpenGLES"
        "-framework UIKit"
        "-framework Foundation"
        "-framework QuartzCore"
        "-framework CoreGraphics"
        "-framework CoreMotion"
        "-framework AudioToolbox"
        "-framework AVFoundation"
        "-framework GameController"
        "-framework Metal"
        m
    )
elseif(EMSCRIPTEN)
    # The browser shell (web_port/) owns the page, so no generated HTML: the
    # build emits SilentHillPC.js + .wasm and web_port/index.html loads them.
    # ASYNCIFY is what lets the PSX-style blocking main loop run on the page's
    # thread: PsyCross yields to the browser with emscripten_sleep() inside its
    # vsync wait, which is the only point a canvas frame can be presented.
    # No pthreads, so no SharedArrayBuffer and no COOP/COEP headers to host.
    target_link_options(SilentHillPC PRIVATE
        "-sUSE_SDL=2"
        "-sMIN_WEBGL_VERSION=2" "-sMAX_WEBGL_VERSION=2"
        "-sASYNCIFY" "-sASYNCIFY_STACK_SIZE=262144"
        "-sALLOW_MEMORY_GROWTH=1" "-sINITIAL_MEMORY=268435456" "-sMAXIMUM_MEMORY=4294967296"
        "-sSTACK_SIZE=8388608"
        "-sFORCE_FILESYSTEM=1" "-lidbfs.js"
        "-sEXPORTED_RUNTIME_METHODS=FS,IDBFS,callMain,ENV,ccall"
        "-sEXPORTED_FUNCTIONS=_main,_malloc,_free"
        "-sINVOKE_RUN=0" "-sEXIT_RUNTIME=0"
        "-sMODULARIZE=1" "-sEXPORT_NAME=createSilentHill"
        "-sENVIRONMENT=web"
        "-sGL_ENABLE_GET_PROC_ADDRESS=1"
        # Function names survive into the shipped module (~0.5 MB) so a crash
        # report from a player names the function instead of wasm-function[N].
        "--profiling-funcs"
        # The port's own shipped files, never game data. The page copies them
        # into the persistent /game tree, see web_port/www/shell.js.
        "--preload-file" "${CMAKE_CURRENT_SOURCE_DIR}/assets@/port"
    )
    set_target_properties(SilentHillPC PROPERTIES SUFFIX ".js")
elseif(UNIX)
    find_package(OpenGL REQUIRED)
    target_link_libraries(SilentHillPC PRIVATE OpenGL::GL)
endif()

# =============================================================================
# Compiler flags
# =============================================================================
if(MSVC)
    target_compile_options(SilentHillPC PRIVATE
        /W3
        /wd4996  # deprecated functions
        /wd4244  # conversion warnings
        /wd4267  # size_t conversions
    )
else()
    target_compile_options(SilentHillPC PRIVATE
        -Wall
        -Wno-unused-variable
        -Wno-unused-function
        -Wno-sign-compare
        -Wno-missing-braces
        -Wno-pointer-to-int-cast
        -Wno-int-to-pointer-cast
        -Wno-incompatible-pointer-types
        -Wno-discarded-qualifiers
        -Wno-builtin-declaration-mismatch
    )
    if(EMSCRIPTEN)
        # Every call through a pointer of the wrong function type is a runtime
        # trap in wasm, where native ABIs let it slide. Clang folds this into
        # the incompatible-pointer-types group silenced above; keep it audible.
        target_compile_options(SilentHillPC PRIVATE
            $<$<COMPILE_LANGUAGE:C>:-Wincompatible-function-pointer-types>
            -Wcast-function-type-mismatch
        )
    endif()
    if(APPLE)
        # AppleClang is stricter than GCC on the WIP decomp's implicit decls and
        # qualifier/conversion mismatches; demote these to warnings on macOS.
        target_compile_options(SilentHillPC PRIVATE
            -Wno-implicit-function-declaration
            -Wno-ignored-qualifiers
            -Wno-int-conversion
            -Wno-return-mismatch
        )
    endif()
    # GCC 14 promoted several long-standing C warnings to hard errors by
    # default (implicit function/int declarations, int<->pointer conversions,
    # missing parameter types). The WIP decomp deliberately relies on these
    # being warnings (as they are on the MinGW GCC 13 the Windows build uses),
    # so demote them back to warnings. C-only to avoid cc1plus noise on .cpp.
    #
    # Gated to GCC >= 14: -Wdeclaration-missing-parameter-type and
    # -Wreturn-mismatch were introduced in GCC 14, and GCC errors out hard on
    # -Wno-error=<unknown-warning> (unlike a plain -Wno-<unknown>, which it
    # silently defers). On the MinGW GCC 13 the Windows build uses these two
    # names don't exist, so an unconditional block fails every C TU. On GCC 13
    # the warnings here are not errors anyway, so the block is a no-op there.
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 14)
        target_compile_options(SilentHillPC PRIVATE
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-function-declaration>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-int>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=int-conversion>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=declaration-missing-parameter-type>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=return-mismatch>
        )
    endif()

    # Clang 15 promoted the same set to hard errors that GCC 14 did just above,
    # and the NDK toolchain is Clang, so the WIP decomp needs the identical
    # demotion there. The spellings differ slightly from GCC's:
    # -Wdeclaration-missing-parameter-type and -Wreturn-mismatch do not exist in
    # Clang, and -Wunknown-warning-option keeps the GCC-only names already in the
    # warning list above (-Wno-discarded-qualifiers,
    # -Wno-builtin-declaration-mismatch) from becoming diagnostics of their own.
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        target_compile_options(SilentHillPC PRIVATE
            -Wno-unknown-warning-option
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-function-declaration>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-int>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=int-conversion>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-function-pointer-types>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=return-type>
            $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-int-conversion>
        )
    endif()
endif()

# =============================================================================
# Copy config.cfg to build dir (only if not already present)
# =============================================================================
# Only copy config.cfg if it doesn't already exist (preserves user edits)
if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/config.cfg")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/config.cfg" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
endif()
# Always copy run_capture.bat so the user has a debug-launcher next to the exe
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/run_capture.bat")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/run_capture.bat" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# =============================================================================
# Map overlays
# =============================================================================
# The 42 non-starting maps ship one of two ways. map0_s00 is always compiled
# straight into the exe (MAP_SOURCES above) and is unaffected by either.
#
#   SH_BUILD_MAP_DLLS  each overlay is a dlopen'd module. Desktop default:
#                      one map rebuilds without relinking the exe, and it is
#                      what map mods are distributed as.
#   SH_STATIC_MAPS     each overlay is an archive whose defined symbols are
#                      prefixed <map>_ and force-loaded into the exe. For
#                      platforms that refuse loose dynamic libraries — iOS will
#                      not load a dylib that is not part of the signed bundle.
#
# The static path costs memory, and that is its real trade-off rather than code
# size: each overlay reserves its own .bss (chara/particle/anim working
# buffers), so all 43 coexist permanently instead of one at a time. Measured on
# the Windows verification build that is ~198 MB of .bss against ~4 MB of .text.
# It is demand-zero, so pages cost nothing until a map is actually visited, but
# nothing releases them afterwards either. Worth watching against the iOS
# jetsam limit.
#
# They are mutually exclusive: the prefixing that lets 43 overlays coexist in
# one binary also renames the very symbol dlsym would look up.
option(SH_BUILD_MAP_DLLS "Build map overlays as DLLs for dynamic loading" OFF)
option(SH_STATIC_MAPS "Link map overlays into the executable with per-map symbol prefixing" OFF)

if(IOS AND NOT SH_BUILD_MAP_DLLS)
    set(SH_STATIC_MAPS ON CACHE BOOL "" FORCE)
endif()
# Android has the same problem for a different reason: it will dlopen only from
# the APK's own extracted lib dir, and the loader builds a relative maps/<name>.so
# path that resolves nowhere inside an app sandbox. Without this the binary
# contains map0_s00 and nothing else.
# The browser has the same problem as Android and iOS: no loose modules.
if(EMSCRIPTEN AND NOT SH_BUILD_MAP_DLLS)
    set(SH_STATIC_MAPS ON CACHE BOOL "" FORCE)
endif()
if(ANDROID AND NOT SH_BUILD_MAP_DLLS AND NOT DEFINED SH_ANDROID_NO_STATIC_MAPS)
    set(SH_STATIC_MAPS ON CACHE BOOL "" FORCE)
endif()
# -DSH_ANDROID_NO_STATIC_MAPS=1 falls back to the built-in map0_s00 only, which
# is what the desktop build ships. Used to isolate whether the 43-overlay
# symbol-prefixed link is responsible for a rendering fault: with it off, the
# binary contains exactly one copy of the shared world-draw code.
if(ANDROID AND SH_ANDROID_NO_STATIC_MAPS)
    set(SH_STATIC_MAPS OFF CACHE BOOL "" FORCE)
    message(STATUS "SH_STATIC_MAPS disabled — built-in map0_s00 only (isolation build)")
endif()
if(SH_BUILD_MAP_DLLS AND SH_STATIC_MAPS)
    message(FATAL_ERROR "SH_BUILD_MAP_DLLS and SH_STATIC_MAPS are mutually exclusive.")
endif()

if(SH_STATIC_MAPS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # llvm-objcopy is the only objcopy that rewrites Mach-O symbol tables; GNU
    # objcopy cannot. Verified against arm64 Mach-O and x86_64 COFF archives.
    # The NDK ships both in its clang toolchain but does not put them on PATH,
    # so look there first when cross-compiling for Android.
    if(ANDROID AND ANDROID_TOOLCHAIN_ROOT)
        set(SH_LLVM_HINTS "${ANDROID_TOOLCHAIN_ROOT}/bin")
    endif()
    # Apple is the same story for a different reason: Xcode carries an LLVM
    # toolchain but does not put llvm-* on PATH, and its objcopy in particular
    # is not always present at all. Look inside the active toolchain first, then
    # at a Homebrew llvm, which always has both.
    if(APPLE)
        execute_process(COMMAND xcode-select -p
                        OUTPUT_VARIABLE SH_XCODE_DEV
                        OUTPUT_STRIP_TRAILING_WHITESPACE
                        ERROR_QUIET)
        if(SH_XCODE_DEV)
            list(APPEND SH_LLVM_HINTS
                 "${SH_XCODE_DEV}/Toolchains/XcodeDefault.xctoolchain/usr/bin")
        endif()
        execute_process(COMMAND brew --prefix llvm
                        OUTPUT_VARIABLE SH_BREW_LLVM
                        OUTPUT_STRIP_TRAILING_WHITESPACE
                        ERROR_QUIET)
        if(SH_BREW_LLVM)
            list(APPEND SH_LLVM_HINTS "${SH_BREW_LLVM}/bin")
        endif()
    endif()
    # emsdk keeps its LLVM next to the compiler, off PATH.
    if(EMSCRIPTEN)
        get_filename_component(_em_root "${EMSCRIPTEN_ROOT_PATH}" DIRECTORY)
        list(APPEND SH_LLVM_HINTS "${_em_root}/bin")
        find_program(SH_LLVM_AR NAMES llvm-ar HINTS ${SH_LLVM_HINTS} REQUIRED)
    endif()
    find_program(SH_LLVM_NM      NAMES llvm-nm      llvm-nm-18 llvm-nm-17      HINTS ${SH_LLVM_HINTS})
    find_program(SH_LLVM_OBJCOPY NAMES llvm-objcopy llvm-objcopy-18 llvm-objcopy-17 HINTS ${SH_LLVM_HINTS})
    if(NOT SH_LLVM_NM OR NOT SH_LLVM_OBJCOPY)
        message(FATAL_ERROR
            "SH_STATIC_MAPS needs llvm-nm and llvm-objcopy on PATH "
            "(LLVM/Xcode command line tools). Found nm=${SH_LLVM_NM} objcopy=${SH_LLVM_OBJCOPY}")
    endif()
    # Mach-O decorates C symbols with a leading underscore; ELF and x86_64 COFF
    # do not. The prefix has to be inserted after it, not before.
    if(APPLE)
        set(SH_SYM_PREFIX "_")
    else()
        set(SH_SYM_PREFIX "")
    endif()

    add_subdirectory(maps)

    get_property(SH_STATIC_MAP_TARGETS GLOBAL PROPERTY SH_STATIC_MAP_TARGETS)
    if(NOT SH_STATIC_MAP_TARGETS)
        message(FATAL_ERROR "SH_STATIC_MAPS is on but no overlay targets were created.")
    endif()
    list(LENGTH SH_STATIC_MAP_TARGETS SH_STATIC_MAP_COUNT)
    message(STATUS "Static map overlays: ${SH_STATIC_MAP_COUNT}")

    # Generated registry: MapOverlay_Load resolves a name through this instead
    # of dlopen/dlsym. Each header is reached by its prefixed name.
    set(SH_MAP_REG "${CMAKE_CURRENT_BINARY_DIR}/map_static_registry.c")
    set(_reg "/* GENERATED by pc_port/CMakeLists.txt (SH_STATIC_MAPS) - do not edit. */\n")
    string(APPEND _reg "#include \"map_overlay_loader.h\"\n")
    string(APPEND _reg "#include \"map_static_registry.h\"\n#include <string.h>\n\n")
    foreach(m ${SH_STATIC_MAP_TARGETS})
        string(APPEND _reg "extern s_MapOverlayHdr ${m}_g_MapOverlayHeader_${m};\n")
    endforeach()
    string(APPEND _reg "\nstatic const s_StaticMapEntry k_staticMaps[] = {\n")
    foreach(m ${SH_STATIC_MAP_TARGETS})
        string(APPEND _reg "    { \"${m}\", &${m}_g_MapOverlayHeader_${m} },\n")
    endforeach()
    string(APPEND _reg "};\n\n")
    string(APPEND _reg "s_MapOverlayHdr* MapStatic_Find(const char* name)\n{\n")
    string(APPEND _reg "    unsigned i;\n")
    string(APPEND _reg "    for (i = 0; i < sizeof(k_staticMaps) / sizeof(k_staticMaps[0]); i++)\n")
    string(APPEND _reg "    {\n        if (strcmp(k_staticMaps[i].name, name) == 0)\n")
    string(APPEND _reg "        {\n            return k_staticMaps[i].header;\n        }\n    }\n")
    string(APPEND _reg "    return (s_MapOverlayHdr*)0;\n}\n")
    file(GENERATE OUTPUT "${SH_MAP_REG}" CONTENT "${_reg}")
    # The ALL_C_SOURCES glob that maps static_assert -> _Static_assert only
    # covers the source tree, and this file is generated into the build dir.
    # Without it, libgpu.h's static_asserts do not parse.
    set_source_files_properties("${SH_MAP_REG}" PROPERTIES
        GENERATED TRUE
        COMPILE_DEFINITIONS "static_assert=_Static_assert")
    target_sources(SilentHillPC PRIVATE "${SH_MAP_REG}")
    target_compile_definitions(SilentHillPC PRIVATE SH_STATIC_MAPS)

    # Force-load: an overlay's event tables and its constructor-patched
    # anim_info objects are referenced only through the header's pointers, so
    # ordinary lazy archive semantics would leave them out of the link.
    set(SH_MAP_ARCHIVES "")
    foreach(m ${SH_STATIC_MAP_TARGETS})
        add_dependencies(SilentHillPC ${m})
        list(APPEND SH_MAP_ARCHIVES "$<TARGET_FILE:${m}>")
        if(APPLE)
            target_link_options(SilentHillPC PRIVATE "LINKER:-force_load,$<TARGET_FILE:${m}>")
        elseif(MSVC)
            target_link_options(SilentHillPC PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:${m}>")
        endif()
    endforeach()
    if(NOT APPLE AND NOT MSVC)
        # One group around every archive, not a pair per archive: CMake
        # de-duplicates identical link options, which would collapse 43
        # --whole-archive/--no-whole-archive pairs into a single pair wrapping
        # only the first archive and leave the other 42 outside it. They then
        # sit ahead of the objects that reference them in the link line, where
        # ordinary archive semantics resolve nothing and every overlay header
        # comes back undefined.
        target_link_options(SilentHillPC PRIVATE
            "LINKER:--whole-archive" ${SH_MAP_ARCHIVES} "LINKER:--no-whole-archive")
    endif()
elseif(SH_BUILD_MAP_DLLS)
    add_subdirectory(maps)
endif()

# =============================================================================
# Install
# =============================================================================
if(IOS)
    # A MACOSX_BUNDLE target has no RUNTIME artifact, and CMake refuses the
    # install() outright without a bundle destination. Nothing installs this
    # anyway — build_ios.sh packages the .app straight into an .ipa.
    install(TARGETS SilentHillPC BUNDLE DESTINATION .)
else()
    install(TARGETS SilentHillPC RUNTIME DESTINATION bin)
endif()

# =============================================================================
# iOS bundle post-processing
# =============================================================================
# These have to live here, not in ios_port/CMakeLists.txt: add_custom_command
# in TARGET form only works in the directory that created the target.
if(IOS AND SH_IOS_PORT_DIR)
    # A launch storyboard has to be compiled, not copied — iOS looks for
    # LaunchScreen.storyboardc and ignores the .storyboard source. The Xcode
    # generator would run ibtool implicitly; under Ninja it is an explicit step,
    # and without it iOS runs the app letterboxed in a 320x480 compatibility box.
    find_program(SH_IBTOOL ibtool)
    if(SH_IBTOOL)
        add_custom_command(TARGET SilentHillPC POST_BUILD
            COMMAND ${SH_IBTOOL}
                    --errors --warnings --notices
                    --output-format human-readable-text
                    --compile "$<TARGET_BUNDLE_CONTENT_DIR:SilentHillPC>/LaunchScreen.storyboardc"
                    "${SH_IOS_PORT_DIR}/Resources/LaunchScreen.storyboard"
            COMMENT "Compiling LaunchScreen.storyboard"
            VERBATIM)
    else()
        message(WARNING
            "ibtool not found — the launch storyboard will not be compiled into "
            "the bundle, and iOS will run the app letterboxed at 320x480.")
    endif()

    # The port's own shipped assets. Copied wholesale after the link rather than
    # listed as sources, because MACOSX_PACKAGE_LOCATION flattens and would
    # destroy the gamedata/ and licenses/ structure ios_bootstrap.m walks.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        add_custom_command(TARGET SilentHillPC POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/assets"
                    "$<TARGET_BUNDLE_CONTENT_DIR:SilentHillPC>"
            COMMENT "Bundling the port's shipped assets"
            VERBATIM)
    endif()

    # config.cfg sits beside the sources rather than inside assets/, so the copy
    # above misses it and the game fell back to built-in defaults on first run
    # (found by the Simulator smoke test). ios_bootstrap.m stages it across only
    # when Documents has none, so a user's edited copy is never overwritten.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/config.cfg")
        # Debug logging ships ON here, unlike desktop. A sideloaded app has no
        # console anyone can read, so without SilentHill.log landing in Documents
        # a failed launch gives literally nothing to go on — and nothing has ever
        # run on an iOS device. The staged copy is user-editable through
        # Files.app, so turning it back off is a one-line change.
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config.cfg" SH_IOS_CFG)
        string(REGEX REPLACE "enable_debug_log[ \t]*=[ \t]*0"
                             "enable_debug_log = 1" SH_IOS_CFG "${SH_IOS_CFG}")
        # Mods on by default: there is no launcher here to switch this on when a
        # mod is installed, which is the only reason desktop ships it off.
        string(REGEX REPLACE "allow_loose_files[ \t]*=[ \t]*0"
                             "allow_loose_files = 1" SH_IOS_CFG "${SH_IOS_CFG}")
        # 60 fps on a phone; 30 is the desktop's PSX-accurate default.
        string(REGEX REPLACE "fps_cap[ \t]*=[ \t]*30"
                             "fps_cap = 60" SH_IOS_CFG "${SH_IOS_CFG}")
        file(WRITE "${CMAKE_BINARY_DIR}/config.ios.cfg" "${SH_IOS_CFG}")
        add_custom_command(TARGET SilentHillPC POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy
                    "${CMAKE_BINARY_DIR}/config.ios.cfg"
                    "$<TARGET_BUNDLE_CONTENT_DIR:SilentHillPC>/config.cfg"
            COMMENT "Bundling config.cfg (debug log enabled)"
            VERBATIM)
    endif()
endif()

# =============================================================================
# Tests (-DBUILD_TESTING=ON, then ctest)
# =============================================================================
if(BUILD_TESTING)
    enable_testing()

    # Link the real player initialization, discarding unrelated gameplay code
    # so this regression runs without SDL, a renderer, a disc, or a save file.
    # Section garbage collection here uses the ELF linker interface.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(pc_player_info_init_test
            tests/pc_player_info_init_test.c
            "${DECOMP_DIR}/src/bodyprog/player_control.c")
        target_include_directories(pc_player_info_init_test PRIVATE
            $<TARGET_PROPERTY:SilentHillPC,INCLUDE_DIRECTORIES>)
        target_compile_definitions(pc_player_info_init_test PRIVATE
            $<TARGET_PROPERTY:SilentHillPC,COMPILE_DEFINITIONS>)
        target_compile_options(pc_player_info_init_test PRIVATE
            $<TARGET_PROPERTY:SilentHillPC,COMPILE_OPTIONS>
            -ffunction-sections -fdata-sections)
        target_link_options(pc_player_info_init_test PRIVATE -Wl,--gc-sections)
        target_link_libraries(pc_player_info_init_test PRIVATE m)
        add_test(NAME pc_player_info_init_test COMMAND pc_player_info_init_test)
    endif()

    # PSY-Q math used by the flashlight flare's relative-angle calculation.
    add_executable(pc_gte_math_test
        tests/pc_gte_math_test.c
        src/pc_gte_math.c)
    target_include_directories(pc_gte_math_test PRIVATE
        "${PSYCROSS_DIR}/include/psx" "${PSYCROSS_DIR}/include")
    add_test(NAME pc_gte_math_test COMMAND pc_gte_math_test)

    # Oversized loose ITEM TMD capacity lift (pc_big_tmd.c). Links the real
    # module against the real file table so path building, slot arithmetic and
    # the accept/reject verdicts are exercised exactly as the game does them.
    add_executable(pc_big_tmd_test
        tests/pc_big_tmd_test.c
        src/pc_big_tmd.c
        "${DECOMP_DIR}/src/main/fileinfo.c")
    target_compile_definitions(pc_big_tmd_test PRIVATE
        SH_PC_PORT VER_USA SKIP_ASM static_assert=_Static_assert)
    # include/decomp is a 32-bit shim whose struct layouts do not satisfy the
    # decomp static asserts on 64-bit, so it is deliberately absent here — the
    # real headers live under ${DECOMP_DIR}/include.
    target_include_directories(pc_big_tmd_test PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        include include/psyq_compat src
        "${DECOMP_DIR}/include" "${DECOMP_DIR}/include/decomp"
        "${PSYCROSS_DIR}/include/psx" "${PSYCROSS_DIR}/include")
    add_test(NAME pc_big_tmd_test COMMAND pc_big_tmd_test)

    # Renderer-free native menu core (scroll, text fitting, row page).
    add_executable(pc_native_menu_test
        tests/pc_native_menu_test.c
        src/pc_native_menu.c)
    target_include_directories(pc_native_menu_test PRIVATE include)
    add_test(NAME pc_native_menu_test COMMAND pc_native_menu_test)

    # Pause menu model (rows, disabled SAVE/LOAD, exit confirm).
    add_executable(pc_pause_menu_test
        tests/pc_pause_menu_test.c
        src/pc_pause_menu_core.c
        src/pc_native_menu.c)
    target_include_directories(pc_pause_menu_test PRIVATE include)
    add_test(NAME pc_pause_menu_test COMMAND pc_pause_menu_test)

    # Achievements screen model (list order, refresh, badge slot cache).
    add_executable(pc_ach_model_test
        tests/pc_ach_model_test.c
        src/pc_ach_model.c)
    target_include_directories(pc_ach_model_test PRIVATE include)
    add_test(NAME pc_ach_model_test COMMAND pc_ach_model_test)

    # Bind table logic (rows, usable cells, duplicates, set, toast text).
    add_executable(pc_bind_core_test
        tests/pc_bind_core_test.c
        src/pc_bind_core.c)
    target_include_directories(pc_bind_core_test PRIVATE include)
    add_test(NAME pc_bind_core_test COMMAND pc_bind_core_test)

    # Input glyphs (bind mapping, set labels, Auto detection, atlas cells).
    add_executable(pc_input_glyphs_test
        tests/pc_input_glyphs_test.c
        src/pc_input_glyphs.c)
    target_include_directories(pc_input_glyphs_test PRIVATE include)
    add_test(NAME pc_input_glyphs_test COMMAND pc_input_glyphs_test)
endif()
