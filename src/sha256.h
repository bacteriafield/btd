// SHA-256, for the checksums dnf5 names and stamps its cache with. A small
// implementation instead of a crypto library: loading one would take longer
// than most of what btd does.
#pragma once

#include "util.h"

#define SHA256_SIZE 32

struct sha256 {
    uint32_t state[8];
    uint64_t len;
    uint8_t block[64];
};

void sha256_init(struct sha256 *h);
void sha256_add(struct sha256 *h, const void *data, size_t len);
void sha256_final(struct sha256 *h, uint8_t out[SHA256_SIZE]);
