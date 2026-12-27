#pragma once

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#define GENMC_CHECK(cond) assert(cond)
