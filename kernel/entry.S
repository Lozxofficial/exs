// Kernel entry. The loader calls _start with %rdi = struct boot_info *,
// interrupts off, and its own (firmware-owned) stack, so switch stacks first.

.section .text
.global _start
_start:
    lea boot_stack_top(%rip), %rsp
    xor %ebp, %ebp
    call kmain
1:  cli
    hlt
    jmp 1b

.section .bss
.align 16
boot_stack:
    .skip 65536
boot_stack_top:
