; VOID scm_smc(ULONG64 regs[8]): call into the secure world. x0..x7 from regs and back into it. The secure world keeps x18 to x30 (SMCCC),
; x8 to x17 are free for it, as for any called function.
    AREA |.text|, CODE, READONLY, ARM64
    EXPORT scm_smc
scm_smc PROC
    stp x19, x30, [sp, #-16]!
    mov x19, x0
    ldp x6, x7, [x19, #48]
    ldp x4, x5, [x19, #32]
    ldp x2, x3, [x19, #16]
    ldp x0, x1, [x19]
    smc #0
    stp x0, x1, [x19]
    stp x2, x3, [x19, #16]
    stp x4, x5, [x19, #32]
    stp x6, x7, [x19, #48]
    ldp x19, x30, [sp], #16
    ret
    ENDP
    END
