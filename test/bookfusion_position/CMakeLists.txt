# Standalone tests for lib/BookFusionPosition (exact CrossInk <-> BookFusion position conversion).
#
#   cmake -S test/bookfusion_position -B build-bfpos -G Ninja
#   cmake --build build-bfpos && ctest --test-dir build-bfpos --output-on-failure
#
# Everything is built with ASan + UBSan. expat is the repository copy with the firmware's flags
# (XML_GE=0, XML_CONTEXT_BYTES=0), so entity and error behaviour matches the device.
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(bookfusion_position_tests C CXX)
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

include(GoogleTest)
find_package(ZLIB REQUIRED)
get_filename_component(BFPOS_REPO_ROOT_ABS "${REPO_ROOT}" ABSOLUTE)

set(BFPOS_SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
set(BFPOS_WARNINGS -Wall -Wextra -pedantic)

# --- expat, firmware configuration --------------------------------------------------------------------------
add_library(bfpos_expat STATIC
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
)
target_include_directories(bfpos_expat PUBLIC ${REPO_ROOT}/lib/expat)
target_compile_definitions(bfpos_expat PUBLIC XML_GE=0 XML_CONTEXT_BYTES=0)
target_compile_options(bfpos_expat PRIVATE ${BFPOS_SANITIZE})
target_link_options(bfpos_expat PUBLIC ${BFPOS_SANITIZE})

# --- lib/BookFusionPosition with its repository dependencies -----------------------------------------------
set(BFPOS_LIB_DIR ${REPO_ROOT}/lib/BookFusionPosition)
add_library(bfpos_lib STATIC
  ${BFPOS_LIB_DIR}/BookFusionCfi.cpp
  ${BFPOS_LIB_DIR}/BookFusionChapterWalker.cpp
  ${BFPOS_LIB_DIR}/BookFusionEpubSource.cpp
  ${BFPOS_LIB_DIR}/BookFusionPosition.cpp
  ${BFPOS_LIB_DIR}/BookFusionSpineMap.cpp
  ${BFPOS_LIB_DIR}/BookFusionStatus.cpp
)
add_library(bfpos_repo_deps STATIC
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ContainerParser.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
foreach(target bfpos_lib bfpos_repo_deps)
  # stubs/ first: its Epub.h, Logging.h and Print.h replace the firmware ones.
  target_include_directories(${target} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${BFPOS_LIB_DIR}
    ${REPO_ROOT}/lib/Epub
    ${REPO_ROOT}/lib/Memory
    ${REPO_ROOT}/lib/Utf8
    ${REPO_ROOT}/lib/XmlParserUtils
  )
  target_compile_options(${target} PRIVATE ${BFPOS_WARNINGS} ${BFPOS_SANITIZE})
  target_link_libraries(${target} PUBLIC bfpos_expat)
endforeach()
target_compile_options(bfpos_lib PRIVATE -Werror -Wshadow -Wconversion -Wno-sign-conversion)
target_link_libraries(bfpos_lib PUBLIC bfpos_repo_deps)

add_library(bfpos_support STATIC
  support/TestBook.cpp
  support/ZipArchive.cpp
)
target_include_directories(bfpos_support PUBLIC support)
target_compile_definitions(bfpos_support PRIVATE BFPOS_REPO_ROOT="${BFPOS_REPO_ROOT_ABS}")
target_compile_options(bfpos_support PRIVATE ${BFPOS_WARNINGS} -Werror ${BFPOS_SANITIZE})
target_link_libraries(bfpos_support PUBLIC bfpos_lib ZLIB::ZLIB)

# --- unit tests ----------------------------------------------------------------------------------------------
add_executable(BookFusionPositionTest
  BookFusionCfiTest.cpp
  BookFusionSpineMapTest.cpp
  BookFusionWalkerTest.cpp
  BookFusionPositionTest.cpp
)
target_compile_options(BookFusionPositionTest PRIVATE ${BFPOS_WARNINGS} -Werror ${BFPOS_SANITIZE})
target_compile_definitions(BookFusionPositionTest PRIVATE BFPOS_REPO_ROOT="${BFPOS_REPO_ROOT_ABS}")
target_link_libraries(BookFusionPositionTest PRIVATE bfpos_support GTest::gtest_main)
gtest_discover_tests(BookFusionPositionTest)

# --- parity with ChapterHtmlSlimParser's source offsets -----------------------------------------------------
# Compiles the real layout parser exactly as test/chapter_html_slim_parser does (same stubs), but against the
# repository expat with firmware flags. It cannot share a binary with the stub Epub above (different Epub).
set(SLIM_DIR ${REPO_ROOT}/test/chapter_html_slim_parser)
add_executable(BookFusionParityTest
  parity/BookFusionParityTest.cpp
  support/ZipArchive.cpp
  ${BFPOS_LIB_DIR}/BookFusionCfi.cpp
  ${BFPOS_LIB_DIR}/BookFusionChapterWalker.cpp
  ${BFPOS_LIB_DIR}/BookFusionStatus.cpp
  ${SLIM_DIR}/ParserLinkStubs.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDimsProbe.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ChapterHtmlSlimParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ParsedText.cpp
  ${REPO_ROOT}/lib/Epub/Epub/hyphenation/HyphenationCommon.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(BookFusionParityTest PRIVATE
  ${SLIM_DIR}/stubs
  support
  ${BFPOS_LIB_DIR}
  ${REPO_ROOT}
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/MemoryBudget
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Epub/Epub/parsers
  ${REPO_ROOT}/lib/Epub/Epub/css
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/MiniBidi
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/XmlParserUtils
  ${REPO_ROOT}/lib/Epub/Epub/tables
)
# CROSSINK_BOOKFUSION=1: the layout parser as the X4 Pro builds it (injected image alt text is synthetic).
target_compile_definitions(BookFusionParityTest PRIVATE BFPOS_REPO_ROOT="${BFPOS_REPO_ROOT_ABS}" CROSSINK_BOOKFUSION=1)
target_compile_options(BookFusionParityTest PRIVATE ${BFPOS_WARNINGS} ${BFPOS_SANITIZE})
target_link_libraries(BookFusionParityTest PRIVATE bfpos_expat ZLIB::ZLIB GTest::gtest_main)
gtest_discover_tests(BookFusionParityTest)

# --- bfpos_cli: per-book JSON lines for differential testing against crosspoint-sync -----------------------
add_executable(bfpos_cli tools/bfpos_cli.cpp)
target_compile_options(bfpos_cli PRIVATE ${BFPOS_WARNINGS} -Werror ${BFPOS_SANITIZE})
target_link_libraries(bfpos_cli PRIVATE bfpos_support)

set(BFPOS_CLI_BOOK ${BFPOS_REPO_ROOT_ABS}/test/epubs/test_reader_rendering_matrix.epub)
add_test(NAME bfpos_cli_encode COMMAND bfpos_cli ${BFPOS_CLI_BOOK} --samples 4 --no-stdin)
set_tests_properties(bfpos_cli_encode PROPERTIES
  PASS_REGULAR_EXPRESSION "\"type\":\"encode\".*\"status\":\"Ok\""
  FAIL_REGULAR_EXPRESSION "\"status\":\"(ParseError|ReadFailed|NoMemory)\"")
add_test(NAME bfpos_cli_decode_stdin
  COMMAND sh -c "printf 'epubcfi(/6/4!/4/2/1:0)\\nnot a cfi\\n' | \"$<TARGET_FILE:bfpos_cli>\" \"${BFPOS_CLI_BOOK}\" --samples 1")
set_tests_properties(bfpos_cli_decode_stdin PROPERTIES
  PASS_REGULAR_EXPRESSION "\"type\":\"decode\".*\"status\":\"BadCfi\"")
