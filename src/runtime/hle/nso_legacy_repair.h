/* Restore the original instructions only for the exact damaged 1.07 text.
 * The on-disk game data is never modified. */
#ifndef SNK_NSO_LEGACY_REPAIR_H
#define SNK_NSO_LEGACY_REPAIR_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../../graphics/nvn_device/nvn_sha256.h"

static inline int snk_repair_legacy_text(void *text, size_t size) {
    static const unsigned char damaged[] = {0x73,0x6f,0x72,0x61,0x5f,0x64,0x65,0x70,0x6c,0x6f,0x79,0x00};
    static const unsigned char original[] = {0x43,0x01,0x00,0x54,0x81,0x30,0x00,0xd0,0x21,0x34,0x1c,0x91};
    static const unsigned char expected[] = {
        0x28,0x5c,0x4a,0x49,0x55,0x38,0x1f,0xbc,0x96,0xc1,0x85,0xe6,0x08,0x81,0x10,0xb3,
        0xef,0x0b,0x36,0xc9,0x67,0xe1,0xed,0xb9,0xbb,0xf3,0xda,0x10,0x71,0x8f,0xb8,0xfe
    };
    unsigned char digest[NVN_SHA256_DIGEST_SIZE];
    unsigned char *bytes = (unsigned char *)text;
    if (!bytes || size != 0x5f5840 || memcmp(bytes + 0x1f9c, damaged, sizeof damaged)) return 0;
    nvn_sha256(bytes, size, digest);
    if (memcmp(digest, expected, sizeof expected)) return 0;
    memcpy(bytes + 0x1f9c, original, sizeof original);
    return 1;
}

/* The same old extractor also overwrote six bytes of the v1.07 SDK text.
 * Match the entire mapped segment before restoring those bytes. */
static inline int snk_repair_legacy_sdk_text(void *text, size_t size) {
    static const unsigned char damaged[] = {0x6e,0x6e,0x53,0x64,0x6b,0x00};
    static const unsigned char original[] = {0xfd,0x7b,0x42,0xa9,0xff,0x43};
    static const unsigned char expected[] = {
        0x3e,0xde,0x37,0xa6,0x69,0x98,0x34,0xd1,0xbc,0x10,0x6e,0x4b,0x64,0x7e,0xc4,0x90,
        0x39,0x9c,0xde,0x59,0xf0,0x6c,0xc2,0x97,0x57,0x92,0xc4,0x2f,0xb5,0x06,0x2a,0x01
    };
    unsigned char digest[NVN_SHA256_DIGEST_SIZE];
    unsigned char *bytes = (unsigned char *)text;
    if (!bytes || size != 0x68db70 || memcmp(bytes + 0xcf280, damaged, sizeof damaged)) return 0;
    nvn_sha256(bytes, size, digest);
    if (memcmp(digest, expected, sizeof expected)) return 0;
    memcpy(bytes + 0xcf280, original, sizeof original);
    return 1;
}
#endif
