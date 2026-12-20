#pragma once

// mbedtls SHA-1 on the ESP32-S3 SHA peripheral (MBEDTLS_HARDWARE_SHA) for the probe: the first block makes
// the SHA/AES peripheral lock (ProbeStubs.cpp). The digest is not computed.

#include <cstddef>

int mbedtls_sha1(const unsigned char* input, size_t ilen, unsigned char output[20]);
