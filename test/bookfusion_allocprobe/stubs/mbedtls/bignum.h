#pragma once

// mbedtls bignums on the ESP32-S3 RSA/MPI peripheral (MBEDTLS_HARDWARE_MPI) for the probe: the first
// mbedtls_mpi_exp_mod() makes the MPI peripheral lock and its interrupt (CONFIG_MBEDTLS_MPI_USE_INTERRUPT),
// in internal RAM and never freed (ProbeStubs.cpp). Nothing is computed; the limbs are heap blocks as in mbedtls.

#include <cstddef>
#include <cstdint>

typedef int64_t mbedtls_mpi_sint;
typedef uint64_t mbedtls_mpi_uint;

typedef struct {
  int s;
  size_t n;
  mbedtls_mpi_uint* p;
} mbedtls_mpi;

void mbedtls_mpi_init(mbedtls_mpi* X);
void mbedtls_mpi_free(mbedtls_mpi* X);
int mbedtls_mpi_lset(mbedtls_mpi* X, mbedtls_mpi_sint z);
int mbedtls_mpi_exp_mod(mbedtls_mpi* X, const mbedtls_mpi* A, const mbedtls_mpi* E, const mbedtls_mpi* N,
                        mbedtls_mpi* prec_RR);
