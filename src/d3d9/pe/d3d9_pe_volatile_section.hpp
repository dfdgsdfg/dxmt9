#pragma once

// Places verified pure, single-threaded, atomic-free x86/x64 PE code into a
// dedicated executable `.textnv` section so `scripts/tools/stamp_volatile_metadata.py`
// can emit a sound PE `IMAGE_VOLATILE_METADATA` `VolatileInfoRangeTable` without
// ever risking unmarked plain-`mov` `std::atomic` / `__atomic_*` accesses in `.text`.
#if defined(_WIN32) && defined(__clang__) && (defined(__i386__) || defined(__x86_64__))
#define DXMT9_PE_NON_VOLATILE_SECTION_BEGIN _Pragma("clang section text=\".textnv\"")
#define DXMT9_PE_NON_VOLATILE_SECTION_END _Pragma("clang section text=\"\"")
#else
#define DXMT9_PE_NON_VOLATILE_SECTION_BEGIN
#define DXMT9_PE_NON_VOLATILE_SECTION_END
#endif
