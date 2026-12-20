# Standalone round trip of the BookFusion clipping bridge (src/bookfusion/BookFusionClippingBridge.cpp) and
# the deletion-evidence hooks in src/ClippingStore.cpp, built as the X4 Pro simulator sees them
# (CROSSINK_BOOKFUSION=1). Reuses the SD fake of test/clipping_store.
#
#   cmake -S test/bookfusion_bridge -B build-bfbridge -G Ninja
#   cmake --build build-bfbridge && ctest --test-dir build-bfbridge --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(bookfusion_bridge_tests C CXX)
set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
enable_testing()

add_executable(BookFusionBridgeTest BridgeTest.cpp
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/src/bookfusion/BookFusionClippingBridge.cpp
  ${REPO_ROOT}/src/sync/SyncFiles.cpp
  ${REPO_ROOT}/src/clippings/ClippingIdentity.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/uzlib/src/uzlib_checksums.c)
target_include_directories(BookFusionBridgeTest PRIVATE stubs ${REPO_ROOT}/test/clipping_store/stubs ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Memory ${REPO_ROOT}/lib/Serialization ${REPO_ROOT}/lib/Utf8 ${REPO_ROOT}/lib/uzlib/src
  ${REPO_ROOT}/lib/BookFusionHighlights ${REPO_ROOT}/lib/BookFusionPosition)
target_compile_definitions(BookFusionBridgeTest PRIVATE SIMULATOR SIMULATOR_DEVICE_X4_PRO=1)
target_compile_options(BookFusionBridgeTest PRIVATE -UNDEBUG -fno-exceptions -Wall -Wextra
  -fsanitize=address,undefined -fno-sanitize-recover=undefined)
target_link_options(BookFusionBridgeTest PRIVATE -fsanitize=address,undefined)
if(NOT APPLE)
  find_package(OpenSSL REQUIRED)
  target_link_libraries(BookFusionBridgeTest PRIVATE OpenSSL::Crypto)
endif()
add_test(NAME BookFusionClippingBridge COMMAND BookFusionBridgeTest)
