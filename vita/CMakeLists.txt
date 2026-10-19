# Anki for Vita on the console: the engine (src/core) and its Vita platform (src/vita: SceNet, sceIo,
# SQLite's VFS) linked into one eboot.bin, packaged as ANKV00001, a normal application (no
# ATTRIBUTE: the game's memory budget, not a system app's). The host build is ../CMakeLists.txt.
#
#   cmake -S vita -B <build> [-DAFV_OPT=-Os]   (VITASDK set; the toolchain is picked from it)
#   cmake --build <build>                       -> <build>/eboot.bin, <build>/anki_for_vita.vpk
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain")
  else()
    message(FATAL_ERROR "Set VITASDK (or CMAKE_TOOLCHAIN_FILE) to build for the Vita")
  endif()
endif()

project(anki_for_vita_app C)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(AFV_TITLE_ID ANKV00001)
set(AFV_TITLE "Anki for Vita")
set(AFV_VPK_VERSION 00.10) # engine.h AFV_APP_VERSION 0.1.0, as PARAM.SFO's ##.##

get_filename_component(AFV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(AFV_OPT "-O2" CACHE STRING "Optimization of the engine, SQLite, zstd and BearSSL (-O2; -Os for the size comparison)")
separate_arguments(AFV_SYNC_OPT UNIX_COMMAND "${AFV_OPT}")
set(AFV_SYNC_VITA ON) # SQLite with SQLITE_OS_OTHER=1: src/vita/sqlite_vfs.c is its VFS

# The Vita's client refuses http:// (src/core/sync.c stops the compile when AFV_SYNC_ALLOW_HTTP
# meets __vita__); this refuses it at configure time too.
if(DEFINED AFV_SYNC_ALLOW_HTTP OR CMAKE_C_FLAGS MATCHES "AFV_SYNC_ALLOW_HTTP" OR AFV_OPT MATCHES "AFV_SYNC_ALLOW_HTTP")
  message(FATAL_ERROR "AFV_SYNC_ALLOW_HTTP is a host test build's flag; the Vita build never defines it")
endif()

include(${AFV_ROOT}/cmake/Deps.cmake)
# SQLite's default allocator without a heap: every allocation is memsys5's on the engine's block
# (src/core/col.c, SQLITE_CONFIG_HEAP before each use), and one made before it fails instead of
# taking newlib's malloc. (Here, not in Deps.cmake: the host build keeps the system allocator.)
target_compile_definitions(afv_sqlite PRIVATE SQLITE_ZERO_MALLOC)

file(GLOB AFV_CORE_SRC ${AFV_ROOT}/src/core/*.c)
file(GLOB AFV_VITA_SRC ${AFV_ROOT}/src/vita/*.c)

set(AFV_ELF anki_for_vita)
add_executable(${AFV_ELF} ${AFV_CORE_SRC} ${AFV_VITA_SRC})
target_include_directories(${AFV_ELF} PRIVATE ${AFV_ROOT}/src/core ${AFV_ROOT}/src/vita)
target_compile_options(${AFV_ELF} PRIVATE ${AFV_SYNC_OPT} -ffunction-sections -fdata-sections
  -Wall -Wextra -Wno-unused-parameter)
target_link_options(${AFV_ELF} PRIVATE -Wl,--gc-sections -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${AFV_ELF}.map)
target_link_libraries(${AFV_ELF} PRIVATE
  afv_sqlite afv_zstd afv_bearssl_tls
  SceNet_stub SceNetCtl_stub SceSysmodule_stub SceRtc_stub SceIofilemgr_stub SceLibKernel_stub
  SceKernelThreadMgr_stub SceProcessmgr_stub)

# eboot.bin: no UNSAFE (SceNet and ux0:data/ need no extended permissions), no ATTRIBUTE.
vita_create_self(eboot.bin ${AFV_ELF})
vita_create_vpk(${AFV_ELF}.vpk ${AFV_TITLE_ID} eboot.bin
  VERSION ${AFV_VPK_VERSION}
  NAME "${AFV_TITLE}")
