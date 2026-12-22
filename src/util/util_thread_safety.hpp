#pragma once

#if defined(__clang__) && !defined(SWIG)
#define DXMT9_UTIL_GUARDED_BY(mutex) __attribute__((guarded_by(mutex)))
#define DXMT9_UTIL_REQUIRES(...) __attribute__((requires_capability(__VA_ARGS__)))
#else
#define DXMT9_UTIL_GUARDED_BY(mutex)
#define DXMT9_UTIL_REQUIRES(...)
#endif
