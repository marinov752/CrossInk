#pragma once

// mbedtls AES on the ESP32-S3 AES peripheral (MBEDTLS_HARDWARE_AES, esp_aes) for the probe: the first
// mbedtls_aes_init() allocates the AES interrupt (CONFIG_MBEDTLS_AES_USE_INTERRUPT), the first block the
// SHA/AES peripheral lock and the GDMA channel pair AES and SHA share (CONFIG_GDMA_OBJ_DRAM_SAFE), all in
// internal RAM and never freed (ProbeStubs.cpp).

typedef struct {
  unsigned char key[32];
  unsigned char keyBytes;
} mbedtls_aes_context;

#define MBEDTLS_AES_ENCRYPT 1
#define MBEDTLS_AES_DECRYPT 0

void mbedtls_aes_init(mbedtls_aes_context* ctx);
void mbedtls_aes_free(mbedtls_aes_context* ctx);
int mbedtls_aes_setkey_enc(mbedtls_aes_context* ctx, const unsigned char* key, unsigned int keybits);
int mbedtls_aes_crypt_ecb(mbedtls_aes_context* ctx, int mode, const unsigned char input[16], unsigned char output[16]);
