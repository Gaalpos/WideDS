// Force-included when building with Visual Studio: maps the GCC built-ins
// that melonDS uses onto MSVC equivalents.
#pragma once
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define __attribute(x)
#define __attribute__(x)
#define __builtin_unreachable() __assume(0)
#define __builtin_popcount(x) ((int)__popcnt((unsigned int)(x)))
static __forceinline int __builtin_ctz(unsigned int x) { unsigned long i; _BitScanForward(&i, x); return (int)i; }
static __forceinline int __builtin_ctzll(unsigned long long x) { unsigned long i; _BitScanForward64(&i, x); return (int)i; }
static __forceinline int __builtin_clzll(unsigned long long x) { unsigned long i; _BitScanReverse64(&i, x); return 63 - (int)i; }
#endif
