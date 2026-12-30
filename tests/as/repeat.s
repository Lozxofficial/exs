# .rept, .irp and .irpc
.text
f:
.rept 3
 add $1, %rax
.endr
 .REPT 2 # comment
  .rept 2
   nop
  .endr
  inc %rbx
 .endr
.irp r, rax, rbx,rcx
 push %\r
.endr
.irp n 1 2 3
 .byte \n, \n\()0
.endr
.irpc c, 0123
 .long \c*2
.endr
.rept 0
 bad insn
.endr
