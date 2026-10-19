# Anki for Vita for the Vita: the app (src/app) as a normal application, its VPK (title ID
# ANKV00001) with the LiveArea placeholder art (assets/), and the checks a release needs:
# tools/check_app_assets.py on the VPK (the PNG rules and param.sfo). The engine of this build is
# src/app/engine_none.c until the engine's branch (bee-san/Anki_for_vita#1) is wired in: it has no
# network code at all.
#
#   python3 tools/setup_vita_deps.py --prefix build/vita-deps
#   cmake -S vita -B build/vita -DCMAKE_BUILD_TYPE=Release -DAFV_VITA_DEPS=$PWD/build/vita-deps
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
set(AFV_APP_VERSION "0.1.0") # src/core/engine.h AFV_APP_VERSION; the VPK's APP_VER below
set(AFV_APP_VER "00.10")

file(GLOB AFV_APP_SRC ${AFV_ROOT}/src/app/*.c)
# src/vita/fs.c: the engine's files over sceIo (feat/engine), given to the engine by src/app/main.c. Its
# #include "fs.h" finds its own src/vita/fs.h first (the same name as src/core/fs.h's): src/core/fs.h is
# included ahead of it.
add_executable(AnkiForVita ${AFV_APP_SRC} ${AFV_ROOT}/src/core/arena.c ${AFV_ROOT}/src/vita/fs.c)
set_source_files_properties(${AFV_ROOT}/src/vita/fs.c PROPERTIES COMPILE_OPTIONS "-include;${AFV_ROOT}/src/core/fs.h")
target_include_directories(AnkiForVita PRIVATE ${AFV_ROOT}/src/app ${AFV_ROOT}/src/core ${AFV_ROOT}/third_party/jsmn
  ${AFV_VITA_DEPS}/include)
target_link_directories(AnkiForVita PRIVATE ${AFV_VITA_DEPS}/lib)
target_compile_options(AnkiForVita PRIVATE -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections)
target_link_options(AnkiForVita PRIVATE -Wl,-q,--gc-sections)
target_link_libraries(AnkiForVita vita2d
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceTouch_stub ScePvf_stub ScePgf_stub SceIme_stub SceCommonDialog_stub
  SceSysmodule_stub SceAppMgr_stub SceAppUtil_stub SceRtc_stub SceRegistryMgr_stub SceShellSvc_stub
  SceProcessmgr_stub SceIofilemgr_stub SceLibKernel_stub SceSysmem_stub m)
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
       ${AFV_ROOT}/assets/template.xml sce_sys/livearea/contents/template.xml)
# The VPK's art and param.sfo: what the Vita's promoter takes (tools/check_app_assets.py).
add_custom_target(afv_app_assets ALL
  COMMAND ${Python3_EXECUTABLE} ${AFV_ROOT}/tools/check_app_assets.py ${CMAKE_CURRENT_BINARY_DIR}/Anki_for_vita.vpk
  DEPENDS Anki_for_vita.vpk-vpk ${AFV_ROOT}/tools/check_app_assets.py
  COMMENT "Checking the VPK's LiveArea art and param.sfo")
