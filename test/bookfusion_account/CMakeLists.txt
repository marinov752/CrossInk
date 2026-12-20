cmake_minimum_required(VERSION 3.16)
# Standalone CrossInk-fork test project for the BookFusion account store, the
# pure device-code/profile API helpers and the Last sync time text
# (lib/BookFusionAccount). It is not listed
# in test/CMakeLists.txt; build it out of tree:
#   cmake -S test/bookfusion_account -B ~/build-bf-account -G Ninja
#   cmake --build ~/build-bf-account && ctest --test-dir ~/build-bf-account
# FetchContent needs github.com unless FETCHCONTENT_SOURCE_DIR_GOOGLETEST and
# FETCHCONTENT_SOURCE_DIR_ARDUINOJSON point at local checkouts.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(bookfusion_account_tests LANGUAGES C CXX)
  set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  include(FetchContent)
  FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.17.0)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  include(GoogleTest)
endif()
if(NOT TARGET ArduinoJson)
  include(FetchContent)
  FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2)
  FetchContent_MakeAvailable(arduinojson)
endif()

add_executable(BookFusionAccountTest
  BookFusionAccountTest.cpp
  ${REPO_ROOT}/lib/BookFusionAccount/BookFusionStore.cpp
  ${REPO_ROOT}/lib/BookFusionAccount/BookFusionAuthApi.cpp
  ${REPO_ROOT}/lib/BookFusionAccount/BookFusionTimeText.cpp
  ${REPO_ROOT}/lib/Serialization/PersistableStore.cpp
  ${REPO_ROOT}/lib/Serialization/AtomicFile.cpp
  ${REPO_ROOT}/lib/Serialization/ObfuscationUtils.cpp)
# stubs first: Arduino.h, HalStorage.h, Logging.h, esp_mac.h, base64.h, mbedtls/base64.h.
target_include_directories(BookFusionAccountTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/BookFusionAccount
  ${REPO_ROOT}/lib/Serialization)
target_compile_options(BookFusionAccountTest PRIVATE
  -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
target_link_options(BookFusionAccountTest PRIVATE -fsanitize=address,undefined)
target_link_libraries(BookFusionAccountTest PRIVATE GTest::gtest_main ArduinoJson)
gtest_discover_tests(BookFusionAccountTest)

# What a network client may not reach of BookFusion's files (src/network/ProtectedPaths.h, header only).
# SIMULATOR_DEVICE_X4_PRO=1 makes BookFusionConfig.h set CROSSINK_BOOKFUSION, as the X4 Pro builds do.
add_executable(BookFusionProtectedPathsTest BookFusionProtectedPathsTest.cpp)
target_include_directories(BookFusionProtectedPathsTest PRIVATE ${REPO_ROOT}/src)
target_compile_definitions(BookFusionProtectedPathsTest PRIVATE SIMULATOR_DEVICE_X4_PRO=1)
target_compile_options(BookFusionProtectedPathsTest PRIVATE
  -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
target_link_options(BookFusionProtectedPathsTest PRIVATE -fsanitize=address,undefined)
target_link_libraries(BookFusionProtectedPathsTest PRIVATE GTest::gtest_main)
gtest_discover_tests(BookFusionProtectedPathsTest)

# The same header as other targets build it (no X4 Pro macro, CROSSINK_BOOKFUSION 0): upstream's entries only.
add_executable(BookFusionProtectedPathsUpstreamTest BookFusionProtectedPathsUpstreamTest.cpp)
target_include_directories(BookFusionProtectedPathsUpstreamTest PRIVATE ${REPO_ROOT}/src)
target_compile_options(BookFusionProtectedPathsUpstreamTest PRIVATE
  -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
target_link_options(BookFusionProtectedPathsUpstreamTest PRIVATE -fsanitize=address,undefined)
target_link_libraries(BookFusionProtectedPathsUpstreamTest PRIVATE GTest::gtest_main)
gtest_discover_tests(BookFusionProtectedPathsUpstreamTest)

# The servers still call those checks (source guard: no test here runs the File Transfer servers).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME BookFusionProtectedPathsWiring
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/protected_wiring_check.py ${REPO_ROOT})
endif()
