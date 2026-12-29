/* Checks that the vendored BLAKE3 is built correctly for this CPU. */
#include "blake3.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

#include "blake3_vectors.h"

static void check_hash(const uint8_t *data, size_t len, size_t step, const char *hex)
{
    uint8_t digest[BLAKE3_OUT_LEN];
    char text[2 * BLAKE3_OUT_LEN + 1];
    blake3_hasher h;
    blake3_hasher_init(&h);
    for (size_t at = 0; at < len; at += step)
        blake3_hasher_update(&h, data + at, len - at < step ? len - at : step);
    blake3_hasher_finalize(&h, digest, sizeof digest);
    for (int i = 0; i < BLAKE3_OUT_LEN; i++) snprintf(text + 2 * i, 3, "%02x", digest[i]);
    CHECK(strcmp(text, hex) == 0);
}

int main(void)
{
    static uint8_t data[200000];
    const size_t count = sizeof vectors / sizeof *vectors;
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i % 251);
    for (size_t i = 0; i < count; i++) {
        CHECK(vectors[i].len <= sizeof data);
        if (vectors[i].len > sizeof data) continue;
        check_hash(data, vectors[i].len, sizeof data, vectors[i].hex); /* whole */
        check_hash(data, vectors[i].len, 1009, vectors[i].hex);        /* in odd pieces */
    }
    printf("%zu vectors checked\n", count);
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
