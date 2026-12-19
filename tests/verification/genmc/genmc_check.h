#pragma once

#include <stdio.h>
#include <stdlib.h>

#ifdef __GENMC__
extern void __VERIFIER_error(void);
#define GENMC_CHECK(cond) \
  do {                    \
    if (!(cond)) {        \
      __VERIFIER_error(); \
    }                     \
  } while (0)
#else
#define GENMC_CHECK(cond)                                                              \
  do {                                                                                 \
    if (!(cond)) {                                                                     \
      fprintf(stderr, "GENMC_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      abort();                                                                         \
    }                                                                                  \
  } while (0)
#endif
