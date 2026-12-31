#ifndef __EXS_CC_STDDEF_H
#define __EXS_CC_STDDEF_H
#define NULL ((void *)0)
typedef unsigned long size_t;
typedef long ptrdiff_t;
#ifndef __cplusplus
typedef int wchar_t;
#endif
typedef long max_align_t;
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif
