# Standalone tests for lib/BookFusionHighlights (BookFusion highlight and note sync, stage 2).
#
#   cmake -S test/bookfusion_highlights -B build-bfhl -G Ninja
#   cmake --build build-bfhl && ctest --test-dir build-bfhl --output-on-failure
#
# Everything is built with ASan + UBSan. The chapter walker comes from lib/BookFusionPosition with the
# repository expat and the firmware's flags (XML_GE=0, XML_CONTEXT_BYTES=0); stubs are shared with
# test/bookfusion_position (Logging.h, Print.h).
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(bookfusion_highlights_tests C CXX)
  set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS ON)  # firmware: -std=gnu++2a
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
  )
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
endif()

include(FetchContent)
# Same pin as platformio.ini (bblanchon/ArduinoJson @ 7.4.2).
FetchContent_Declare(
  arduinojson
  GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
  GIT_TAG v7.4.2
)
FetchContent_MakeAvailable(arduinojson)

include(GoogleTest)

set(BFHL_SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
set(BFHL_WARNINGS -Wall -Wextra -pedantic)

add_library(bfhl_expat STATIC
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
)
target_include_directories(bfhl_expat PUBLIC ${REPO_ROOT}/lib/expat)
target_compile_definitions(bfhl_expat PUBLIC XML_GE=0 XML_CONTEXT_BYTES=0)
target_compile_options(bfhl_expat PRIVATE ${BFHL_SANITIZE})
target_link_options(bfhl_expat PUBLIC ${BFHL_SANITIZE})

set(BFHL_LIB_DIR ${REPO_ROOT}/lib/BookFusionHighlights)
set(BFPOS_LIB_DIR ${REPO_ROOT}/lib/BookFusionPosition)
add_library(bfhl_deps STATIC
  ${BFPOS_LIB_DIR}/BookFusionCfi.cpp
  ${BFPOS_LIB_DIR}/BookFusionChapterWalker.cpp
  ${BFPOS_LIB_DIR}/BookFusionStatus.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
add_library(bfhl_lib STATIC
  ${BFHL_LIB_DIR}/BfhlText.cpp
  ${BFHL_LIB_DIR}/BfhlMapper.cpp
  ${BFHL_LIB_DIR}/BfhlList.cpp
  ${BFHL_LIB_DIR}/BfhlMap.cpp
  ${BFHL_LIB_DIR}/BfhlReconcile.cpp
  ${BFHL_LIB_DIR}/BfhlPush.cpp
)
foreach(target bfhl_deps bfhl_lib)
  target_include_directories(${target} PUBLIC
    ${REPO_ROOT}/test/bookfusion_position/stubs
    ${BFHL_LIB_DIR}
    ${BFPOS_LIB_DIR}
    ${REPO_ROOT}/lib/Epub
    ${REPO_ROOT}/lib/Memory
    ${REPO_ROOT}/lib/Utf8
    ${REPO_ROOT}/lib/XmlParserUtils
  )
  target_compile_options(${target} PRIVATE ${BFHL_WARNINGS} ${BFHL_SANITIZE})
  target_link_libraries(${target} PUBLIC bfhl_expat ArduinoJson)
endforeach()
target_compile_options(bfhl_lib PRIVATE -Werror -Wshadow -Wconversion -Wno-sign-conversion)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # ArduinoJson 7.4.2 trips GCC's maybe-uninitialized at -O2 (as in test/bookfusion_sync).
  target_compile_options(bfhl_lib PRIVATE -Wno-error=maybe-uninitialized -Wno-maybe-uninitialized)
endif()
target_link_libraries(bfhl_lib PUBLIC bfhl_deps)

add_executable(BookFusionHighlightsTest
  BfhlTextTest.cpp
  BfhlMapperTest.cpp
  BfhlListTest.cpp
  BfhlSyncTest.cpp
  BfhlMapFileTest.cpp
)
target_compile_options(BookFusionHighlightsTest PRIVATE ${BFHL_WARNINGS} -Werror ${BFHL_SANITIZE})
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(BookFusionHighlightsTest PRIVATE -Wno-error=maybe-uninitialized -Wno-maybe-uninitialized)
endif()
target_link_libraries(BookFusionHighlightsTest PRIVATE bfhl_lib GTest::gtest_main)
gtest_discover_tests(BookFusionHighlightsTest)
