# Nintendo Switch homebrew executable (included from the top-level CMakeLists
# when FEAR2_SWITCH): fear2.elf, packaged as fear2.nro. Primary renderer:
# DX11 -> DXVK -> NVK. FEAR2_SWITCH_DXVK=OFF retains D3D9/deko3d.
if(FEAR2_SWITCH_DXVK)
  add_executable(fear2 platform/sdl/sdl_main.cpp platform/switch/switch_platform.cpp
    platform/switch/dxvk_checks.cpp platform/switch/dxvk_preflight.cpp
    platform/switch/dxvk_watchdog.cpp)
  target_compile_definitions(fear2 PRIVATE FEAR2_SWITCH_DXVK=1 FEAR2_DEFAULT_DX11=1)
  target_compile_definitions(fear2_shims PRIVATE FEAR2_SWITCH_DXVK=1)
  target_link_libraries(fear2 PRIVATE fear2_shims_d3d11)
else()
add_executable(fear2 platform/sdl/sdl_main.cpp platform/switch/switch_platform.cpp
  shims/d3d9/deko/gpu.cpp shims/d3d9/deko/submission.cpp shims/d3d9/deko/resources.cpp shims/d3d9/deko/shaders.cpp
  shims/d3d9/deko/fixed_function.cpp shims/d3d9/deko/stateblock.cpp shims/d3d9/deko/device.cpp shims/d3d9/deko/d3d9.cpp)
target_compile_options(fear2 PRIVATE -Wall -Wno-unused-parameter)
# Match the conformance runner's driver validation while the backend is being
# brought up. Otherwise invalid calls and channel errors lose their details.
option(FEAR2_DEKO_VALIDATION "Validate Switch renderer API calls" ON)
if(FEAR2_DEKO_VALIDATION)
  target_link_libraries(fear2 PRIVATE deko3dd)
else()
  target_link_libraries(fear2 PRIVATE deko3d)
endif()
target_link_options(fear2 PRIVATE "LINKER:--wrap=nvGpuChannelAppendEntry" "LINKER:--wrap=nvGpuChannelKickoff")
endif()
# GNU ld reads each archive once: the runtime uses the lifted code's function
# table and the lifted code calls the runtime, so they are searched as a group.
# CMake knows RESCAN only on platforms it recognises; devkitA64's ld is GNU ld.
set(CMAKE_CXX_LINK_GROUP_USING_RESCAN "LINKER:--start-group" "LINKER:--end-group")
set(CMAKE_CXX_LINK_GROUP_USING_RESCAN_SUPPORTED TRUE)
# fear2_gen and, once lifted, each satellite DLL's own generated code (plus
# fear2_modules, the cross-module glue) all call back into recomp_runtime and
# are called from it, so every one of them is searched as a single group.
set(_fear2_link_group fear2_gen ${FEAR2_SATELLITE_TARGETS} recomp_runtime)
list(JOIN _fear2_link_group "," _fear2_link_group_csv)
target_link_libraries(fear2 PRIVATE fear2_shims "$<LINK_GROUP:RESCAN,${_fear2_link_group_csv}>" dxvk_d3d9 SDL3::SDL3)

# Fresh build stamp on every configure (the Windows build script reconfigures
# each run). Only switch_platform.cpp includes it, so one file recompiles.
string(TIMESTAMP FEAR2_BUILD_STAMP "%Y-%m-%d %H:%M:%S")
file(WRITE "${CMAKE_BINARY_DIR}/stamp/fear2_build_stamp.h"
  "#define FEAR2_BUILD_STAMP \"${FEAR2_BUILD_STAMP}\"
")
set_source_files_properties(platform/switch/switch_platform.cpp PROPERTIES
  INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/stamp")

set(FEAR2_VERSION "0.1.0" CACHE STRING "NRO version")
if(FEAR2_SWITCH_DXVK)
  if(FEAR2_SWITCH2)
    set(_nro_name "FEAR 2 Switch 2")
  else()
    set(_nro_name "FEAR 2")
  endif()
else()
  set(_nro_name "FEAR 2 DX9 fallback")
endif()
nx_generate_nacp(fear2.nacp NAME "${_nro_name}" AUTHOR "Fear2Recomp" VERSION "${FEAR2_VERSION}")
# The icon elf2nro takes is a plain 256x256 JPEG. Prefer a pre-made one
# checked into the project (assets/fear2-icon.jpg: box art, cropped/resized
# once -- see tools/scripts/make_switch_icon.ps1 -- since there's no
# fear2.ico to pull from the game install the way Dirt-2-Recomp did).
# FEAR2_ICON overrides the path; macOS sips conversion from the game's own
# .ico remains as a fallback for parity with that project's original flow.
set(_nro_icon)
set(FEAR2_ICON "${CMAKE_SOURCE_DIR}/assets/fear2-icon.jpg" CACHE FILEPATH "256x256 JPEG for the NRO icon")
if(EXISTS "${FEAR2_ICON}")
  set(_nro_icon ICON "${FEAR2_ICON}")
else()
  find_program(FEAR2_SIPS sips NO_CMAKE_FIND_ROOT_PATH)
  if(FEAR2_SIPS AND EXISTS "${FEAR2_GAME_DIR}/fear2.ico")
    execute_process(COMMAND "${FEAR2_SIPS}" -s format jpeg -z 256 256 "${FEAR2_GAME_DIR}/fear2.ico"
      --out "${CMAKE_BINARY_DIR}/fear2-icon.jpg" OUTPUT_QUIET ERROR_QUIET)
  endif()
  if(EXISTS "${CMAKE_BINARY_DIR}/fear2-icon.jpg")
    set(_nro_icon ICON "${CMAKE_BINARY_DIR}/fear2-icon.jpg")
  endif()
endif()
nx_create_nro(fear2 NACP fear2.nacp ${_nro_icon})

if(FEAR2_SWITCH_DXVK AND NOT FEAR2_SWITCH2)
  # Small native probe, without the recompiled game's static data/constructors
  # or custom exception handler. A CPU crash follows libnx/Atmosphere normally.
  add_executable(fear2_dx11_probe EXCLUDE_FROM_ALL
    platform/switch/dxvk_test_main.cpp platform/switch/dxvk_checks.cpp
    platform/switch/dxvk_preflight.cpp)
  target_include_directories(fear2_dx11_probe PRIVATE "${CMAKE_SOURCE_DIR}/runtime/include")
  target_link_libraries(fear2_dx11_probe PRIVATE dxvk_d3d9 SDL3::SDL3 OpenAL::OpenAL)
  target_link_options(fear2_dx11_probe PRIVATE "LINKER:--wrap=tmemCreate" "LINKER:--wrap=__libnx_aligned_alloc"
    "LINKER:--wrap=nvInitialize" "LINKER:--wrap=nvExit")
  nx_generate_nacp(fear2_dx11_probe.nacp NAME "FEAR 2 GPU diagnostics" AUTHOR "Fear2Recomp" VERSION "${FEAR2_VERSION}")
  nx_create_nro(fear2_dx11_probe NACP fear2_dx11_probe.nacp ${_nro_icon})
endif()
