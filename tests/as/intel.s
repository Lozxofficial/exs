# Intel syntax (.intel_syntax noprefix), the same instructions as GNU as reads them.
    .intel_syntax noprefix
    .text
    .globl h
h:
    mov rax, rbx
    mov eax, 1
    mov rax, -1
    mov qword ptr [rbp - 8], rdi
    mov eax, dword ptr [rsp + 4]
    mov rcx, [rax + rbx*8 + 16]
    mov rcx, [8*rbx + rax]
    mov byte ptr [rdi], 0
    mov word ptr [rax], 5
    mov rax, qword ptr fs:[0x28]
    mov rax, fs:0
    lea rsi, [rip + msg]
    lea rax, [rax + rax*2]
    mov rax, offset msg
    movzx eax, byte ptr [rdi]
    movzx ecx, ax
    movsx rax, word ptr [rsi]
    movsxd rax, dword ptr [rdi]
    movsxd rcx, eax
    add rsp, 8
    sub rsp, 0x100
    cmp byte ptr [rdi], 0x41
    xor eax, eax
    imul rax, rbx, 10
    shl rax, 4
    sar ecx, cl
    test al, al
    inc dword ptr [rax]
    push rbp
    pop r12
    call rax
    call qword ptr [rax + 8]
    jmp rcx
    call h
    jmp 1f
1:  jne h
    cqo
    cdqe
    movsd xmm0, qword ptr [rax]
    movsd qword ptr [rsp], xmm1
    addsd xmm0, xmm1
    cvtsi2sd xmm0, rax
    cvtsi2sd xmm1, dword ptr [rax]
    cvttsd2si eax, xmm0
    movq xmm0, rax
    movd eax, xmm1
    movaps xmmword ptr [rsp], xmm0
    rep movsb
    rep stosq
    syscall
    ret
    .att_syntax prefix
    movq %rax, %rbx
    .section .rodata
msg: .ascii "hi"
