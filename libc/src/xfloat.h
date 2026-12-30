// The widest floating point type libc computes in: the x87's 80-bit long
// double on PCs; double on ARM, where long double is 128-bit and done in
// software (aarch64/softfp.c has the two conversions libc needs).
#pragma once
#if defined(__aarch64__)
typedef double xfloat;
#define XF(c) c
#define XF_INF __builtin_inf()
#define XF_NAN __builtin_nan("")
#else
typedef long double xfloat;
#define XF(c) c##L
#define XF_INF __builtin_infl()
#define XF_NAN __builtin_nanl("")
#endif
// strtold in that type (stdlib.c)
xfloat __strtox(const char *s, char **end);
