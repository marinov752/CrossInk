/* CrossInk fork: the device's TLS library against BookFusion's certificate chain (see CMakeLists.txt).
 *
 * wolfSSL here is the X4 Pro's library source and configuration, built for the host. The checks are the
 * ones freeink::SecureClient::connectWithMethod() relies on for a pinned connection:
 *   - wolfSSL_CTX_load_verify_buffer() takes the pinned roots (SecureClient does not look at its result);
 *   - the certificates the server sends verify down to the leaf with both roots, and with each root alone;
 *   - a certificate without a path to a pinned root is refused, and so is one outside its dates;
 *   - the leaf names www.bookfusion.com and bookfusion.com, and no other host;
 *   - the memory the roots and the chain checks take stays inside trust::kPinnedVerifyHeapBytes, the
 *     figure the firmware adds to its heap check before a pinned handshake.
 *
 * Not covered (needs the device): the handshake itself, the radio, the device's heap and its fragmentation.
 *
 * Usage: WolfPinnedChainTest <pinned-roots.pem> <fixtures dir>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/ssl.h>
#include <wolfssl/internal.h>
#include <wolfssl/wolfcrypt/asn.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/error-crypt.h>

#ifdef NO_ASN_TIME
#error "the device build must check certificate dates"
#endif

/* The day the fixtures were read (2026-12-20T12:00:00Z): the leaf in fixtures/ expires in April 2027, and
   the test must not start failing then. */
#define FIXTURE_DAY 1797768000L
static time_t clockNow = FIXTURE_DAY;
static time_t testClock(time_t* out) {
  if (out) *out = clockNow;
  return clockNow;
}

/* ---- allocation accounting --------------------------------------------------------------------- */
static size_t heapNow, heapPeak, heapLargest;
static size_t contextBytes; /* what the TLS context holds before any root is loaded (an unverified one too) */
#define HEADER 16
static void* countedMalloc(size_t size) {
  unsigned char* block = malloc(size + HEADER);
  if (!block) return NULL;
  memcpy(block, &size, sizeof(size));
  heapNow += size;
  if (heapNow > heapPeak) heapPeak = heapNow;
  if (size > heapLargest) heapLargest = size;
  return block + HEADER;
}
static void countedFree(void* pointer) {
  if (!pointer) return;
  unsigned char* block = (unsigned char*)pointer - HEADER;
  size_t size;
  memcpy(&size, block, sizeof(size));
  heapNow -= size;
  free(block);
}
static void* countedRealloc(void* pointer, size_t size) {
  if (!pointer) return countedMalloc(size);
  size_t old;
  memcpy(&old, (unsigned char*)pointer - HEADER, sizeof(old));
  void* fresh = countedMalloc(size);
  if (!fresh) return NULL;
  memcpy(fresh, pointer, old < size ? old : size);
  countedFree(pointer);
  return fresh;
}

/* ---- helpers ----------------------------------------------------------------------------------- */
static int failures;
static void check(int ok, const char* what) {
  printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}
static void checkCode(int got, int want, const char* what) {
  char line[256];
  snprintf(line, sizeof(line), "%s: %d%s", what, got, got == want ? "" : " (unexpected)");
  check(got == want, line);
}

typedef struct {
  char* text;
  long size;
} Pem;

static Pem readFile(const char* folder, const char* name) {
  char path[1024];
  if (name) snprintf(path, sizeof(path), "%s/%s", folder, name);
  else snprintf(path, sizeof(path), "%s", folder);
  FILE* file = fopen(path, "rb");
  if (!file) {
    perror(path);
    exit(2);
  }
  Pem pem;
  fseek(file, 0, SEEK_END);
  pem.size = ftell(file);
  fseek(file, 0, SEEK_SET);
  pem.text = malloc((size_t)pem.size + 1);
  if (!pem.text || fread(pem.text, 1, (size_t)pem.size, file) != (size_t)pem.size) exit(2);
  pem.text[pem.size] = 0;
  fclose(file);
  return pem;
}

typedef struct {
  int load, cross, intermediate, leaf;
} ChainResult;

static Pem leafPem, intermediatePem, crossPem;

/* What a handshake does with the certificates the server sent, in wolfSSL's order: from the top of the
   sent chain down, each certificate that verifies becomes a signer for the next one (one whose issuer is
   unknown is left out), and the leaf must verify. `withChain` 0 checks the leaf against the roots alone. */
static ChainResult handshakeChecks(const char* roots, int withChain) {
  ChainResult result = {0, 0, 0, 0};
  WOLFSSL_CTX* ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
  if (!ctx) {
    printf("FAIL  wolfSSL_CTX_new\n");
    exit(1);
  }
  contextBytes = heapNow;
  /* Exactly the call in SecureClient.cpp. */
  result.load = wolfSSL_CTX_load_verify_buffer(ctx, (const unsigned char*)roots, (long)strlen(roots), WOLFSSL_FILETYPE_PEM);
  WOLFSSL_CERT_MANAGER* manager = wolfSSL_CTX_GetCertManager(ctx);
  if (withChain) {
    const Pem* above[2] = {&crossPem, &intermediatePem};
    int* out[2] = {&result.cross, &result.intermediate};
    for (int i = 0; i < 2; i++) {
      *out[i] = wolfSSL_CertManagerVerifyBuffer(manager, (const unsigned char*)above[i]->text, above[i]->size,
                                                WOLFSSL_FILETYPE_PEM);
      if (*out[i] == WOLFSSL_SUCCESS)
        wolfSSL_CertManagerLoadCABuffer(manager, (const unsigned char*)above[i]->text, above[i]->size,
                                        WOLFSSL_FILETYPE_PEM);
    }
  }
  result.leaf = wolfSSL_CertManagerVerifyBuffer(manager, (const unsigned char*)leafPem.text, leafPem.size,
                                                WOLFSSL_FILETYPE_PEM);
  wolfSSL_CTX_free(ctx);
  return result;
}

static int leafNames(const char* host) {
  DerBuffer* der = NULL;
  if (PemToDer((const unsigned char*)leafPem.text, leafPem.size, CERT_TYPE, &der, NULL, NULL, NULL) != 0 || !der) return -1;
  DecodedCert cert;
  InitDecodedCert(&cert, der->buffer, der->length, NULL);
  int result = ParseCert(&cert, CERT_TYPE, NO_VERIFY, NULL);
  /* The check wolfSSL_check_domain_name() arms for the handshake. */
  if (result == 0) result = CheckHostName(&cert, host, strlen(host));
  FreeDecodedCert(&cert);
  FreeDer(&der);
  return result;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <pinned-roots.pem> <fixtures dir>\n", argv[0]);
    return 2;
  }
  const Pem pins = readFile(argv[1], NULL);
  leafPem = readFile(argv[2], "leaf.pem");
  intermediatePem = readFile(argv[2], "intermediate.pem");
  crossPem = readFile(argv[2], "cross-root.pem");

  /* The two pinned roots, each on its own: [0] Sectigo root R46, [1] USERTrust RSA. */
  static const char BEGIN[] = "-----BEGIN CERTIFICATE-----";
  char* second = strstr(pins.text + sizeof(BEGIN), BEGIN);
  check(second != NULL && strstr(second + sizeof(BEGIN), BEGIN) == NULL, "two pinned roots");
  if (!second) return 1;
  char* first = malloc((size_t)(second - pins.text) + 1);
  memcpy(first, pins.text, (size_t)(second - pins.text));
  first[second - pins.text] = 0;

  printf("device wolfSSL %s, big numbers: %s, FP_MAX_BITS %d, %u-bit build\n", LIBWOLFSSL_VERSION_STRING,
#ifdef USE_FAST_MATH
         "fast math", FP_MAX_BITS,
#else
         "not fast math", 0,
#endif
         (unsigned)(sizeof(void*) * 8));

  wolfSSL_SetAllocators(countedMalloc, countedFree, countedRealloc);
  wolfSSL_Init();
  wc_SetTimeCb(testClock);

  /* Both pinned roots, as the firmware loads them; memory measured over this run. */
  check(heapNow == 0, "nothing allocated before the first context");
  heapPeak = 0;
  heapLargest = 0;
  ChainResult both = handshakeChecks(pins.text, 1);
  const size_t verifyPeak = heapPeak - contextBytes;
  const size_t verifyLargest = heapLargest;
  checkCode(both.load, WOLFSSL_SUCCESS, "both roots: wolfSSL_CTX_load_verify_buffer");
  checkCode(both.cross, WOLFSSL_SUCCESS, "both roots: sent root R46 (cross-signed by USERTrust)");
  checkCode(both.intermediate, WOLFSSL_SUCCESS, "both roots: intermediate");
  checkCode(both.leaf, WOLFSSL_SUCCESS, "both roots: leaf");

  ChainResult r46 = handshakeChecks(first, 1);
  checkCode(r46.load, WOLFSSL_SUCCESS, "root R46 alone: load");
  checkCode(r46.cross, ASN_NO_SIGNER_E, "root R46 alone: the cross-signed copy has no signer (left out)");
  checkCode(r46.intermediate, WOLFSSL_SUCCESS, "root R46 alone: intermediate");
  checkCode(r46.leaf, WOLFSSL_SUCCESS, "root R46 alone: leaf");

  ChainResult usertrust = handshakeChecks(second, 1);
  checkCode(usertrust.load, WOLFSSL_SUCCESS, "USERTrust alone: load");
  checkCode(usertrust.cross, WOLFSSL_SUCCESS, "USERTrust alone: sent root R46");
  checkCode(usertrust.intermediate, WOLFSSL_SUCCESS, "USERTrust alone: intermediate");
  checkCode(usertrust.leaf, WOLFSSL_SUCCESS, "USERTrust alone: leaf");

  /* Verification is really on: no path to a pinned root, no connection. */
  ChainResult noPath = handshakeChecks(pins.text, 0);
  checkCode(noPath.leaf, ASN_NO_SIGNER_E, "leaf without its chain is refused");

  /* The dates are checked against the clock (why the firmware wants a set clock first). */
  clockNow = 1788220800L; /* 2026-09-01, before the leaf's first day */
  checkCode(handshakeChecks(pins.text, 1).leaf, ASN_BEFORE_DATE_E, "clock before the leaf's first day: refused");
  clockNow = 1811808000L; /* 2027-06-01, after the leaf's last day */
  checkCode(handshakeChecks(pins.text, 1).leaf, ASN_AFTER_DATE_E, "clock after the leaf's last day: refused");
  clockNow = FIXTURE_DAY;

  check(leafNames("www.bookfusion.com") == 0, "leaf names www.bookfusion.com");
  check(leafNames("bookfusion.com") == 0, "leaf names bookfusion.com");
  check(leafNames("www.bookfusion.com.example.org") != 0, "leaf does not name another host");
  check(leafNames("api.bookfusion.com") != 0, "leaf does not name another bookfusion.com host");

  printf("memory for the pinned roots and the chain checks: peak %u bytes, largest single block %u bytes "
         "(budget %u)\n",
         (unsigned)verifyPeak, (unsigned)verifyLargest, (unsigned)BF_VERIFY_HEAP_BYTES);
  check(verifyPeak <= (size_t)BF_VERIFY_HEAP_BYTES, "memory inside trust::kPinnedVerifyHeapBytes");
  /* A budget far above the need would refuse syncs for nothing. */
  check(verifyPeak * 2 >= (size_t)BF_VERIFY_HEAP_BYTES, "trust::kPinnedVerifyHeapBytes is not more than twice the need");

  wolfSSL_Cleanup();
  check(heapNow == 0, "no memory left allocated");
  printf("%s (%d failed)\n", failures ? "FAILED" : "PASSED", failures);
  return failures ? 1 : 0;
}
