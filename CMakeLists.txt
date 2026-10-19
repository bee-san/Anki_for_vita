# Anki for Vita on the host: the engine's C layer (src/core: the file interface, the account,
# status.json, over the rslib bridge), the duplicate index (src/index), the host CLI and the tests.
# The bridge itself is engine/rslib (built by engine/rslib/build.sh host); AFV_RSLIB_LIB names its
# static library. Without it only the bridge-free part and its unit tests are built.
#
#   cmake -S . -B build -DAFV_RSLIB_LIB=<WORK>/target-host/release/libafv_rslib.a [-DAFV_SANITIZE=ON]
cmake_minimum_required(VERSION 3.16)
project(anki_for_vita C)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
option(AFV_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
set(AFV_RSLIB_LIB "" CACHE FILEPATH "engine/rslib's static library for the host (libafv_rslib.a)")
if(AFV_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()
set(AFV_WARN -Wall -Wextra -Wno-unused-parameter)
enable_testing()

add_subdirectory(src/index)

# the bridge-free part: arena, JSON, files, names, the inbox and outbox
add_library(afv_core STATIC src/core/arena.c src/core/jstream.c src/core/fs.c src/core/names.c src/core/inbox.c
            src/core/roots.c src/core/account.c)
target_include_directories(afv_core PUBLIC src/core)
target_link_libraries(afv_core PUBLIC afv_index)
target_compile_options(afv_core PRIVATE ${AFV_WARN})

add_library(afv_host_fs STATIC host/fs_posix.c)
target_include_directories(afv_host_fs PUBLIC host)
target_link_libraries(afv_host_fs PUBLIC afv_core)
target_compile_options(afv_host_fs PRIVATE ${AFV_WARN})

# the unit tests: names, JSON limits, the .old rule on a file system whose rename refuses an
# existing name (as the Vita's), the inbox and outbox over a fake store
add_executable(afv-unit-tests tests/unit/test_core.c)
target_link_libraries(afv-unit-tests afv_host_fs)
target_compile_options(afv-unit-tests PRIVATE ${AFV_WARN})
add_test(NAME unit COMMAND afv-unit-tests)

if(AFV_RSLIB_LIB)
  add_library(afv_engine STATIC src/core/engine.c src/core/store_rslib.c src/core/index_rslib.c)
  target_include_directories(afv_engine PUBLIC src/core engine/rslib/bridge/include)
  target_link_libraries(afv_engine PUBLIC afv_core ${AFV_RSLIB_LIB} pthread dl m)
  target_compile_options(afv_engine PRIVATE ${AFV_WARN})
  add_executable(afv-sync host/afv_sync.c)
  target_link_libraries(afv-sync afv_engine afv_host_fs)
  target_compile_options(afv-sync PRIVATE ${AFV_WARN})
endif()
