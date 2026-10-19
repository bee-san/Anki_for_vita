# Anki for Vita for the Vita: the app (src/app) as a normal application, its VPK (title ID
# ANKV00001) with the LiveArea placeholder art (assets/), and the VPK's check (tools/check_app_assets.py:
# the PNG rules and param.sfo).
#
# Its engine (AFV_ENGINE):
#   none   src/app/engine_none.c: no network code at all; a sign-in or a sync says that this build
#          cannot (the default, and CI's app-vita job, which has no Rust toolchain);
#   rslib  feat/engine's C layer (src/core, src/index, src/vita) over Anki's rslib behind the bridge's
#          C ABI: AFV_RSLIB_VITA_LIB names the bridge's static library for armv7-sony-vita-newlibeabihf
#          (engine/rslib/build.sh setup vita: WORK/target-vita/armv7-sony-vita-newlibeabihf/vita-z/
#          libafv_rslib.a; CI's app-vita-rslib job).
#          The app is AGPL-3.0-or-later then (it links rslib).
# Either way the app has the C layer's bridge-free parts: src/core/account.c (the account file, the
# engine's one reader and writer: the stand-in reads and removes it too) with fs.c, jstream.c and
# names.c; inbox.c with src/index/afv_index.c (the Inbox page's "for a newer app": the sync's own rule,
# afv_inbox_file_later); and roots.c with src/index/afv_sha256.c (AnkiWeb's hosts, never pinned).
#
#   python3 tools/setup_vita_deps.py --prefix build/vita-deps
#   cmake -S vita -B build/vita -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS=$PWD/build/vita-deps \
#     [-DAFV_ENGINE=rslib -DAFV_RSLIB_VITA_LIB=/path/libafv_rslib.a]
#   cmake --build build/vita
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()
project(anki_for_vita_vita C)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Release" FORCE)
endif()
set(CMAKE_C_STANDARD 99)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(AFV_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(AFV_VITA_DEPS ${AFV_ROOT}/build/vita-deps CACHE PATH "the pinned VitaSDK packages (tools/setup_vita_deps.py)")
if(NOT EXISTS ${AFV_VITA_DEPS}/include/vita2d.h)
  message(FATAL_ERROR "no libvita2d in ${AFV_VITA_DEPS}: run python3 tools/setup_vita_deps.py --prefix ${AFV_VITA_DEPS}")
endif()
set(AFV_ENGINE none CACHE STRING "the app's engine: none or rslib")
set_property(CACHE AFV_ENGINE PROPERTY STRINGS none rslib)
set(AFV_RSLIB_VITA_LIB "" CACHE FILEPATH "the rslib bridge's static library for the Vita (AFV_ENGINE=rslib)")
set(AFV_APP_VER "00.10") # the VPK's APP_VER (src/core/engine.h AFV_APP_VERSION 0.1.0), in both flavours
# The flavour (src/app/flavour.h): release, or the owner's test build (its version AFV_APP_VERSION-AFV_TEST_TAG,
# a verbose log in ROOT/log.txt, the Self-test page and Export logs).
set(AFV_FLAVOUR release CACHE STRING "the build's flavour: release or test")
set_property(CACHE AFV_FLAVOUR PROPERTY STRINGS release test)
set(AFV_TEST_TAG "test.1" CACHE STRING "the test build's version tag (AFV_FLAVOUR=test)")

file(GLOB AFV_APP_SRC ${AFV_ROOT}/src/app/*.c)
# src/vita/vita_fs.c: the engine's files over sceIo, which src/app/main.c gives the engine.
set(AFV_CORE_SRC ${AFV_ROOT}/src/core/arena.c ${AFV_ROOT}/src/core/account.c ${AFV_ROOT}/src/core/fs.c
  ${AFV_ROOT}/src/core/inbox.c ${AFV_ROOT}/src/core/jstream.c ${AFV_ROOT}/src/core/names.c ${AFV_ROOT}/src/core/roots.c
  ${AFV_ROOT}/src/index/afv_index.c ${AFV_ROOT}/src/index/afv_sha256.c ${AFV_ROOT}/src/vita/vita_fs.c)
set(AFV_APP_LIBS)
set(AFV_APP_DEFS)
if(AFV_ENGINE STREQUAL rslib)
  if(NOT EXISTS "${AFV_RSLIB_VITA_LIB}")
    message(FATAL_ERROR "AFV_ENGINE=rslib needs AFV_RSLIB_VITA_LIB: the bridge's libafv_rslib.a for the Vita")
  endif()
  list(REMOVE_ITEM AFV_APP_SRC ${AFV_ROOT}/src/app/engine_none.c ${AFV_ROOT}/src/app/no_net.c)
  # (vita/build.sh's list, the C layer's: with AFV_CORE_SRC, all of it)
  list(APPEND AFV_CORE_SRC ${AFV_ROOT}/src/core/engine.c ${AFV_ROOT}/src/core/store_rslib.c
    ${AFV_ROOT}/src/core/index_rslib.c
    ${AFV_ROOT}/src/index/afv_index_lookup.c ${AFV_ROOT}/src/vita/vita_net.c)
  # The bridge, with newlib's threads and SceNet's sockets under it (its own driver's link:
  # engine/rslib/build.sh vita-link).
  set(AFV_APP_LIBS ${AFV_RSLIB_VITA_LIB} pthread SceNet_stub SceNetCtl_stub)
  # Anki's own heap beside the engine's arena (src/core/engine.h AFV_BRIDGE_HEAP_ESTIMATE, 8 MiB
  # [host-measured]), with room [estimate]; Rust's threads' default stack for the worker that runs it
  # [estimate: rslib's stack use on the console is not measured].
  set(AFV_APP_DEFS AFV_WITH_NET=1 AFV_HEAP_BYTES=48*1024*1024 AFV_JOB_STACK=2u*1024u*1024u)
  message(STATUS "Anki for Vita: the rslib engine (${AFV_RSLIB_VITA_LIB}); the app is AGPL-3.0-or-later")
else()
  message(STATUS "Anki for Vita: no engine (src/app/engine_none.c), no network code")
endif()

# the C layer's code with its own warnings (vita/build.sh: -Wno-unused-parameter)
set_source_files_properties(${AFV_CORE_SRC} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")
add_executable(AnkiForVita ${AFV_APP_SRC} ${AFV_CORE_SRC})
file(STRINGS ${AFV_ROOT}/src/core/engine.h _afv_version REGEX "^#define AFV_APP_VERSION \"")
string(REGEX REPLACE "^#define AFV_APP_VERSION \"([^\"]*)\".*" "\\1" AFV_VERSION "${_afv_version}")
if(AFV_FLAVOUR STREQUAL test)
  # the test build's own version for the whole build, the engine's C layer included (engine.h's is #ifndef'd)
  list(APPEND AFV_APP_DEFS AFV_TEST_BUILD=1 AFV_APP_VERSION="${AFV_VERSION}-${AFV_TEST_TAG}")
  message(STATUS "Anki for Vita: the test build ${AFV_VERSION}-${AFV_TEST_TAG}: verbose log, Self-test page")
elseif(NOT AFV_FLAVOUR STREQUAL release)
  message(FATAL_ERROR "AFV_FLAVOUR is release or test")
endif()
target_compile_definitions(AnkiForVita PRIVATE ${AFV_APP_DEFS})
target_include_directories(AnkiForVita PRIVATE ${AFV_ROOT}/src/app ${AFV_ROOT}/src/core ${AFV_ROOT}/src/index
  ${AFV_ROOT}/engine/rslib/bridge/include ${AFV_ROOT}/third_party/jsmn ${AFV_VITA_DEPS}/include)
target_link_directories(AnkiForVita PRIVATE ${AFV_VITA_DEPS}/lib)
target_compile_options(AnkiForVita PRIVATE -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections)
# VitaSDK's linker script with segment 1 one 64 KiB step later (tools/vita_ldscript.py: vita-elf-create
# needs room for the SCE data after segment 0, which a text ending near a 64 KiB boundary does not leave).
set(AFV_LDSCRIPT ${CMAKE_CURRENT_BINARY_DIR}/vita_app.ld)
execute_process(COMMAND ${Python3_EXECUTABLE} ${AFV_ROOT}/tools/vita_ldscript.py ${CMAKE_C_COMPILER} ${AFV_LDSCRIPT}
  RESULT_VARIABLE _afv_ld)
if(NOT _afv_ld EQUAL 0)
  message(FATAL_ERROR "tools/vita_ldscript.py failed")
endif()
target_link_options(AnkiForVita PRIVATE -Wl,-q,--gc-sections -Wl,-T,${AFV_LDSCRIPT})
target_link_libraries(AnkiForVita vita2d ${AFV_APP_LIBS}
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceTouch_stub ScePvf_stub ScePgf_stub SceIme_stub SceCommonDialog_stub
  SceSysmodule_stub SceAppMgr_stub SceAppUtil_stub SceRtc_stub SceRegistryMgr_stub SceShellSvc_stub
  SceProcessmgr_stub SceIofilemgr_stub SceLibKernel_stub SceSysmem_stub
  # (newlib's threads: src/vita/vita_fs.c locks its file table with a mutex, in every build)
  pthread m)
# A normal application: no ATTRIBUTE or MEMSIZE (the game budget, CDRAM). UNSAFE as Rubi's app is: the
# PS button lock (SceShellSvc) is known to work from such an app; whether a safe one may lock it is
# not verified (to test on a console), and a safe build would sandbox the network code better.
vita_create_self(eboot.bin AnkiForVita UNSAFE)
vita_create_vpk(Anki_for_vita.vpk ANKV00001 eboot.bin
  VERSION ${AFV_APP_VER} NAME "Anki for Vita"
  FILE ${AFV_ROOT}/assets/icon0.png sce_sys/icon0.png
       ${AFV_ROOT}/assets/pic0.png sce_sys/pic0.png
       ${AFV_ROOT}/assets/bg.png sce_sys/livearea/contents/bg.png
       ${AFV_ROOT}/assets/startup.png sce_sys/livearea/contents/startup.png
       ${AFV_ROOT}/assets/template.xml sce_sys/livearea/contents/template.xml
       ${AFV_ROOT}/LICENSE LICENSE.txt) # (AGPL-3.0, shipped with the app: About says where)
# The VPK's bytes made reproducible (audit-afv-deep N7: vita-pack-vpk stamps the time it ran;
# tools/repro_vpk.py fixes times, attributes and compression, SOURCE_DATE_EPOCH or 1980-01-01).
add_custom_command(TARGET Anki_for_vita.vpk-vpk POST_BUILD
  COMMAND ${Python3_EXECUTABLE} ${AFV_ROOT}/tools/repro_vpk.py ${CMAKE_CURRENT_BINARY_DIR}/Anki_for_vita.vpk
  COMMENT "Making the VPK's bytes reproducible")
# The VPK's art and param.sfo: what the Vita's promoter takes (tools/check_app_assets.py).
add_custom_target(afv_app_assets ALL
  COMMAND ${Python3_EXECUTABLE} ${AFV_ROOT}/tools/check_app_assets.py ${CMAKE_CURRENT_BINARY_DIR}/Anki_for_vita.vpk
  DEPENDS Anki_for_vita.vpk-vpk ${AFV_ROOT}/tools/check_app_assets.py
  COMMENT "Checking the VPK's LiveArea art and param.sfo")
# What the eboot imports: no network library without the engine; SceNet and SceNetCtl with it, never
# SceHttp or SceSsl (the bridge's TLS is its own, rustls with Mozilla's roots).
add_custom_target(afv_app_imports ALL
  COMMAND ${Python3_EXECUTABLE} ${AFV_ROOT}/tools/check_app_imports.py --engine ${AFV_ENGINE} $<TARGET_FILE:AnkiForVita>
  DEPENDS AnkiForVita ${AFV_ROOT}/tools/check_app_imports.py
  COMMENT "Checking the app's import libraries")
