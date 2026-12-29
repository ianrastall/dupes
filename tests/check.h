#ifndef DUPE_CHECK_H
#define DUPE_CHECK_H

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                       \
        }                                                                       \
    } while (0)

#endif
