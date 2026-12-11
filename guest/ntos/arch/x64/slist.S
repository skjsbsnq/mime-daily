    .text
    .globl ExpInterlockedPopEntrySList
    .globl KiSListReadNext
    .globl KiSListRetry
    .p2align 4
    .seh_proc ExpInterlockedPopEntrySList
ExpInterlockedPopEntrySList:
    pushq %rbx
    .seh_pushreg %rbx
    .seh_endprologue
    movq %rcx, %r9
KiSListRetry:
    movq (%r9), %rax
    movq 8(%r9), %rdx
.Lpop:
    movq %rdx, %r8
    andq $-16, %r8
    jz .Ldone
    movq %rax, %rbx
    decw %bx
    addq $0x10000, %rbx
KiSListReadNext:
    movq (%r8), %rcx
    lock cmpxchg16b (%r9)
    jne .Lpop
.Ldone:
    movq %r8, %rax
    popq %rbx
    ret
    .seh_endproc
