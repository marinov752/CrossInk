cmake_minimum_required(VERSION 3.16)

# Native tests for lib/BookFusionSync. Standalone project (test/CMakeLists.txt
# is upstream's and stays untouched in the fork):
#   cmake -S test/bookfusion_sync -B ~/build-bf -G Ninja
#   cmake --build ~/build-bf && ctest --test-dir ~/build-bf --output-on-failure
# It also works through add_subdirectory() from test/CMakeLists.txt.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(bookfusion_sync_tests LANGUAGES C CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
  endif()
  set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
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
  include(GoogleTest)
endif()

include(FetchContent)
# Same pin as platformio.ini (bblanchon/ArduinoJson @ 7.4.2). A declaration
# made earlier by the parent tree wins, which is the same version.
FetchContent_Declare(
  arduinojson
  GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
  GIT_TAG v7.4.2
)
FetchContent_MakeAvailable(arduinojson)

set(BF_LIB "${REPO_ROOT}/lib/BookFusionSync")

add_executable(BookFusionSyncTest
  BookFusionApiTest.cpp
  BookFusionSyncPolicyTest.cpp
  BookFusionBookStateTest.cpp
  BookFusionSidecarTest.cpp
  BookFusionPageSearchTest.cpp
  BookFusionTrustTest.cpp
  BookFusionHousekeepingTest.cpp
  ${BF_LIB}/BookFusionApi.cpp
  ${BF_LIB}/BookFusionBookState.cpp
  ${BF_LIB}/BookFusionJson.cpp
  ${BF_LIB}/BookFusionSidecar.cpp
  ${BF_LIB}/BookFusionSyncPolicy.cpp
  ${BF_LIB}/BookFusionTitleMatch.cpp
  ${BF_LIB}/BookFusionTrust.cpp
  ${REPO_ROOT}/lib/Serialization/PersistableStore.cpp
  ${REPO_ROOT}/lib/Serialization/AtomicFile.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

# Stubs first so <HalStorage.h>, <Logging.h> and <Arduino.h> resolve to them.
target_include_directories(BookFusionSyncTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${BF_LIB}
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Memory
)

set(BF_SANITIZERS -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
# GCC 13 at -O2/-O3 with sanitizers reports maybe-uninitialized false
# positives inside ArduinoJson's iterators (even as a system header): keep
# them visible but not fatal.
target_compile_options(BookFusionSyncTest PRIVATE -Wall -Wextra -Werror -Wno-deprecated-declarations
  $<$<CXX_COMPILER_ID:GNU>:-Wno-error=maybe-uninitialized> ${BF_SANITIZERS})
target_link_options(BookFusionSyncTest PRIVATE ${BF_SANITIZERS})
target_link_libraries(BookFusionSyncTest PRIVATE GTest::gtest_main ArduinoJson)

gtest_discover_tests(BookFusionSyncTest DISCOVERY_TIMEOUT 60)

# Guard: the account/sync fixtures and lib/BookFusion* hold synthetic titles,
# authors and book ids only.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME BookFusionFixturePrivacy
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/privacy_fixture_check.py ${REPO_ROOT})
  # Guard: the certificate authorities pinned for www.bookfusion.com are the reviewed roots (openssl CLI, no network).
  add_test(NAME BookFusionTrustPins
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/trust_pins_check.py ${REPO_ROOT})
endif()

# Release and merge housekeeping (review 2026-12-20, task 11): the release
# workflow, the update address of BookFusion builds, the release numbering.
if(Python3_Interpreter_FOUND)
  add_test(NAME BookFusionHousekeeping
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/housekeeping_check.py ${REPO_ROOT})
endif()
