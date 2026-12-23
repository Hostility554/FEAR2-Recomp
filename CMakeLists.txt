cmake_minimum_required(VERSION 3.25)
project(Fear2Recomp LANGUAGES C CXX)
if(APPLE)
  enable_language(OBJCXX)
endif()
if(FEAR2_HEADLESS)
  # recomp_win_setjmp/recomp_win_longjmp (runtime/src/win_setjmp.S): see
  # recomp/seh.h for why. FEAR2_HEADLESS is set directly on the command line
  # (-DFEAR2_HEADLESS=ON), read before the option() declaring it runs further
  # down, same as any other CMake cache variable.
  enable_language(ASM)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# CMake 4.x + GCC 16 (devkitA64) auto-probe for "import std" support and add a
# synthetic module target referencing the compiler's absolute bits/std.cc path;
# CMake then mis-resolves that absolute path as relative to the source dir and
# fails to configure. Nothing here uses C++ modules.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
  set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
endif()

set(FEAR2_GAME_DIR "${CMAKE_SOURCE_DIR}/game"
    CACHE PATH "Folder containing FEAR2.exe and the game data")

# The lifter is a host tool. When cross-compiling (iOS/tvOS/visionOS/Switch) it is
# built by a separate host preset and its output in generated/ is consumed.
option(FEAR2_BUILD_TOOLS "Build the host-side recompiler" ON)

include(FetchContent)

if(FEAR2_BUILD_TOOLS)
  add_subdirectory(tools/recomp)
endif()

# CI prepares the recompiler without configuring any target graphics/audio SDK.
option(FEAR2_TOOLS_ONLY "Configure only host-side tools" OFF)
if(FEAR2_TOOLS_ONLY)
  if(NOT FEAR2_BUILD_TOOLS)
    message(FATAL_ERROR "FEAR2_TOOLS_ONLY requires FEAR2_BUILD_TOOLS")
  endif()
  return()
endif()

# Lifter differential tests against Unicorn (fetched unless a system copy is found).
option(FEAR2_BUILD_TESTS "Build the lifter differential tests" OFF)
if(FEAR2_BUILD_TESTS AND FEAR2_BUILD_TOOLS)
  enable_testing()
  add_subdirectory(tests/lifter)
  add_subdirectory(tests/runtime)
endif()

# A minimal native debug executable: the lifted game code, runtime and a
# small subset of shims (no d3d9/d3d11/audio/input/video -- nothing needing
# SDL3/OpenAL/DXVK/FFmpeg/vorbisfile, none of which are built for a native
# desktop host in this project), with platform/headless's no-op platform::
# standing in for the real window/renderer/audio backends. Exists purely to
# run FEAR2's lifted code under a native debugger (gdb/lldb) while bringing
# it up on whatever target actually ships it; never a real target itself.
option(FEAR2_HEADLESS "Build fear2_headless: a minimal native debug executable, no window/audio/renderer" OFF)

# Third-party libraries: built from pinned sources as static libraries, the
# same way on every platform (tools/scripts/build_deps.sh, build_graphics.sh).
# Each platform's inputs live in build/<component>/<platform>:
# macos, iphoneos, iphonesimulator, switch. Nothing is taken from the host system
# (on Switch, devkitPro's libnx and portlibs are the platform SDK).
if(FEAR2_HEADLESS)
  set(FEAR2_PLATFORM headless)
elseif(NINTENDO_SWITCH)
  set(FEAR2_SWITCH ON)
  if(NINTENDO_SWITCH2)
    set(FEAR2_SWITCH2 ON)
    set(FEAR2_PLATFORM switch2)
  else()
    set(FEAR2_PLATFORM switch)
  endif()
elseif(ANDROID)
  set(FEAR2_ANDROID ON)
  set(FEAR2_PLATFORM android-arm64)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(FEAR2_IOS ON)
  if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(FEAR2_PLATFORM iphonesimulator)
  else()
    set(FEAR2_PLATFORM iphoneos)
  endif()
elseif(APPLE)
  set(FEAR2_PLATFORM macos)
else()
  message(FATAL_ERROR "Unsupported platform: Apple (macOS, iOS), Android ARM64 and Nintendo Switch are wired up (or configure with -DFEAR2_HEADLESS=ON for the native debug executable)")
endif()
# None of this (SDL3/OpenAL/DXVK/MoltenVK/DXMT resolution) is needed for the
# headless debug executable -- it has no window, renderer or audio device at
# all, deliberately, and these libraries are not built for a native desktop
# host in this project.
if(NOT FEAR2_HEADLESS)
if(FEAR2_SWITCH)
  option(FEAR2_SWITCH_DXVK "Primary Switch D3D11/DXVK renderer on native NVK (OFF: D3D9/deko3d fallback)" ON)
endif()
set(_deps_platform "${FEAR2_PLATFORM}")
if(FEAR2_SWITCH_DXVK AND NOT FEAR2_SWITCH2)
  set(_deps_platform "switch-nvk")
endif()
set(FEAR2_DEPS_DIR "${CMAKE_SOURCE_DIR}/build/deps/${_deps_platform}" CACHE PATH "build_deps.sh output prefix")
set(SDL3_DIR "${FEAR2_DEPS_DIR}/lib/cmake/SDL3")
set(OpenAL_DIR "${FEAR2_DEPS_DIR}/lib/cmake/OpenAL")
set(ENV{PKG_CONFIG_LIBDIR} "${FEAR2_DEPS_DIR}/lib/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
if(FEAR2_SWITCH)
  if(FEAR2_SWITCH_DXVK AND NOT FEAR2_SWITCH2)
    set(FEAR2_NVK_SDK "${CMAKE_SOURCE_DIR}/build/nvk-sdk/root/opt/devkitpro" CACHE PATH "Isolated NVK SDK")
    # The shared devkitA64 toolchain resolves its own installation path. Its
    # linker specs must instead see the matching isolated libnx linker script.
    set(DEVKITPRO "${FEAR2_NVK_SDK}")
  endif()
  # devkitPro's pkg-config wrapper only sees its portlibs: use the host's
  # pkg-config on our libraries, with the portlibs after them.
  find_program(FEAR2_HOST_PKG_CONFIG pkg-config NO_CMAKE_FIND_ROOT_PATH REQUIRED)
  set(PKG_CONFIG_EXECUTABLE "${FEAR2_HOST_PKG_CONFIG}" CACHE FILEPATH "" FORCE)
  if(FEAR2_SWITCH2)
    set(ENV{PKG_CONFIG_LIBDIR} "${FEAR2_DEPS_DIR}/lib/pkgconfig:${DEVKITPRO}/portlibs/switch2/lib/pkgconfig:${DEVKITPRO}/portlibs/switch/lib/pkgconfig")
    if(NOT FEAR2_SWITCH_DXVK)
      message(FATAL_ERROR "Switch 2 requires DXVK/OunceVK; the Switch 1 deko3d backend is not a Switch 2 target")
    endif()
  else()
    set(ENV{PKG_CONFIG_LIBDIR} "${FEAR2_DEPS_DIR}/lib/pkgconfig:${DEVKITPRO}/portlibs/switch/lib/pkgconfig")
  endif()
  # libnx's switch.specs reads DEVKITPRO when linking; a build started without
  # it in the environment (the preset sets it for configure only) still links.
  set(CMAKE_C_LINKER_LAUNCHER ${CMAKE_COMMAND} -E env "DEVKITPRO=${DEVKITPRO}")
  set(CMAKE_CXX_LINKER_LAUNCHER ${CMAKE_COMMAND} -E env "DEVKITPRO=${DEVKITPRO}")
endif()

find_package(Threads REQUIRED)  # static OpenAL Soft links Threads::Threads
find_package(SDL3 REQUIRED CONFIG)
find_package(OpenAL REQUIRED CONFIG)
if(NOT FEAR2_ANDROID AND NOT TARGET SDL3::SDL3-static)
  message(FATAL_ERROR "SDL3 in ${FEAR2_DEPS_DIR} is not the static build: run tools/scripts/build_deps.sh ${FEAR2_PLATFORM}")
endif()

# Graphics: DXVK native d3d9 on MoltenVK, both static (build_graphics.sh).
# DXVK finds vkGetInstanceProcAddr and SDL's functions in the process.
set(FEAR2_DXVK_DIR "${CMAKE_SOURCE_DIR}/build/src/dxvk")  # patched copy (prepare_sources.sh)
if(FEAR2_SWITCH)
  if(FEAR2_SWITCH2)
    include(platform/switch2/graphics.cmake)
  elseif(FEAR2_SWITCH_DXVK)
    set(FEAR2_NVK_SDK "${CMAKE_SOURCE_DIR}/build/nvk-sdk/root/opt/devkitpro" CACHE PATH "Isolated NVK SDK")
    set(FEAR2_DXVK_DIR "${CMAKE_SOURCE_DIR}/build/src/dxvk-switch")
    set(FEAR2_DXVK_SWITCH_ARCHIVE "${CMAKE_SOURCE_DIR}/build/dxvk/switch-dx11/libdxvk_switch.a" CACHE FILEPATH "Native Switch DXVK archive")
    add_library(dxvk_d3d9 STATIC IMPORTED)
    set_target_properties(dxvk_d3d9 PROPERTIES
      IMPORTED_LOCATION "${FEAR2_DXVK_SWITCH_ARCHIVE}"
      INTERFACE_INCLUDE_DIRECTORIES "${FEAR2_DXVK_DIR}/include/native/directx;${FEAR2_DXVK_DIR}/include/native/windows")
    add_library(switch_nvk STATIC IMPORTED)
    set_target_properties(switch_nvk PROPERTIES
      IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/build/nvk-sdk/libvulkan_fear2.a"
      INTERFACE_INCLUDE_DIRECTORIES "${FEAR2_NVK_SDK}/portlibs/switch/include"
      INTERFACE_LINK_LIBRARIES "expat;zstd;z;nx")
    # SDL's static package also requests a target/library named "vulkan".
    # Resolve it to the same private archive, never a second unrenamed -lvulkan.
    add_library(vulkan ALIAS switch_nvk)
    set_property(TARGET dxvk_d3d9 APPEND PROPERTY INTERFACE_LINK_LIBRARIES switch_nvk)
    set(FEAR2_HAVE_DXVK_D3D11 ON)
  else()
  # Switch, Gate 0 (headless boot): the D3D9 bridge compiles against DXVK's
  # headers only; platform/switch provides a Direct3DCreate9 that stops there.
  add_library(dxvk_d3d9 INTERFACE)
  target_include_directories(dxvk_d3d9 INTERFACE
    "${FEAR2_DXVK_DIR}/include/native/directx" "${FEAR2_DXVK_DIR}/include/native/windows")
  endif()
  set(FEAR2_HAVE_DXMT OFF)
elseif(FEAR2_ANDROID)
  set(FEAR2_DXVK_DIR "${CMAKE_SOURCE_DIR}/build/src/dxvk-android")
  add_library(dxvk_d3d9 STATIC IMPORTED)
  set_target_properties(dxvk_d3d9 PROPERTIES
    IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/build/dxvk/android-arm64/libdxvk_android.a"
    INTERFACE_INCLUDE_DIRECTORIES "${FEAR2_DXVK_DIR}/include/native/directx;${FEAR2_DXVK_DIR}/include/native/windows"
    INTERFACE_LINK_LIBRARIES "vulkan;dl;log")
  set(FEAR2_HAVE_DXVK_D3D11 ON)
  set(FEAR2_HAVE_DXMT OFF)
else()
set(FEAR2_DXVK_BUILD_DIR "${CMAKE_SOURCE_DIR}/build/dxvk/${FEAR2_PLATFORM}" CACHE PATH "DXVK meson build directory")
set(FEAR2_MOLTENVK_LIB_DIR "${CMAKE_SOURCE_DIR}/build/moltenvk/${FEAR2_PLATFORM}/lib" CACHE PATH "Folder with libMoltenVK.a")
add_library(dxvk_d3d9 STATIC IMPORTED)
set_target_properties(dxvk_d3d9 PROPERTIES
  IMPORTED_LOCATION "${FEAR2_DXVK_BUILD_DIR}/libdxvk_d3d9.a"
  INTERFACE_INCLUDE_DIRECTORIES "${FEAR2_DXVK_DIR}/include/native/directx;${FEAR2_DXVK_DIR}/include/native/windows")
add_library(moltenvk STATIC IMPORTED)
set_target_properties(moltenvk PROPERTIES IMPORTED_LOCATION "${FEAR2_MOLTENVK_LIB_DIR}/libMoltenVK.a")
set(_mvk_frameworks Metal QuartzCore IOSurface Foundation CoreGraphics)
if(FEAR2_IOS)
  list(APPEND _mvk_frameworks UIKit)
else()
  list(APPEND _mvk_frameworks AppKit IOKit)
endif()
foreach(fw ${_mvk_frameworks})
  set_property(TARGET moltenvk APPEND PROPERTY INTERFACE_LINK_LIBRARIES "-framework ${fw}")
endforeach()
set_property(TARGET dxvk_d3d9 APPEND PROPERTY INTERFACE_LINK_LIBRARIES moltenvk)

# DX11 renderer: DXMT (D3D11 -> Metal), one libdxmt-native image per platform
# (build_llvm.sh, build_dxmt.sh). LGPL, so it stays a separate dynamic library
# (an embedded framework in the app); optional until the DX11 path is the default.
set(FEAR2_DXMT_SRC_DIR "${CMAKE_SOURCE_DIR}/build/src/dxmt")  # patched copy (prepare_sources.sh)
set(FEAR2_DXMT_DIR "${CMAKE_SOURCE_DIR}/build/dxmt/${FEAR2_PLATFORM}" CACHE PATH "DXMT install prefix")
if(FEAR2_IOS)
  set(_dxmt_image "${FEAR2_DXMT_DIR}/dxmt.framework/dxmt")  # embedded in the app (Frameworks/)
else()
  set(_dxmt_image "${FEAR2_DXMT_DIR}/lib/libdxmt-native.dylib")
endif()
if(EXISTS "${_dxmt_image}")
  add_library(dxmt SHARED IMPORTED)
  set_target_properties(dxmt PROPERTIES
    IMPORTED_LOCATION "${_dxmt_image}"
    INTERFACE_INCLUDE_DIRECTORIES "${FEAR2_DXMT_SRC_DIR}/include/native/directx;${FEAR2_DXMT_SRC_DIR}/include/native/windows")
  set(FEAR2_HAVE_DXMT ON)
else()
  message(STATUS "DXMT not built for ${FEAR2_PLATFORM} (tools/scripts/build_dxmt.sh): DX11 renderer disabled")
  set(FEAR2_HAVE_DXMT OFF)
endif()
endif()  # not FEAR2_SWITCH
endif()  # not FEAR2_HEADLESS

add_subdirectory(runtime)
if(NOT FEAR2_HEADLESS)
add_subdirectory(shims)
endif()

option(FEAR2_BUILD_D3D9_TESTS "Build the standalone macOS D3D9 reference runner" OFF)
if(FEAR2_BUILD_D3D9_TESTS AND APPLE AND NOT FEAR2_IOS)
  add_executable(d3d9_conformance tests/d3d9/main.cpp shims/d3d9/conformance.cpp)
  target_include_directories(d3d9_conformance PRIVATE runtime/include "${FEAR2_DXVK_DIR}/src")
  target_link_libraries(d3d9_conformance PRIVATE dxvk_d3d9 SDL3::SDL3)
  # DXVK resolves Vulkan and SDL's WSI functions from the process.
  foreach(sym vkGetInstanceProcAddr vkGetDeviceProcAddr
      SDL_GetClosestFullscreenDisplayMode SDL_GetCurrentDisplayMode SDL_GetDesktopDisplayMode SDL_GetDisplayBounds
      SDL_GetDisplayForWindow SDL_GetDisplayUsableBounds SDL_GetDisplays SDL_GetError SDL_GetFullscreenDisplayModes
      SDL_GetWindowFlags SDL_GetWindowSizeInPixels SDL_InitSubSystem SDL_IsMainThread SDL_QuitSubSystem
      SDL_RunOnMainThread SDL_SetWindowFullscreen SDL_SetWindowFullscreenMode SDL_SetWindowPosition SDL_SetWindowSize
      SDL_Vulkan_CreateSurface SDL_Vulkan_GetInstanceExtensions SDL_Vulkan_LoadLibrary SDL_free)
    target_link_options(d3d9_conformance PRIVATE "LINKER:-u,_${sym}")
  endforeach()
endif()

option(FEAR2_BUILD_WINE_D3D9_TESTS "Build native upstream Wine D3D9 test runner" OFF)
if(FEAR2_BUILD_WINE_D3D9_TESTS)
  add_subdirectory(tests/d3d9_wine)
endif()

# The Switch 2 graphics diagnostic has no dependency on lifted game code.
if(FEAR2_SWITCH2)
  include(platform/switch2/probe.cmake)
endif()

# Recompiled game: built from the lifter output when it exists.
set(FEAR2_GENERATED_DIR "${CMAKE_SOURCE_DIR}/generated" CACHE PATH "Lifter output directory")
if(EXISTS "${FEAR2_GENERATED_DIR}/sources.txt")
  file(STRINGS "${FEAR2_GENERATED_DIR}/sources.txt" _gen)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FEAR2_GENERATED_DIR}/sources.txt")
  list(TRANSFORM _gen PREPEND "${FEAR2_GENERATED_DIR}/")
  # Dirt-2-Recomp patched a Switch minimum-resolution check here
  # (tools/scripts/switch_resolution_source.py) by searching the generated
  # sources for a byte pattern specific to DiRT 2's own compiled resolution
  # check. FEAR2.exe's lifted code has no such pattern (different game,
  # different compiled constants) -- there is no FEAR2-specific equivalent
  # yet, so this step is skipped entirely rather than failing configure.
  # Revisit once/if FEAR2's own resolution-list code is identified.
  set(FEAR2_SWITCH_GENERATED_ARCHIVE "" CACHE FILEPATH "Reuse an already built Switch lifted-code archive")
  set(FEAR2_GENERATED_ARCHIVE "" CACHE FILEPATH "Explicit generated archive for host-only iteration; caller validates source compatibility")
  set(_prebuilt_generated "${FEAR2_GENERATED_ARCHIVE}")
  if(FEAR2_SWITCH AND NOT _prebuilt_generated)
    set(_prebuilt_generated "${FEAR2_SWITCH_GENERATED_ARCHIVE}")
  endif()
  if(_prebuilt_generated)
    if(NOT EXISTS "${_prebuilt_generated}")
      message(FATAL_ERROR "Missing prebuilt lifted-code archive")
    endif()
    add_library(fear2_gen STATIC IMPORTED)
    set_target_properties(fear2_gen PROPERTIES IMPORTED_LOCATION "${_prebuilt_generated}")
  else()
  if(FEAR2_SWITCH2)
    include(cmake/combat_probes.cmake)
    include(cmake/collision_paths.cmake)
    # 0002-0044 added 2026-12-23: host PC samples put ~25% of main-thread work in these unspecialized chunks.
    # 26 further low-share chunks (b9efe7ed) gave no gain in a same-fight A/B (heavy 32.7 vs 34.3 FPS): removed.
    foreach(chunk 0025 0026 0030 0036 0037 0041 0042 0002 0006 0007 0008 0011 0012 0014 0015 0035 0038 0044)
      fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine ${chunk})
    endforeach()
    # Callees of the object loop 00623BEF. High-frequency probes (>150 calls/frame) were removed
    # 2026-12-23: ~27k probe pairs per heavy frame cost ~1 ms. Chunks stay specialized.
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0047)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0048 0061AB01 0061AB0B)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0049 00621381)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0001)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0005 004202B6)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0024 004B9910 004B9420)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0027)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0028)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0029)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0039 005A4B70)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0046 0060AF1B)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0050 0062476E 00623BEF 0062506C 00624E81 00625799 00624C07 00624D61 0062921B 00628EF7 00627CF9 00628065 00627DE1 00627D77
        006230C0 00624AE8 006249A5 00622D36 00627A67 006278E1)
    fear2_profile_chunk(_gen "${FEAR2_GENERATED_DIR}" engine 0051 0062B894 0062A515
        0062F932 0062F3CA 0062ED1A 0062E53F 0062DF48 0062D3AB 0062CEE5 0062C61D)
  endif()
  add_library(fear2_gen STATIC ${_gen})
  if(FEAR2_SWITCH2)
    set_property(SOURCE "${_collision_0003}" "${_collision_0004}" "${_collision_0010}"
        APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/kernel32/snapshot_calls.h")
    foreach(_chunk 0009 0013)
      set_property(SOURCE "${FEAR2_GENERATED_DIR}/src/gen_${_chunk}.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/engine/gen_${_chunk}.c"
        APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/kernel32/snapshot_calls.h")
    endforeach()
    set_property(SOURCE "${_collision_0003}" "${_collision_0004}"
      APPEND PROPERTY COMPILE_DEFINITIONS FEAR2_SNAPSHOT_OBJECTS=1)
    # Path-bound includes must also cover the specialized copies under timed/ (fixed 2026-12-23).
    set_property(SOURCE "${FEAR2_GENERATED_DIR}/src/gen_0008.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/engine/gen_0008.c"
      APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/kernel32/save_checksum.h")
    set_property(SOURCE "${FEAR2_GENERATED_DIR}/src/gen_0002.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/engine/gen_0002.c"
      APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/kernel32/save_compress.h")
  endif()
  target_include_directories(fear2_gen PRIVATE "${FEAR2_GENERATED_DIR}/src")
  target_link_libraries(fear2_gen PUBLIC recomp_runtime)
  # Generated code is machine-written: silence warnings, keep -O2 even in debug.
  target_compile_options(fear2_gen PRIVATE -w -O2 -fno-strict-aliasing -fno-stack-protector)
  # x86 memory ordering for the lifted code (acquire loads / release stores).
  option(FEAR2_TSO "Emulate x86 TSO memory ordering in lifted code" ON)
  # Debug: guest write-watch hooks (RECOMP_WATCH=addr[,len] at run time).
  option(FEAR2_WATCH "Compile guest write-watch hooks into lifted code" OFF)
  if(FEAR2_WATCH)
    target_compile_definitions(fear2_gen PRIVATE RECOMP_WATCH=1)
  endif()
  if(FEAR2_TSO)
    target_compile_definitions(fear2_gen PRIVATE RECOMP_TSO=1)
  endif()
  # 2026-12-23: plain guest loads everywhere (stores keep release ordering). FAST-only plain loads moved the
  # FAST/BASE gap from -10.7% to -14.5% and heavy fights to ~40 FPS; membench showed LDAPR costs the same as
  # LDR in isolation, so the gain is compiler freedom. FORCE so an old cache entry cannot silently win.
  set(FEAR2_PLAIN_LOADS ON CACHE BOOL "Guest loads are plain loads; stores keep release semantics" FORCE)
  if(FEAR2_PLAIN_LOADS)
    target_compile_definitions(fear2_gen PRIVATE RECOMP_PLAIN_LOADS=1)
  endif()
  # 2026-12-23 11:10 PM: FAST-only plain stores took heavy fights from ~40 to ~44 FPS (fit 24.4 ms @1200 draws),
  # stable over 9 min / 11 saves. Now plain stores everywhere too (ordering only via the sync shims).
  set(FEAR2_PLAIN_STORES ON CACHE BOOL "Guest stores are plain stores (no release ordering)" FORCE)
  if(FEAR2_PLAIN_STORES)
    target_compile_definitions(fear2_gen PRIVATE RECOMP_PLAIN_STORES=1)
  endif()
  option(FEAR2_INLINE_GUEST_MEMORY "Inline guest memory operations (CPU experiment)" OFF)
  if(FEAR2_INLINE_GUEST_MEMORY)
    target_compile_definitions(fear2_gen PRIVATE RECOMP_INLINE_GUEST_MEMORY=1)
  endif()
  endif()

  # Lithtech engine satellite DLLs FEAR2.exe calls into directly (GameDatabase,
  # LTMemory, StringEditRuntime), each lifted separately with --module <name>
  # into its own generated-modules/<name>/ (see HANDOVER.md). runtime/src/modules.cpp
  # (the RecompModule descriptors and the cross-module import link step) only
  # builds once all three exist, since it externs their suffixed generated
  # globals unconditionally.
  set(FEAR2_SATELLITE_MODULES gamedatabase ltmemory stringeditruntime gameclient gameserver clientfx)
  # Limit code growth to translation units containing the frame loop,
  # renderer, sound, weapon, aim, camera and server update paths. Match only
  # existing sources so a regeneration can change the number of chunks.
  option(FEAR2_INLINE_FRAME_MEMORY "Inline ordered guest accesses in selected Switch 2 frame paths" ON)
  if(FEAR2_SWITCH2 AND FEAR2_INLINE_FRAME_MEMORY AND NOT _prebuilt_generated AND NOT FEAR2_INLINE_GUEST_MEMORY)
    foreach(_source IN LISTS _gen)
      # 2C671132 gameplay samples repeatedly reached 418243/41D88C,
      # 446FE7/450836, 4B9910 and the 5894A0/5A4B70 call trees. Keep
      # acquire/release semantics and inline the accessors in these chunks.
      # 48D50E36 also samples 42B775, 1044B860 and 1075FBC0.
      # 4FE390, 5026C0 and 4E4F70 show up before the first draw.
      # Limit debug info in large physics chunks to avoid GCC variable tracking.
      # Hot physics solver and object update trees. Keep strict floating point.
      if(_source MATCHES "/gen_00(23|24|25|27|29)[.]c$")
        set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_OPTIONS "-O3")
      endif()
      if(_source MATCHES "/gen_00(2[3-9]|30|41|42)[.]c$")
        set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_OPTIONS "-g1")
      endif()
      if(_source MATCHES "/gen_00(01|05|08|11|14|2[1-9]|3[0679]|4[126-9]|5[01])[.]c$")
        set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/runtime/include/recomp/frame_inline.h")
        if(_source MATCHES "/gen_002[1-9][.]c$")
          set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_DEFINITIONS FEAR2_PHYSICS_INLINE=1)
        endif()
      endif()
      # Include stream buffers, compression and checksum code for saves.
      # All engine chunks since 2026-12-23 (out-of-line rd32/wr32 were 2.8% of main-thread samples).
      if(_source MATCHES "/gen_00[0-9][0-9][.]c$")
        set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_DEFINITIONS RECOMP_INLINE_GUEST_MEMORY=1)
      endif()
    endforeach()
  endif()
  set(FEAR2_SATELLITE_TARGETS "")
  set(FEAR2_HAVE_SATELLITE_MODULES ON)
  foreach(_fear2_mod ${FEAR2_SATELLITE_MODULES})
    set(_fear2_mod_dir "${CMAKE_SOURCE_DIR}/generated-modules/${_fear2_mod}")
    if(EXISTS "${_fear2_mod_dir}/sources.txt")
      file(STRINGS "${_fear2_mod_dir}/sources.txt" _fear2_mod_gen)
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_fear2_mod_dir}/sources.txt")
      list(TRANSFORM _fear2_mod_gen PREPEND "${_fear2_mod_dir}/")
      if(FEAR2_SWITCH2 AND _fear2_mod STREQUAL "gameclient")
        foreach(chunk 0007 0010 0014 0018 0019 0020 0024 0026)
          fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" client ${chunk})
        endforeach()
        fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" client 0006 103413A0)
        fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" client 0011 10381310)
        fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" client 0017)
      elseif(FEAR2_SWITCH2 AND _fear2_mod STREQUAL "clientfx")
        # Particle/effect render callbacks (10A25570, 10A0C5E0, 10A05260,
        # 10A2F3C0) dominate the per-object callback site 00622D54 in fights.
        # Give clientfx the same FAST stack specialization as the other modules
        # (runtime-gated: CPU MODE BASE uses the original bodies).
        foreach(chunk 0000 0001 0002)
          fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" clientfx ${chunk})
        endforeach()
      elseif(FEAR2_SWITCH2 AND _fear2_mod STREQUAL "gameserver")
        foreach(chunk 0021 0022 0025)
          fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" server ${chunk})
        endforeach()
        fear2_profile_chunk(_fear2_mod_gen "${_fear2_mod_dir}" server 0027 1075FBC0 1075E490 1075EE10 1075E270)
      endif()
      if(FEAR2_SWITCH2 AND FEAR2_INLINE_FRAME_MEMORY)
        foreach(_source IN LISTS _fear2_mod_gen)
          if(_fear2_mod MATCHES "^(gameclient|clientfx|gameserver)$")
            set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_DEFINITIONS RECOMP_INLINE_GUEST_MEMORY=1)
          endif()
        endforeach()
      endif()
      if(FEAR2_SWITCH2 AND FEAR2_INLINE_FRAME_MEMORY)
        foreach(_source IN LISTS _fear2_mod_gen)
          if((_fear2_mod STREQUAL "gameclient" AND _source MATCHES "/gen_00(05|06|07|10|11|14|16|17|20|22|24|26)[.]c$") OR
             (_fear2_mod STREQUAL "gameserver" AND _source MATCHES "/gen_00(02|04|08|11|13|17|21|22|25|27|31|37)[.]c$"))
            set_property(SOURCE "${_source}" APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/runtime/include/recomp/frame_inline.h")
          endif()
        endforeach()
      endif()
      if(FEAR2_SWITCH2 AND _fear2_mod STREQUAL "gameserver")
        set_property(SOURCE "${_fear2_mod_dir}/src/gen_0008.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/server/gen_0008.c"
          APPEND PROPERTY COMPILE_DEFINITIONS FEAR2_SAVE_COMPONENTS=1)
        set_property(SOURCE "${_fear2_mod_dir}/src/gen_0017.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/server/gen_0017.c"
          APPEND PROPERTY COMPILE_DEFINITIONS FEAR2_CHECKPOINT_SEQUENCE=1)
        foreach(_chunk 0004 0008 0011 0017 0021 0022 0031)
          set_property(SOURCE "${_fear2_mod_dir}/src/gen_${_chunk}.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/server/gen_${_chunk}.c"
            APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/kernel32/checkpoint_calls.h")
        endforeach()
      endif()
      if(FEAR2_SWITCH2 AND _fear2_mod STREQUAL "gameclient")
        set_property(SOURCE "${_fear2_mod_dir}/src/gen_0005.c"
          "${_fear2_mod_dir}/src/gen_0016.c" "${_fear2_mod_dir}/src/gen_0022.c"
          "${CMAKE_CURRENT_BINARY_DIR}/timed/client/gen_0005.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/client/gen_0016.c" "${CMAKE_CURRENT_BINARY_DIR}/timed/client/gen_0022.c"
          APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_SOURCE_DIR}/shims/input/aim_calls.h")
      endif()
      add_library(fear2_gen_${_fear2_mod} STATIC ${_fear2_mod_gen})
      target_include_directories(fear2_gen_${_fear2_mod} PRIVATE "${_fear2_mod_dir}/src")
      target_link_libraries(fear2_gen_${_fear2_mod} PUBLIC recomp_runtime)
      target_compile_options(fear2_gen_${_fear2_mod} PRIVATE -w -O2 -fno-strict-aliasing)
      if(FEAR2_TSO)
        target_compile_definitions(fear2_gen_${_fear2_mod} PRIVATE RECOMP_TSO=1)
      endif()
      if(FEAR2_PLAIN_LOADS)
        target_compile_definitions(fear2_gen_${_fear2_mod} PRIVATE RECOMP_PLAIN_LOADS=1)
      endif()
      if(FEAR2_PLAIN_STORES)
        target_compile_definitions(fear2_gen_${_fear2_mod} PRIVATE RECOMP_PLAIN_STORES=1)
      endif()
      list(APPEND FEAR2_SATELLITE_TARGETS fear2_gen_${_fear2_mod})
    else()
      set(FEAR2_HAVE_SATELLITE_MODULES OFF)
    endif()
  endforeach()
  if(FEAR2_HAVE_SATELLITE_MODULES)
    add_library(fear2_modules STATIC runtime/src/modules.cpp)
    # modules.cpp externs each satellite's generated globals directly
    # (RECOMP_DECLARE_MODULE): an explicit PUBLIC dependency, not just listing
    # these targets alongside fear2_modules wherever it's used, since a
    # strict single-pass linker (GNU ld, the headless debug target's) needs
    # the dependency ordered correctly on the link line and won't revisit an
    # earlier library for a symbol it didn't know it needed yet.
    target_link_libraries(fear2_modules PUBLIC recomp_runtime ${FEAR2_SATELLITE_TARGETS})
    list(APPEND FEAR2_SATELLITE_TARGETS fear2_modules)
  else()
    message(STATUS "Satellite engine DLL modules not all lifted (generated-modules/<gamedatabase,ltmemory,stringeditruntime>/sources.txt): "
                    "run 'recomp lift --module <name>' for each (see HANDOVER.md). fear2 will not link GameDatabase/LTMemory/StringEditRuntime.")
  endif()

  if(FEAR2_HEADLESS)
    add_library(fear2_shims_headless OBJECT
      shims/core.cpp
      shims/vfs.cpp
      shims/kernel32/sync.cpp
      shims/kernel32/memory.cpp
      # file.cpp excluded: heavy POSIX usage (dirent/fnmatch/pread/pwrite) MinGW
      # does not provide, not yet ported for this native debug harness. File
      # imports fall back to "missing import" if reached -- fine for now, since
      # the current debugging focus (CRT startup/WinMain/window creation/network
      # init) does not need them; port it if/when that changes.
      shims/kernel32/process.cpp
      shims/kernel32/locale.cpp
      shims/user32/user32.cpp
      shims/misc/misc.cpp
      shims/misc/steam.cpp
      shims/ws2_32/ws2_32.cpp
      shims/msvcrt/crt_init.cpp
      shims/msvcrt/heap.cpp
      shims/msvcrt/string.cpp
      shims/frontend/menu_patch.cpp
      platform/headless/headless_platform.cpp)
    target_link_libraries(fear2_shims_headless PUBLIC recomp_runtime)
    target_compile_options(fear2_shims_headless PRIVATE -Wall -Wno-unused-parameter -Wno-unused-function)
    # FEAR2_HEADLESS is a CMake-level option (see top of this file); it is
    # not otherwise visible to the preprocessor, but shims/msvcrt/crt_init.cpp
    # guards a headless-only debugging bypass on #if defined(FEAR2_HEADLESS).
    target_compile_definitions(fear2_shims_headless PRIVATE FEAR2_HEADLESS=1)

    add_executable(fear2_headless platform/headless/headless_main.cpp)
    # fear2_gen and recomp_runtime call back into each other (same mutual
    # dependency as the real targets, see platform/switch/switch.cmake's
    # identical RESCAN group), which GNU ld's default single-pass archive
    # search cannot resolve on its own.
    set(CMAKE_CXX_LINK_GROUP_USING_RESCAN "LINKER:--start-group" "LINKER:--end-group")
    set(CMAKE_CXX_LINK_GROUP_USING_RESCAN_SUPPORTED TRUE)
    set(_fear2_headless_link_group fear2_gen ${FEAR2_SATELLITE_TARGETS} recomp_runtime)
    # ws2_32 (inet_pton/inet_ntop) belongs in the same RESCAN group: plain
    # target_link_libraries(... ws2_32) and target_link_options(-lws2_32)
    # both land in positions GNU ld's single left-to-right pass won't revisit
    # for a library the object files needing it come before -- LINK_LIBRARIES,
    # where RESCAN's --start-group/--end-group lets ld make multiple passes,
    # is the one place on this link line that actually works.
    list(JOIN _fear2_headless_link_group "," _fear2_headless_link_group_csv)
    target_link_libraries(fear2_headless PRIVATE fear2_shims_headless "$<LINK_GROUP:RESCAN,${_fear2_headless_link_group_csv}>")
    # ws2_32 (inet_pton/inet_ntop, ws2_32.cpp): this harness exists only to
    # debug the Windows/MinGW build, so link it unconditionally rather than
    # guard on WIN32/MINGW -- both read false here anyway, since CMake sees
    # CMAKE_SYSTEM_NAME=MSYS (launched from MSYS2's own bash), not "Windows",
    # even with a real ucrt64 MinGW compiler.
    target_link_libraries(fear2_headless PRIVATE ws2_32)
    # Statically link the MinGW runtime (libstdc++/libgcc/libwinpthread):
    # otherwise the exe depends on those DLLs being on PATH at run time
    # (STATUS_DLL_NOT_FOUND, 0xC0000135, if they aren't), which nothing in
    # this project's own setup puts there for a plain native run.
    target_link_options(fear2_headless PRIVATE -static-libgcc -static-libstdc++ -static)
    return()
  elseif(FEAR2_SWITCH)
    include(platform/switch/switch.cmake)
  elseif(FEAR2_ANDROID)
    include(platform/android/android.cmake)
  else()
  if(FEAR2_IOS)
    # App bundle; signing with entitlements is done by tools/scripts/package_ios.sh.
    set(FEAR2_BUNDLE_ID "com.daniilvinogradov.fear2recomp" CACHE STRING "iOS bundle identifier")
    add_executable(fear2 MACOSX_BUNDLE platform/sdl/sdl_main.cpp platform/apple/text_prompt.mm platform/apple/cloud_saves.mm platform/apple/metalfx.mm)
    set_target_properties(fear2 PROPERTIES
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/platform/apple/Info.plist.in"
      MACOSX_BUNDLE_GUI_IDENTIFIER "${FEAR2_BUNDLE_ID}")
    # App icon from the game's own fear2.ico (not committed: game data).
    add_custom_command(TARGET fear2 POST_BUILD
      COMMAND "${CMAKE_SOURCE_DIR}/tools/scripts/ios_app_icon.sh" "${FEAR2_GAME_DIR}/fear2.ico"
        $<TARGET_BUNDLE_DIR:fear2> ${FEAR2_PLATFORM} "${CMAKE_CURRENT_BINARY_DIR}/app-icon"
      VERBATIM)
  else()
    add_executable(fear2 platform/sdl/sdl_main.cpp platform/apple/text_prompt.mm platform/apple/cloud_saves.mm platform/apple/metalfx.mm)
  endif()
  # Looked up in the process at run time, so the linker must keep them: Vulkan's
  # entry points (DXVK, SDL) and the SDL functions DXVK's SDL3 WSI resolves
  # (build/src/dxvk/src/wsi/sdl3/wsi_platform_sdl3.cpp).
  foreach(sym vkGetInstanceProcAddr vkGetDeviceProcAddr
      SDL_GetClosestFullscreenDisplayMode SDL_GetCurrentDisplayMode SDL_GetDesktopDisplayMode SDL_GetDisplayBounds
      SDL_GetDisplayForWindow SDL_GetDisplayUsableBounds SDL_GetDisplays SDL_GetError SDL_GetFullscreenDisplayModes
      SDL_GetWindowFlags SDL_GetWindowSizeInPixels SDL_InitSubSystem SDL_IsMainThread SDL_QuitSubSystem
      SDL_RunOnMainThread SDL_SetWindowFullscreen SDL_SetWindowFullscreenMode SDL_SetWindowPosition SDL_SetWindowSize
      SDL_Vulkan_CreateSurface SDL_Vulkan_GetInstanceExtensions SDL_Vulkan_LoadLibrary SDL_free)
    target_link_options(fear2 PRIVATE "-Wl,-u,_${sym}")
  endforeach()
  set_source_files_properties(platform/apple/text_prompt.mm platform/apple/cloud_saves.mm platform/apple/metalfx.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(fear2 PRIVATE "-framework CloudKit" "-framework Security" "-weak_framework MetalFX")
  target_include_directories(fear2 PRIVATE "${FEAR2_MOLTENVK_LIB_DIR}/../include")
  target_link_libraries(fear2 PRIVATE fear2_shims fear2_gen recomp_runtime dxvk_d3d9 SDL3::SDL3)
  if(FEAR2_HAVE_DXMT)
    # Object libraries' objects do not pass through other object libraries.
    target_link_libraries(fear2 PRIVATE fear2_shims_d3d11)
    if(NOT FEAR2_IOS)
      # FEAR2.app/Contents/Frameworks/libdxmt-native.dylib (package_macos.sh).
      target_link_options(fear2 PRIVATE "-Wl,-rpath,@executable_path/../Frameworks")
    endif()
    # DX11 (DXMT) is the default renderer on Apple platforms (FEAR2_RENDERER=dx9 for DXVK).
    target_compile_definitions(fear2 PRIVATE FEAR2_DEFAULT_DX11=1)
    if(FEAR2_IOS)
      # dxmt.framework ships in the app.
      target_link_options(fear2 PRIVATE "-Wl,-rpath,@executable_path/Frameworks")
      set_target_properties(fear2 PROPERTIES SKIP_BUILD_RPATH ON)  # no build-tree paths in the app
      add_custom_command(TARGET fear2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_DIR:fear2>/Frameworks
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${FEAR2_DXMT_DIR}/dxmt.framework"
          $<TARGET_BUNDLE_DIR:fear2>/Frameworks/dxmt.framework
        VERBATIM)
    endif()
  endif()
  # Community gamepad mappings, loaded from next to the executable at startup.
  add_custom_command(TARGET fear2 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL_GameControllerDB/gamecontrollerdb.txt $<TARGET_FILE_DIR:fear2>)
  # Shipped pipeline warm-up data (game-derived, never committed): DXVK's shader
  # cache and the merged pipeline list from tools/scripts/merge_pipelines.py.
  set(FEAR2_PIPELINE_DATA_DIR "${CMAKE_SOURCE_DIR}/build/pipelines" CACHE PATH
    "Folder with fear2.dxvk.bin, fear2.dxvk.lut and fear2.pipelines to ship")
  # DX11 path (DXMT): fear2.dxmt-pipelines and dxmt/shaders_*.db from
  # tools/scripts/merge_dxmt_pipelines.py.
  foreach(f fear2.dxvk.bin fear2.dxvk.lut fear2.pipelines fear2.dxmt-pipelines)
    if(EXISTS "${FEAR2_PIPELINE_DATA_DIR}/${f}")
      add_custom_command(TARGET fear2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FEAR2_PIPELINE_DATA_DIR}/${f}" $<TARGET_FILE_DIR:fear2>)
    endif()
  endforeach()
  if(IS_DIRECTORY "${FEAR2_PIPELINE_DATA_DIR}/dxmt")
    add_custom_command(TARGET fear2 POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${FEAR2_PIPELINE_DATA_DIR}/dxmt" $<TARGET_FILE_DIR:fear2>/dxmt)
  endif()
  endif()  # Apple
else()
  message(STATUS "generated/sources.txt not found: run 'recomp lift' to enable the fear2 target")
endif()
