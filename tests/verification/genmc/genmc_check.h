#pragma once

#if defined(__has_include)
#if __has_include(<genmc_internal.h>)
#include <genmc_internal.h>
#define DXMT9_GENMC_HAS_INTERNAL_H 1
#endif
#endif

#ifdef DXMT9_GENMC_HAS_INTERNAL_H
#define GENMC_CHECK(cond)                                \
  do {                                                   \
    if (!(cond)) {                                       \
      __VERIFIER_assert_fail(#cond, __FILE__, __LINE__); \
    }                                                    \
  } while (0)
#else
#include <stdio.h>
#include <stdlib.h>
#define GENMC_CHECK(cond)                                                              \
  do {                                                                                 \
    if (!(cond)) {                                                                     \
      fprintf(stderr, "GENMC_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      abort();                                                                         \
    }                                                                                  \
  } while (0)
#endif
