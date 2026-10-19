# The app's screens on the host (src/app with the scripted SDK of host/tests/stubs and the fake engine
# of host/tests/fake_engine.c), and their tests, every one under AddressSanitizer and
# UndefinedBehaviorSanitizer (AGENTS.md). The engine's own host build and its tests against a local
# sync server are the engine's (bee-san/Anki_for_vita#1).
#
#   cmake -S host/tests -B build/app-host -G Ninja && cmake --build build/app-host && ctest --test-dir build/app-host
cmake_minimum_required(VERSION 3.16)
project(anki_for_vita_app_tests C)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
get_filename_component(AFV_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
option(AFV_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" ON)
if(AFV_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()
add_compile_options(-Wall -Wextra -Werror)
find_package(Threads REQUIRED)
enable_testing()

set(AFV_STUBS ${AFV_ROOT}/host/tests/stubs)
set(AFV_INCLUDES ${AFV_STUBS} ${AFV_ROOT}/host/tests ${AFV_ROOT}/src/app ${AFV_ROOT}/src/core ${AFV_ROOT}/src/index
  ${AFV_ROOT}/src/vita
  ${AFV_ROOT}/third_party/jsmn ${AFV_ROOT}/third_party/acutest/include)

# The scripted SDK: the memory card (sdk_io.c) and the rest (sdk.c).
add_library(afv_test_sdk STATIC ${AFV_STUBS}/sdk_io.c ${AFV_STUBS}/sdk.c)
target_include_directories(afv_test_sdk PUBLIC ${AFV_INCLUDES})
target_link_libraries(afv_test_sdk PUBLIC Threads::Threads)

# The app's code but its Vita entry and its engine (src/app/main.c, engine_none.c).
set(AFV_APP_SRC
  ${AFV_ROOT}/src/app/applog.c ${AFV_ROOT}/src/app/buttons_vita.c
  ${AFV_ROOT}/src/app/draw.c ${AFV_ROOT}/src/app/counts.c ${AFV_ROOT}/src/app/job.c ${AFV_ROOT}/src/app/json.c
  ${AFV_ROOT}/src/app/linebreak.c ${AFV_ROOT}/src/app/selftest.c ${AFV_ROOT}/src/app/shell_hold.c ${AFV_ROOT}/src/app/text_entry.c
  ${AFV_ROOT}/src/app/text_layout.c ${AFV_ROOT}/src/app/utf.c
  # the C layer's bridge-free parts the app uses, as in the Vita build (vita/CMakeLists.txt): the
  # account file's module over src/vita/vita_fs.c on the scripted memory card (its own tests are the
  # engine's: tests/unit/test_core.c)
  ${AFV_ROOT}/src/core/arena.c ${AFV_ROOT}/src/core/account.c ${AFV_ROOT}/src/core/fs.c ${AFV_ROOT}/src/core/jstream.c
  ${AFV_ROOT}/src/core/names.c ${AFV_ROOT}/src/core/roots.c ${AFV_ROOT}/src/index/afv_sha256.c
  ${AFV_ROOT}/src/vita/vita_fs.c)
add_library(afv_app_common STATIC ${AFV_APP_SRC})
target_link_libraries(afv_app_common PUBLIC afv_test_sdk)
# The owner's test build (src/app/flavour.h): the same code with AFV_TEST_BUILD.
add_library(afv_app_common_test STATIC ${AFV_APP_SRC})
target_compile_definitions(afv_app_common_test PUBLIC AFV_TEST_BUILD=1)
target_link_libraries(afv_app_common_test PUBLIC afv_test_sdk)

add_executable(afv-applog-tests ${AFV_ROOT}/host/tests/test_applog.c)
target_link_libraries(afv-applog-tests afv_app_common)
add_test(NAME applog COMMAND afv-applog-tests)

add_executable(afv-counts-tests ${AFV_ROOT}/host/tests/test_counts.c)
target_link_libraries(afv-counts-tests afv_app_common)
add_test(NAME counts COMMAND afv-counts-tests)

# The screens with the fake engine; once as the Vita builds them (http:// refused), once with the
# host test flag AFV_SYNC_ALLOW_HTTP (only its own test runs there).
foreach(_afv IN ITEMS app app-http)
  add_executable(afv-${_afv}-tests ${AFV_ROOT}/host/tests/test_app.c ${AFV_ROOT}/src/app/app.c
    ${AFV_ROOT}/host/tests/fake_engine.c)
  target_link_libraries(afv-${_afv}-tests afv_app_common)
endforeach()
target_compile_definitions(afv-app-http-tests PRIVATE AFV_SYNC_ALLOW_HTTP=1)
add_test(NAME app COMMAND afv-app-tests)
add_executable(afv-app-testbuild-tests ${AFV_ROOT}/host/tests/test_app.c ${AFV_ROOT}/src/app/app.c
  ${AFV_ROOT}/host/tests/fake_engine.c)
target_link_libraries(afv-app-testbuild-tests afv_app_common_test)
add_test(NAME app_testbuild COMMAND afv-app-testbuild-tests the_test_build_s_version the_self_test_page
  a_self_test_that_fails_and_one_stopped export_logs)
add_test(NAME app_http COMMAND afv-app-http-tests an_http_address_with_the_test_flag)

# The Vita entry (src/app/main.c) itself, its loop driven by the scripted controls.
add_executable(afv-main-tests ${AFV_ROOT}/host/tests/test_main.c ${AFV_ROOT}/src/app/main.c ${AFV_ROOT}/src/app/app.c
  ${AFV_ROOT}/host/tests/fake_engine.c)
set_source_files_properties(${AFV_ROOT}/src/app/main.c PROPERTIES COMPILE_DEFINITIONS main=afv_vita_main)
target_link_libraries(afv-main-tests afv_app_common)
add_test(NAME main COMMAND afv-main-tests)

# The Vita build's engine stand-in (src/app/engine_none.c).
add_executable(afv-engine-none-tests ${AFV_ROOT}/host/tests/test_engine_none.c ${AFV_ROOT}/src/app/engine_none.c)
target_link_libraries(afv-engine-none-tests afv_app_common)
add_test(NAME engine_none COMMAND afv-engine-none-tests)

# Not a test: the screens' recorded frames as JSON lines, for tools/render_frames.py's pictures.
add_executable(afv-render-pages ${AFV_ROOT}/host/tests/render_pages.c ${AFV_ROOT}/src/app/app.c
  ${AFV_ROOT}/host/tests/fake_engine.c)
target_link_libraries(afv-render-pages afv_app_common)

# Each test in a temporary directory of its own, which the suite removes (host/tests/test_tmpdir.h).
get_property(_afv_tests DIRECTORY PROPERTY TESTS)
foreach(_afv_test IN LISTS _afv_tests)
  set_property(TEST ${_afv_test} PROPERTY ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}/tmp")
endforeach()
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/tmp)
