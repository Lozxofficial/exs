# The first Fibonacci numbers, in Intel syntax, for exs.
#
#   as -x fib.s && ./fib
#
# Shows a loop, a function call, and turning a number into decimal text.

    .intel_syntax noprefix
    .globl _start
    .text
_start:
    xor r12d, r12d          # a = 0
    mov r13d, 1             # b = 1
    mov r14d, 20            # how many
next:
    mov rdi, r12
    call print_number
    lea rax, [r12 + r13]    # a, b = b, a + b
    mov r12, r13
    mov r13, rax
    dec r14d
    jnz next

    mov eax, 60             # exit(0)
    xor edi, edi
    syscall

# print_number(rdi): writes rdi in decimal and a newline.
print_number:
    lea rsi, [rip + buf_end]
    mov byte ptr [rsi - 1], 10      # '\n'
    lea rcx, [rsi - 1]
    mov rax, rdi
    mov r8d, 10
1:  xor edx, edx
    div r8                          # rax = rax / 10, rdx = the digit
    add dl, '0'
    dec rcx
    mov byte ptr [rcx], dl
    test rax, rax
    jnz 1b
    mov rdx, rsi                    # write(1, rcx, buf_end - rcx)
    sub rdx, rcx
    mov rsi, rcx
    mov edi, 1
    mov eax, 1
    syscall
    ret

    .bss
buf: .zero 32
buf_end:
