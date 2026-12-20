cmake_minimum_required(VERSION 3.16)
# CrossInk fork: does the DEVICE's TLS library accept BookFusion's certificate chain with only the pinned
# roots (lib/BookFusionSync/BookFusionTrust)? The simulator and the e2e tests verify with OpenSSL; the X4 Pro
# verifies with wolfSSL. This project builds wolfSSL for the host from the device's library source, with the
# device's user_settings.h (as patched by scripts/patch_wolfssl.py) and the wolfSSL flags of [env:x4-pro] in
# platformio.ini, and runs the chain checks of a handshake against the chain www.bookfusion.com sent on
# 2026-12-20 (fixtures/, public certificates). It also measures the memory the checks take.
#
# It does not run on the device: no handshake, no radio, not the device's heap. See WolfPinnedChainTest.c.
#
# Needs the device library source, which PlatformIO downloads and patches at the first device build:
#   pio run -e x4-pro            (once; compile only)
#   cmake -S test/bookfusion_tls -B ~/build-bf-tls -G Ninja
#   cmake --build ~/build-bf-tls && ctest --test-dir ~/build-bf-tls --output-on-failure
# -DBF_WOLFSSL_DIR=<.../Arduino-wolfSSL/src> points at another copy.
project(bookfusion_tls_tests LANGUAGES C)
set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(BF_WOLFSSL_DIR "${REPO_ROOT}/.pio/libdeps/x4-pro/Arduino-wolfSSL/src" CACHE PATH
    "src folder of the Arduino-wolfSSL library the x4-pro build uses")
if(NOT EXISTS "${BF_WOLFSSL_DIR}/user_settings.h")
  message(FATAL_ERROR "wolfSSL source not found in ${BF_WOLFSSL_DIR}: run 'pio run -e x4-pro' once, or set BF_WOLFSSL_DIR")
endif()
file(READ "${BF_WOLFSSL_DIR}/user_settings.h" BF_WOLF_SETTINGS)
if(NOT BF_WOLF_SETTINGS MATCHES "CrossPoint wolfSSL compatibility overrides")
  message(FATAL_ERROR "${BF_WOLFSSL_DIR}/user_settings.h is not patched by scripts/patch_wolfssl.py: run 'pio run -e x4-pro' once")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${REPO_ROOT}/platformio.ini")
execute_process(
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/wolf_config.py flags ${REPO_ROOT}/platformio.ini x4-pro
  OUTPUT_VARIABLE BF_WOLF_DEFINES RESULT_VARIABLE BF_WOLF_DEFINES_RESULT)
if(NOT BF_WOLF_DEFINES_RESULT EQUAL 0)
  message(FATAL_ERROR "could not read the wolfSSL flags of [env:x4-pro] from platformio.ini")
endif()
message(STATUS "wolfSSL flags of [env:x4-pro]: ${BF_WOLF_DEFINES}")

# The pinned roots as a PEM file, from the source the firmware compiles.
set(BF_PINS_PEM "${CMAKE_CURRENT_BINARY_DIR}/pinned-roots.pem")
add_custom_command(OUTPUT ${BF_PINS_PEM}
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/wolf_config.py pins
          ${REPO_ROOT}/lib/BookFusionSync/BookFusionTrust.cpp ${BF_PINS_PEM}
  DEPENDS ${REPO_ROOT}/lib/BookFusionSync/BookFusionTrust.cpp ${CMAKE_CURRENT_SOURCE_DIR}/wolf_config.py)
add_custom_target(bf_pinned_roots ALL DEPENDS ${BF_PINS_PEM})

# The memory budget the firmware's heap check uses (lib/BookFusionSync/BookFusionTrust.h).
file(STRINGS "${REPO_ROOT}/lib/BookFusionSync/BookFusionTrust.h" BF_VERIFY_HEAP_LINE REGEX "kPinnedVerifyHeapBytes = [0-9]+")
string(REGEX MATCH "kPinnedVerifyHeapBytes = ([0-9]+)" BF_VERIFY_HEAP_MATCH "${BF_VERIFY_HEAP_LINE}")
if(NOT CMAKE_MATCH_1)
  message(FATAL_ERROR "kPinnedVerifyHeapBytes not found in BookFusionTrust.h")
endif()
set(BF_VERIFY_HEAP_BYTES ${CMAKE_MATCH_1})

# Every source file of the library, as the Arduino build compiles it.
file(GLOB BF_WOLF_SOURCES "${BF_WOLFSSL_DIR}/src/*.c" "${BF_WOLFSSL_DIR}/wolfcrypt/src/*.c")
add_library(bf_device_wolfssl STATIC ${BF_WOLF_SOURCES})
target_include_directories(bf_device_wolfssl SYSTEM PUBLIC "${BF_WOLFSSL_DIR}")
target_compile_definitions(bf_device_wolfssl PUBLIC ${BF_WOLF_DEFINES}
  # What wolfssl/wolfcrypt/settings.h adds for ARDUINO + ESP32 (the host build defines neither; lwIP left out).
  SIZEOF_LONG_LONG=8 NO_WRITEV NO_WOLFSSL_DIR WOLFSSL_NO_CURRDIR
  TFM_TIMING_RESISTANT ECC_TIMING_RESISTANT WC_RSA_BLINDING WC_NO_CACHE_RESISTANT
  # The device has its own I/O callbacks (SecureClient.cpp); the host build needs none.
  WOLFSSL_USER_IO)
target_compile_options(bf_device_wolfssl PRIVATE -w)

# The X4 Pro is a 32-bit target: build 32-bit when the host toolchain can, so the big-number sizes match.
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-m32")
check_c_source_compiles("#include <stdlib.h>\nint main(void){return sizeof(void*)==4 ? 0 : (int)(size_t)malloc(1);}" BF_HOST_HAS_M32)
unset(CMAKE_REQUIRED_FLAGS)
if(BF_HOST_HAS_M32)
  target_compile_options(bf_device_wolfssl PUBLIC -m32)
  target_link_options(bf_device_wolfssl PUBLIC -m32)
else()
  message(WARNING "no 32-bit host toolchain: the memory figures are those of a 64-bit build")
endif()

add_executable(WolfPinnedChainTest WolfPinnedChainTest.c)
target_compile_options(WolfPinnedChainTest PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_compile_definitions(WolfPinnedChainTest PRIVATE BF_VERIFY_HEAP_BYTES=${BF_VERIFY_HEAP_BYTES})
target_link_libraries(WolfPinnedChainTest PRIVATE bf_device_wolfssl m)
add_dependencies(WolfPinnedChainTest bf_pinned_roots)

enable_testing()
add_test(NAME BookFusionDeviceTlsPinnedChain
  COMMAND WolfPinnedChainTest ${BF_PINS_PEM} ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
