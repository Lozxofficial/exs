# Jumps: short and long forms, local labels, forward and back.
    .text
    .globl g
g:
    jmp 1f
    nop
1:  jne 1b
    je far
    jl near
    call g
    call ext
    jmp ext
    jz ext
    call local
    .fill 50, 1, 0x90
near:
    jg g
    jmp near
    .fill 200, 1, 0x90
far:
    jmp g
2:
    loop_body: dec %ecx
    jnz 2b
    ret
local:
    ret
    .globl after
after:
    jmp after
