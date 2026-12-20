# Import shims. An OBJECT library so every shim is linked and overrides the
# generated weak stubs (a static archive would only pull referenced members).
add_library(fear2_shims OBJECT
  core.cpp
  vfs.cpp
  kernel32/sync.cpp
  kernel32/memory.cpp
  kernel32/file.cpp
  kernel32/process.cpp
  kernel32/locale.cpp
  user32/user32.cpp
  misc/misc.cpp
  misc/steam.cpp
  ws2_32/ws2_32.cpp
  d3d9/bridge.cpp
  d3d9/conformance.cpp
  frontend/menu_patch.cpp
  d3d11/reflect.cpp
  d3d11/compiler.cpp
  audio/dsound.cpp
  audio/xaudio2.cpp
  audio/x3daudio.cpp
  input/dinput8.cpp
  input/xinput.cpp
  input/engine_gamepad.cpp
  d3dx9/d3dx9.cpp
  video/bink.cpp
  video/bink_decoder.cpp
  audio/openal.cpp
  audio/vorbisfile.cpp
  msvcrt/crt_init.cpp
  msvcrt/heap.cpp
  msvcrt/math.cpp
  msvcrt/string.cpp
  msvcp80/string.cpp)
# Touch controls are absent from Switch and macOS binaries. Keep the implementation
# portable for other SDL targets, including future non-Apple desktop builds.
if(NOT FEAR2_SWITCH AND NOT (APPLE AND NOT FEAR2_IOS))
  set(FEAR2_TOUCH_CONTROLLER ON)
  target_sources(fear2_shims PRIVATE ../platform/sdl/virtual_controller.cpp)
  target_compile_definitions(fear2_shims PUBLIC FEAR2_TOUCH_CONTROLLER=1)
endif()

# Static libraries from build/deps/<platform> (build_deps.sh): link with their
# private dependencies.
find_package(PkgConfig REQUIRED)
pkg_check_modules(VORBISFILE REQUIRED vorbisfile)
pkg_check_modules(FFMPEG REQUIRED libavformat libavcodec libavutil)
# pkg-config's "-framework X" pairs arrive as two list items: rejoin them.
set(_deps_ldflags)
set(_pending_framework OFF)
foreach(flag ${VORBISFILE_STATIC_LDFLAGS} ${FFMPEG_STATIC_LDFLAGS})
  if(_pending_framework)
    list(APPEND _deps_ldflags "-framework ${flag}")
    set(_pending_framework OFF)
  elseif(flag STREQUAL "-framework")
    set(_pending_framework ON)
  else()
    list(APPEND _deps_ldflags "${flag}")
  endif()
endforeach()
if(FEAR2_SWITCH_DXVK)
  # The NVK SDK also ships a full FFmpeg build. Keep the game's existing
  # minimal codecs/audio archives instead of resolving -l through SDK paths.
  list(TRANSFORM _deps_ldflags REPLACE "^-l(avformat|avcodec|avutil|vorbisfile|vorbis|ogg)$"
    "${FEAR2_DEPS_DIR}/lib/lib\\1.a")
  # pkg-config's own -L${libdir} (every .pc file here has one) is a single
  # unquoted token with embedded spaces whenever this project is checked out
  # under a path with spaces in it (as this one commonly is); pkg_check_modules()
  # has already split that into several bogus bare-word fragments by the time
  # _deps_ldflags exists (e.g. "-L/d/Switch", "2", "Games/FEAR", ...), and
  # target_link_libraries() treats each bare word as a library name needing
  # "-l" prepended ("cannot find -lGames/FEAR" etc.). It's also redundant:
  # every lib it would resolve is already given above as an explicit .a path,
  # and the remaining bare flags here (-lm, -pthread) resolve through the
  # toolchain's own default search paths, not this one. Removing it means
  # removing every fragment it was split into, not just the "-L..." one.
  set(_libdir "${FEAR2_DEPS_DIR}/lib")
  separate_arguments(_libdir_words UNIX_COMMAND "${_libdir}")
  list(GET _libdir_words 0 _libdir_first)
  list(REMOVE_AT _libdir_words 0)
  list(INSERT _libdir_words 0 "-L${_libdir_first}")
  list(REMOVE_ITEM _deps_ldflags ${_libdir_words})
endif()
target_include_directories(fear2_shims PUBLIC ${VORBISFILE_STATIC_INCLUDE_DIRS} ${FFMPEG_STATIC_INCLUDE_DIRS})
target_link_libraries(fear2_shims PUBLIC recomp_runtime dxvk_d3d9 SDL3::SDL3 OpenAL::OpenAL ${_deps_ldflags})
target_compile_options(fear2_shims PRIVATE -Wall -Wno-unused-parameter -Wno-unused-function)

# The D3D11/DXGI bridge compiles against DXMT's headers only: DXVK's include
# path has its own d3d11.h, and both declare IUnknown.
if(FEAR2_HAVE_DXMT OR FEAR2_HAVE_DXVK_D3D11)
  add_library(fear2_shims_d3d11 OBJECT d3d11/bridge.cpp)
  if(FEAR2_SWITCH_DXVK)
    target_sources(fear2_shims_d3d11 PRIVATE d3d11/shader_preload.cpp)
  endif()
  target_compile_definitions(fear2_shims_d3d11 PRIVATE NOMINMAX _WIN32_WINNT=0xa00)
  target_include_directories(fear2_shims_d3d11 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  if(FEAR2_HAVE_DXVK_D3D11)
    target_compile_definitions(fear2_shims_d3d11 PRIVATE FEAR2_D3D11_DXVK=1)
    target_link_libraries(fear2_shims_d3d11 PUBLIC recomp_runtime dxvk_d3d9)
  else()
    target_link_libraries(fear2_shims_d3d11 PUBLIC recomp_runtime dxmt)
  endif()
  # touch_d3d11.h includes SDL types even when the overlay is disabled.
  target_link_libraries(fear2_shims_d3d11 PRIVATE SDL3::SDL3)
  target_compile_options(fear2_shims_d3d11 PRIVATE -Wall -Wno-unused-parameter -Wno-unused-function)
endif()

if(FEAR2_TOUCH_CONTROLLER AND TARGET fear2_shims_d3d11)
  target_compile_definitions(fear2_shims_d3d11 PRIVATE FEAR2_TOUCH_CONTROLLER=1)
  target_link_libraries(fear2_shims_d3d11 PRIVATE SDL3::SDL3)
endif()

if(FEAR2_SWITCH2)
  set(_save_zlib adler32.c crc32.c compress.c deflate.c trees.c zutil.c)
  list(TRANSFORM _save_zlib PREPEND "${CMAKE_SOURCE_DIR}/third_party/zlib-1.3.1/")
  set_property(SOURCE ${_save_zlib} APPEND PROPERTY COMPILE_DEFINITIONS Z_PREFIX)
  target_sources(fear2_shims PRIVATE kernel32/save_compress.cpp ${_save_zlib})
endif()
