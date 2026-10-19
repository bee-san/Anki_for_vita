# The Anki sync client's third-party code (docs/anki-sync.md), shared by the host build
# (CMakeLists.txt) and the Vita build (vita/CMakeLists.txt):
#
# - SQLite 3.54.1's amalgamation, fetched and checked by its SHA3-256 (the hash sqlite.org
#   publishes), built single-threaded in zero-malloc mode (memsys5 on the caller's fixed block,
#   src/core/col.c) with what the sync never uses left out;
# - zstd 1.5.7's decompressor only (lib/common and lib/decompress), fetched and checked by the
#   release's SHA-256: the sync's responses are zstd frames. Requests need no compressor
#   (src/core/zstdio.c writes raw blocks);
# - BearSSL's TLS client: vendored in third_party/bearssl (commit 7bea48e, as Rubi_for_vita vendored
#   it), every source, so the linker keeps what src/core/tls.c reaches.
#
# The callers set AFV_SYNC_OPT (compile options) and, for the Vita, AFV_SYNC_VITA=ON (SQLite
# without its Unix VFS: src/vita/sqlite_vfs.c is the app's, over sceIo).
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(afv_sqlite
  URL https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip
  URL_HASH SHA3_256=92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30)
FetchContent_Declare(afv_zstd
  URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
  URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3)
# Neither archive's top level has a CMakeLists.txt: they are only unpacked.
FetchContent_MakeAvailable(afv_sqlite afv_zstd)

if(NOT DEFINED AFV_SYNC_OPT)
  set(AFV_SYNC_OPT -O2)
endif()

# SQLite: one connection on one thread (the sync worker), a rollback journal (no WAL), temporary
# tables in memory (the heap is the caller's bounded block), no extensions, no JSON functions
# (src/core/jstream.c parses the collection's JSON columns as streams), no mmap.
set(AFV_SQLITE_DEFS
  SQLITE_THREADSAFE=0 SQLITE_ENABLE_MEMSYS5 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_DQS=0 SQLITE_TEMP_STORE=3
  SQLITE_MAX_MMAP_SIZE=0 SQLITE_DEFAULT_PAGE_SIZE=4096 SQLITE_DEFAULT_SYNCHRONOUS=2 SQLITE_OMIT_AUTOINIT
  SQLITE_OMIT_DEPRECATED SQLITE_OMIT_LOAD_EXTENSION SQLITE_OMIT_SHARED_CACHE SQLITE_OMIT_UTF16
  SQLITE_OMIT_COMPLETE SQLITE_OMIT_DECLTYPE SQLITE_OMIT_TCL_VARIABLE SQLITE_OMIT_GET_TABLE SQLITE_OMIT_JSON
  SQLITE_OMIT_COMPILEOPTION_DIAGS SQLITE_OMIT_WAL SQLITE_OMIT_TRACE SQLITE_OMIT_AUTOMATIC_INDEX
  SQLITE_OMIT_DATETIME_FUNCS SQLITE_OMIT_LOCALTIME SQLITE_LIKE_DOESNT_MATCH_BLOBS SQLITE_UNTESTABLE
  SQLITE_DEFAULT_FOREIGN_KEYS=0)
if(AFV_SYNC_VITA)
  list(APPEND AFV_SQLITE_DEFS SQLITE_OS_OTHER=1 SQLITE_DISABLE_LFS=0)
endif()
add_library(afv_sqlite STATIC ${afv_sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(afv_sqlite SYSTEM PUBLIC ${afv_sqlite_SOURCE_DIR})
target_compile_definitions(afv_sqlite PUBLIC ${AFV_SQLITE_DEFS})
target_compile_options(afv_sqlite PRIVATE ${AFV_SYNC_OPT} -w -ffunction-sections -fdata-sections)

# zstd's decompressor: the single-symbol Huffman decoder and the short sequence decoder (the
# smaller code), no legacy formats, no assembly, no error strings. It never allocates: the sync
# gives it a static workspace (ZSTD_initStaticDStream) sized by each frame's window, at most
# AFV_ZSTD_WINDOW_LOG_MAX (src/core/zstdio.h).
set(_vjo_zstd ${afv_zstd_SOURCE_DIR}/lib)
add_library(afv_zstd STATIC
  ${_vjo_zstd}/common/entropy_common.c ${_vjo_zstd}/common/error_private.c ${_vjo_zstd}/common/fse_decompress.c
  ${_vjo_zstd}/common/xxhash.c ${_vjo_zstd}/common/zstd_common.c
  ${_vjo_zstd}/decompress/huf_decompress.c ${_vjo_zstd}/decompress/zstd_ddict.c
  ${_vjo_zstd}/decompress/zstd_decompress.c ${_vjo_zstd}/decompress/zstd_decompress_block.c)
target_include_directories(afv_zstd SYSTEM PUBLIC ${_vjo_zstd})
target_compile_definitions(afv_zstd PUBLIC ZSTD_STATIC_LINKING_ONLY)
target_compile_definitions(afv_zstd PRIVATE ZSTD_DISABLE_ASM=1 HUF_FORCE_DECOMPRESS_X1
  ZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT ZSTD_STRIP_ERROR_STRINGS ZSTD_LEGACY_SUPPORT=0 DEBUGLEVEL=0
  ZSTD_TRACE=0 XXH_NAMESPACE=AFV_)
target_compile_options(afv_zstd PRIVATE ${AFV_SYNC_OPT} -w -ffunction-sections -fdata-sections)

# BearSSL, all of it: the linker keeps the TLS client's parts (src/core/tls.c picks the suites).
file(GLOB_RECURSE _vjo_bearssl_src ${AFV_ROOT}/third_party/bearssl/src/*.c)
add_library(afv_bearssl_tls STATIC ${_vjo_bearssl_src})
target_include_directories(afv_bearssl_tls PUBLIC ${AFV_ROOT}/third_party/bearssl/inc
  PRIVATE ${AFV_ROOT}/third_party/bearssl/src)
target_compile_options(afv_bearssl_tls PRIVATE ${AFV_SYNC_OPT} -w -ffunction-sections -fdata-sections)
