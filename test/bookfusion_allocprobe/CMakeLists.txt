# BookFusion allocation-survivor test: the reader open sync and its highlight follow-up through the real
# firmware code (src/bookfusion, lib/BookFusion*, ClippingStore, SyncFiles) against an in-process mock of the
# BookFusion API, with malloc/free interposed (AllocProbe.cpp). It checks that no block allocated while the
# radio was up outlives the radio in internal RAM (the X4 Pro placement, AllocProbe.h), and prints the call
# sites of what it finds (ProbeMain.cpp explains the runs and the checks).
#
#   cmake -S test/bookfusion_allocprobe -B build-allocprobe -G Ninja [-DARDUINOJSON_DIR=<ArduinoJson/src>]
#   cmake --build build-allocprobe && ctest --test-dir build-allocprobe --output-on-failure
#   build-allocprobe/allocprobe 20 3            # the full report
#
# No sanitizers (they interpose malloc themselves). Linked without PIE so addr2line resolves call sites.
cmake_minimum_required(VERSION 3.16)
project(bookfusion_allocprobe C CXX)
set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()
enable_testing()
# ArduinoJson: a local src/ directory, or the same pin as platformio.ini (bblanchon/ArduinoJson @ 7.4.2).
set(ARDUINOJSON_DIR "" CACHE PATH "ArduinoJson 7.4.2 src/ directory (header only); empty: FetchContent")
if(NOT EXISTS "${ARDUINOJSON_DIR}/ArduinoJson.h")
  include(FetchContent)
  FetchContent_Declare(
    arduinojson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG v7.4.2
  )
  FetchContent_GetProperties(arduinojson)
  if(NOT arduinojson_POPULATED)
    FetchContent_Populate(arduinojson)
  endif()
  set(ARDUINOJSON_DIR "${arduinojson_SOURCE_DIR}/src")
endif()

find_package(Threads REQUIRED)

add_executable(allocprobe
  AllocProbe.cpp
  ProbeMain.cpp
  ProbeServer.cpp
  ProbeStubs.cpp
  ${REPO_ROOT}/test/bookfusion_position/support/TestBook.cpp
  ${REPO_ROOT}/test/bookfusion_position/support/ZipArchive.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlText.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlMapper.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlList.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlMap.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlReconcile.cpp
  ${REPO_ROOT}/lib/BookFusionHighlights/BfhlPush.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionCfi.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionChapterWalker.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionEpubSource.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionPosition.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionSpineMap.cpp
  ${REPO_ROOT}/lib/BookFusionPosition/BookFusionStatus.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionApi.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionBookState.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionJson.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionSidecar.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionSyncPolicy.cpp
  ${REPO_ROOT}/lib/BookFusionSync/BookFusionTitleMatch.cpp
  ${REPO_ROOT}/lib/BookFusionAccount/BookFusionAuthApi.cpp
  ${REPO_ROOT}/lib/Serialization/PersistableStore.cpp
  ${REPO_ROOT}/lib/Serialization/AtomicFile.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ContainerParser.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/uzlib/src/uzlib_checksums.c
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
  ${REPO_ROOT}/src/bookfusion/BookFusionHighlights.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionHighlightNet.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionClippingBridge.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionSyncWorker.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionSyncService.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionNet.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionSyncLog.cpp
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/src/sync/SyncFiles.cpp
  ${REPO_ROOT}/src/clippings/ClippingIdentity.cpp
)
# stubs/ first: its HalStorage.h, Epub.h, BookFusionStore.h, WiFi.h ... replace the firmware ones.
target_include_directories(allocprobe PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${REPO_ROOT}/test/bookfusion_position/stubs
  ${REPO_ROOT}/test/bookfusion_position/support
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/BookFusionHighlights
  ${REPO_ROOT}/lib/BookFusionPosition
  ${REPO_ROOT}/lib/BookFusionSync
  ${REPO_ROOT}/lib/BookFusionAccount
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/uzlib/src
  ${REPO_ROOT}/lib/expat
  ${REPO_ROOT}/lib/XmlParserUtils
  ${REPO_ROOT}/lib/Epub
  ${ARDUINOJSON_DIR}
)
target_compile_definitions(allocprobe PRIVATE FREEINK_DEVICE_X4PRO=1 XML_GE=0 XML_CONTEXT_BYTES=0)
set_source_files_properties(${REPO_ROOT}/src/clippings/ClippingIdentity.cpp PROPERTIES COMPILE_DEFINITIONS SIMULATOR)
target_compile_options(allocprobe PRIVATE -O1 -g -fno-pie -fno-omit-frame-pointer -fno-exceptions
  -Wno-deprecated-declarations)
target_link_options(allocprobe PRIVATE -no-pie -rdynamic)
set_target_properties(allocprobe PROPERTIES POSITION_INDEPENDENT_CODE OFF)
# Plain library names: the imported targets add -isystem /usr/include, which breaks <cstdlib>.
target_link_libraries(allocprobe PRIVATE z crypto Threads::Threads dl)
get_filename_component(REPO_ROOT_ABS "${REPO_ROOT}" ABSOLUTE)
set_source_files_properties(${REPO_ROOT}/test/bookfusion_position/support/TestBook.cpp PROPERTIES COMPILE_DEFINITIONS BFPOS_REPO_ROOT="${REPO_ROOT_ABS}")
set_source_files_properties(${REPO_ROOT}/lib/Epub/Epub/parsers/ContainerParser.cpp PROPERTIES COMPILE_OPTIONS "-include;cstring")

# The session policy: nothing of a radio session outlives it in internal RAM.
add_test(NAME BookFusionAllocSurvivor COMMAND allocprobe 20 3)
add_test(NAME BookFusionAllocSurvivorNoHighlights COMMAND allocprobe 20 3 --no-highlights)
# A large list (written to the SD in 2 KB chunks, parsed and reconciled) and many local clippings.
add_test(NAME BookFusionAllocSurvivorLargeList COMMAND allocprobe 1000 100)
# Not signed in at boot: the first radio session prepares the never-freed objects before the driver's init.
add_test(NAME BookFusionAllocSurvivorSessionPrep COMMAND allocprobe 20 3 --session-prep)
# The model sees the bugs of the firmware before the policy and before prepareRadio() (else the checks above
# prove nothing).
add_test(NAME BookFusionAllocSurvivorOldPolicy COMMAND allocprobe 20 3 --old-policy)
add_test(NAME BookFusionAllocSurvivorNoPrep COMMAND allocprobe 20 3 --no-prep)
set_tests_properties(BookFusionAllocSurvivor BookFusionAllocSurvivorNoHighlights BookFusionAllocSurvivorLargeList
  BookFusionAllocSurvivorSessionPrep BookFusionAllocSurvivorOldPolicy BookFusionAllocSurvivorNoPrep
  PROPERTIES TIMEOUT 600)
