/* Prints the QR module matrix the firmware draws for a payload (src/util/QrUtils.cpp: version
 * 4/10/20/30/40 by length, ECC_LOW), using the same QRCode library the build links
 * (.pio/libdeps/<env>/QRCode). The scenario compares it with the modules sampled from the
 * sign-in screenshot, which proves the QR encodes verification_uri_complete.
 *
 *   cc -I<QRCode/src> qr_modules.c <QRCode/src>/qrcode.c -o qr_modules && ./qr_modules TEXT
 * Output: the size on the first line, then one line of 0/1 per module row.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qrcode.h"

int main(int argc, char** argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s TEXT\n", argv[0]);
    return 2;
  }
  const size_t len = strlen(argv[1]);
  int version = 4;
  if (len > 114) version = 10;
  if (len > 395) version = 20;
  if (len > 1066) version = 30;
  if (len > 2110) version = 40;
  uint8_t* buffer = malloc(qrcode_getBufferSize(version));
  if (!buffer) return 1;
  QRCode qr;
  if (qrcode_initText(&qr, buffer, version, ECC_LOW, argv[1]) != 0) {
    fprintf(stderr, "payload too large\n");
    return 1;
  }
  printf("%d\n", qr.size);
  for (uint8_t y = 0; y < qr.size; y++) {
    for (uint8_t x = 0; x < qr.size; x++) putchar(qrcode_getModule(&qr, x, y) ? '1' : '0');
    putchar('\n');
  }
  free(buffer);
  return 0;
}
