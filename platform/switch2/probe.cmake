# Audio, DX11 clear/readback/presentation and teardown, without game data.
add_executable(fear2_dx11_probe EXCLUDE_FROM_ALL
    platform/switch/dxvk_test_main.cpp platform/switch/dxvk_checks.cpp
    platform/switch/dxvk_preflight.cpp)
target_include_directories(fear2_dx11_probe PRIVATE "${CMAKE_SOURCE_DIR}/runtime/include")
target_link_libraries(fear2_dx11_probe PRIVATE dxvk_d3d9 SDL3::SDL3 OpenAL::OpenAL)
nx_generate_nacp(fear2_dx11_probe.nacp NAME "FEAR 2 Switch 2 GPU test"
    AUTHOR "Fear2Recomp" VERSION "0.1.0")
nx_create_nro(fear2_dx11_probe NACP fear2_dx11_probe.nacp)
