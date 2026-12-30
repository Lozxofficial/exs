// long double on ARM is IEEE binary128, which the CPU does not do: the
// compiler calls these helpers (normally from compiler-rt) for it. libc only
// converts between it and double (printf's %Lf, scanf's %Lf, strtold), so
// only those two are here; programs that compute in long double would need
// the rest of compiler-rt's soft float.
#include <stdint.h>

typedef __uint128_t u128;

static inline uint64_t dbits(double x) {
    union {
        double d;
        uint64_t u;
    } v = {x};
    return v.u;
}
static inline double dfrom(uint64_t u) {
    union {
        uint64_t u;
        double d;
    } v = {u};
    return v.d;
}
static inline u128 qbits(long double x) {
    union {
        long double q;
        u128 u;
    } v = {x};
    return v.u;
}
static inline long double qfrom(u128 u) {
    union {
        u128 u;
        long double q;
    } v = {u};
    return v.q;
}

long double __extenddftf2(double x) {
    uint64_t b = dbits(x);
    u128 sign = (u128)(b >> 63) << 127;
    int e = b >> 52 & 0x7FF;
    uint64_t m = b & ((1ULL << 52) - 1);
    if (e == 0x7FF) return qfrom(sign | (u128)0x7FFF << 112 | (u128)m << 60); // inf, nan
    if (e == 0) {
        if (!m) return qfrom(sign); // zero
        // subnormal double: normal in binary128
        int shift = __builtin_clzll(m) - 11; // bring the top bit to bit 52
        m <<= shift;
        e = 1 - shift;
        m &= (1ULL << 52) - 1;
    }
    return qfrom(sign | (u128)(e - 1023 + 16383) << 112 | (u128)m << 60);
}

// Rounds to nearest, ties to even.
double __trunctfdf2(long double x) {
    u128 b = qbits(x);
    uint64_t sign = (uint64_t)(b >> 127) << 63;
    int e = (int)(b >> 112 & 0x7FFF);
    u128 m = b & (((u128)1 << 112) - 1);
    if (e == 0x7FFF) return dfrom(sign | 0x7FFULL << 52 | (m ? (1ULL << 51) | (uint64_t)(m >> 60) : 0));
    int de = e - 16383 + 1023;
    if (de >= 0x7FF) return dfrom(sign | 0x7FFULL << 52); // overflow: infinity
    m |= (u128)1 << 112; // the implicit bit
    int shift = 60;      // 112 - 52
    if (de <= 0) {       // subnormal (or zero) double
        shift += 1 - de;
        de = 0;
        if (shift > 113) return dfrom(sign);
    }
    uint64_t r = (uint64_t)(m >> shift);
    u128 rest = m & (((u128)1 << shift) - 1), half = (u128)1 << (shift - 1);
    if (rest > half || (rest == half && (r & 1))) r++;
    if (de == 0) return dfrom(sign | r); // (a carry into bit 52 makes it the smallest normal, as it should)
    // (r has the implicit bit at 52; a carry from rounding bumps the exponent, up to infinity)
    return dfrom(sign | (((uint64_t)de << 52) + (r - (1ULL << 52))));
}
