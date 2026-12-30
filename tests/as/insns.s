# Instruction encodings, checked byte for byte against GNU as by tools/test_as.py.
    .text
    .globl f
f:
    # moves
    mov %rax, %rbx
    mov %eax, %r9d
    mov %r12w, %ax
    mov %sil, %al
    mov %ah, %bl
    movb %dil, (%rax)
    mov (%rsp), %rax
    mov 8(%rbp), %rcx
    mov -8(%rbp), %ecx
    mov 0x12345(%r12), %r13
    mov (%r13), %rax
    mov (%rax,%rbx,4), %edx
    mov 16(%rax,%r11,8), %r15
    mov (,%rcx,8), %rax
    mov 0x10(,%rcx,2), %eax
    mov %rax, 0x1000
    mov $1, %eax
    mov $-1, %rax
    mov $0x7fffffff, %rax
    mov $0xffffffff, %rax
    mov $0x123456789, %rax
    movabs $0x123456789abcdef0, %r10
    movq $5, (%rax)
    movl $5, 8(%rsp)
    movw $5, (%rax)
    movb $5, (%rax)
    mov $5, %al
    mov $5, %r8w
    mov %fs:0x28, %rax
    mov %gs:(%rax), %ecx
    lea 8(%rsp), %rax
    lea (%rax,%rbx), %rcx
    lea 1(%rax,%rax,2), %eax
    movzbl %al, %eax
    movzbl (%rdi), %ecx
    movzwl %ax, %eax
    movzbq %r8b, %r9
    movzwq (%rax), %rax
    movsbl %al, %eax
    movsbq (%rax), %rax
    movswl %cx, %edx
    movswq %ax, %rax
    movslq %eax, %rax
    movslq 4(%rdi), %r8
    movsbw %al, %ax
    movzbw %al, %ax
    cltq
    cqto
    cltd
    cwtl
    # arithmetic
    add %rax, %rbx
    add $1, %rax
    add $0x80, %rax
    add $0x1000, %eax
    add $0x1000, %ebx
    add $-128, %ecx
    add $1, %al
    add $1, %bl
    add (%rax), %rcx
    add %rcx, (%rax)
    addl $1, (%rax)
    addq $1000, 8(%rax)
    adc %rax, %rbx
    sbb $1, %ecx
    sub %r8, %r9
    sub $8, %rsp
    and $0xff, %eax
    and $-16, %rsp
    and $0xffffffff, %eax
    or %al, %bl
    or $0x10, %r10b
    xor %eax, %eax
    xor %r15, %r15
    cmp %rsi, %rdi
    cmp $0, %eax
    cmpb $0, (%rdi)
    cmpq $-1, 8(%rsp)
    cmp $1000, %ax
    test %eax, %eax
    test %rax, %rbx
    test $1, %al
    test $1, %eax
    test $1, %ecx
    testb $0x80, (%rax)
    test %cl, (%rax)
    inc %eax
    inc %r12
    incl (%rax)
    dec %al
    neg %rax
    not %ecx
    mul %rcx
    imul %rcx
    imul %rax, %rbx
    imul (%rax), %ecx
    imul $10, %rax, %rbx
    imul $1000, %rax, %rbx
    imul $3, %eax
    div %rcx
    idiv %ecx
    idivq 8(%rsp)
    shl %eax
    shl $1, %eax
    shl $4, %rax
    shl %cl, %rax
    shr $3, %ecx
    sar %cl, %edx
    sar $63, %rax
    rol $1, %al
    ror $8, %ax
    shlq $2, (%rax)
    shld $4, %rax, %rbx
    shrd %cl, %eax, %ebx
    # stack and calls
    push %rbp
    push %r12
    pop %rbx
    pop %r15
    push $1
    push $1000
    pushq (%rax)
    popq 8(%rsp)
    push %fs
    pop %gs
    call *%rax
    call *%r11
    call *8(%rax)
    call *(%rip)
    jmp *%rax
    jmp *(%rax,%rcx,8)
    ret
    ret $8
    leave
    # conditional
    sete %al
    setne %r9b
    setl (%rax)
    setg %sil
    seta %al
    setbe %al
    cmove %rcx, %rax
    cmovne %ecx, %eax
    cmovl (%rax), %rbx
    cmovgq %rcx, %rax
    cmovlel %ecx, %eax
    # bits
    bt %rax, %rbx
    bt $3, %eax
    btsq $63, (%rax)
    btr %ecx, %edx
    btc $1, %ax
    bsf %rax, %rcx
    bsr (%rax), %ecx
    popcnt %rax, %rbx
    lzcnt %eax, %ecx
    tzcnt %rdx, %rdx
    bswap %eax
    bswap %r10
    xchg %rax, %rbx
    xchg %rbx, %rax
    xchg %eax, %eax
    xchg %rcx, %rdx
    xchg %ax, %cx
    xchg %al, %bl
    xchg %rax, (%rdi)
    lock cmpxchg %rcx, (%rdi)
    lock xadd %eax, (%rsi)
    cmpxchg %bl, (%rdi)
    lock incq (%rax)
    lock
    addl $1, (%rax)
    # strings
    rep movsb
    rep stosb
    rep stosq
    movsq
    rep; movsl
    stosw
    lodsb
    repne scasb
    cmpsb
    # misc
    nop
    nopl (%rax)
    nopw 0(%rax,%rax,1)
    nopl 0x0(%rax)
    hlt
    syscall
    int $0x80
    int3
    ud2
    cpuid
    rdtsc
    pause
    mfence
    lfence
    sfence
    cld
    std
    endbr64
    pushfq
    popfq
    # SSE
    movss (%rax), %xmm0
    movss %xmm1, (%rax)
    movss %xmm1, %xmm2
    movsd 8(%rsp), %xmm8
    movsd %xmm15, -8(%rbp)
    movaps %xmm1, %xmm0
    movaps %xmm0, (%rsp)
    movups (%rdi), %xmm3
    movdqa %xmm0, %xmm9
    movdqu (%rax), %xmm1
    movdqu %xmm1, (%rax)
    movapd %xmm2, %xmm3
    movd %eax, %xmm0
    movd %xmm0, %eax
    movd (%rax), %xmm1
    movd %xmm1, (%rax)
    movq %rax, %xmm0
    movq %xmm0, %rax
    movq %xmm1, %xmm2
    movq (%rax), %xmm1
    movq %xmm1, (%rax)
    movq %r12, %xmm13
    addss %xmm1, %xmm0
    addsd (%rax), %xmm1
    subsd %xmm2, %xmm3
    mulsd %xmm9, %xmm10
    divss 4(%rsp), %xmm0
    sqrtsd %xmm0, %xmm0
    minsd %xmm1, %xmm0
    maxss %xmm1, %xmm0
    addps %xmm1, %xmm0
    mulpd %xmm1, %xmm0
    xorps %xmm0, %xmm0
    xorpd %xmm1, %xmm1
    andps %xmm2, %xmm1
    andnpd %xmm2, %xmm1
    orps %xmm1, %xmm2
    pxor %xmm0, %xmm0
    pand %xmm1, %xmm2
    por %xmm8, %xmm9
    paddd %xmm1, %xmm0
    psubq %xmm1, %xmm0
    pcmpeqb %xmm1, %xmm0
    pmovmskb %xmm0, %eax
    movmskpd %xmm0, %ecx
    ucomiss %xmm1, %xmm0
    ucomisd (%rax), %xmm0
    comisd %xmm1, %xmm0
    cvtsi2sd %eax, %xmm0
    cvtsi2sd %rax, %xmm0
    cvtsi2sdl (%rax), %xmm0
    cvtsi2sdq (%rax), %xmm0
    cvtsi2ss %ecx, %xmm1
    cvtsi2ssq %rcx, %xmm1
    cvttsd2si %xmm0, %eax
    cvttsd2si %xmm0, %rax
    cvttss2si %xmm1, %ecx
    cvtsd2si %xmm0, %rax
    cvtss2sd %xmm0, %xmm1
    cvtsd2ss %xmm1, %xmm0
    cvtdq2pd %xmm0, %xmm1
    cvttps2dq %xmm0, %xmm1
    unpcklps %xmm1, %xmm0
    unpcklpd %xmm1, %xmm0
    movhlps %xmm1, %xmm0
    movlhps %xmm1, %xmm0
    shufps $0x1b, %xmm1, %xmm0
    pshufd $0, %xmm1, %xmm0
    cmpss $1, %xmm1, %xmm0
    roundsd $4, %xmm1, %xmm0
    pshufb %xmm1, %xmm0
    pmulld %xmm1, %xmm0
    punpcklqdq %xmm1, %xmm0
