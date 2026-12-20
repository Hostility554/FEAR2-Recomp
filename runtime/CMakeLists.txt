add_library(recomp_runtime STATIC
  src/memory.cpp
  src/heap.cpp
  src/loader.cpp
  src/dispatch.cpp
  src/thread.cpp
  src/cpu.cpp
  src/seh.cpp
  src/watch.cpp
  src/profiler.cpp
  src/profiler_switch.cpp)
# recomp_win_setjmp/recomp_win_longjmp (recomp/seh.h): only the headless
# Windows debug harness needs these (every real target is POSIX already).
# FEAR2_HEADLESS, not WIN32/MINGW -- both read false configuring from
# inside MSYS2's own bash even with a real native ucrt64 MinGW compiler.
if(FEAR2_HEADLESS)
  target_sources(recomp_runtime PRIVATE src/win_setjmp.S)
endif()
target_include_directories(recomp_runtime PUBLIC include)
target_compile_options(recomp_runtime PRIVATE -Wall -Wno-unused-parameter)
find_package(Threads REQUIRED)
target_link_libraries(recomp_runtime PUBLIC Threads::Threads)
