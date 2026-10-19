# The duplicate index (docs/duplicate-index.md): the builder, a client's lookup, the host tool and
# their tests. A project of its own, so that it builds alone (ci/run.sh index):
#   cmake -S src/index -B build/index && cmake --build build/index && ctest --test-dir build/index
# and a part of the app's build (add_subdirectory(src/index)): the library afv_index.
cmake_minimum_required(VERSION 3.16)
project(afv_index C)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
get_filename_component(AFV_INDEX_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
set(AFV_INDEX_SRC ${CMAKE_CURRENT_SOURCE_DIR}/afv_index.c ${CMAKE_CURRENT_SOURCE_DIR}/afv_index_lookup.c
  ${CMAKE_CURRENT_SOURCE_DIR}/afv_sha256.c)
set(AFV_INDEX_WARN -Wall -Wextra -Wno-unused-parameter)

add_library(afv_index STATIC ${AFV_INDEX_SRC})
target_include_directories(afv_index PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(afv_index PRIVATE ${AFV_INDEX_WARN})

# Built only when this is the top project or the app asks for it (its own tests come with it then).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR OR AFV_INDEX_TESTS)
  enable_testing()
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  # the host tool (tests/index/test_afv_index.py and the measurements in docs/duplicate-index.md)
  add_executable(afv-index ${AFV_INDEX_ROOT}/host/afv_index_tool.c)
  target_compile_options(afv-index PRIVATE ${AFV_INDEX_WARN})
  target_link_libraries(afv-index afv_index)
  # the C tests, as AGENTS.md has host tests run: under AddressSanitizer and UndefinedBehaviorSanitizer
  set(AFV_SAN -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_executable(afv-index-tests ${AFV_INDEX_ROOT}/tests/index/test_afv_index.c ${AFV_INDEX_SRC})
  target_include_directories(afv-index-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(afv-index-tests PRIVATE ${AFV_INDEX_WARN} -O1 -g ${AFV_SAN})
  target_link_options(afv-index-tests PRIVATE -fsanitize=address,undefined)
  add_test(NAME index_c COMMAND afv-index-tests)
  set_tests_properties(index_c PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1")
  # the tool under the sanitizers too, for the reference's comparison on whole collections
  add_executable(afv-index-asan ${AFV_INDEX_ROOT}/host/afv_index_tool.c ${AFV_INDEX_SRC})
  target_include_directories(afv-index-asan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(afv-index-asan PRIVATE ${AFV_INDEX_WARN} -O1 -g ${AFV_SAN})
  target_link_options(afv-index-asan PRIVATE -fsanitize=address,undefined)
  add_test(NAME index_reference COMMAND ${Python3_EXECUTABLE} ${AFV_INDEX_ROOT}/tests/index/test_afv_index.py
    $<TARGET_FILE:afv-index-asan>)
  set_tests_properties(index_reference PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:abort_on_error=1")
endif()
