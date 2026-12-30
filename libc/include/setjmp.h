#pragma once
#if defined(__aarch64__)
// x19-x30, sp, d8-d15
typedef long jmp_buf[22];
#else
// rbx, rbp, r12-r15, rsp, return address
typedef long jmp_buf[8];
#endif
int setjmp(jmp_buf env) __attribute__((returns_twice));
_Noreturn void longjmp(jmp_buf env, int val);
