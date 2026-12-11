// Unsigned 32-bit division for the DSi's ARM9, in ARM code and placed in ITCM.
//
// The libgcc this build links is the Thumb multilib, whose __udivsi3 is a Thumb-1 shift-and-
// subtract loop: about 125 instructions for a hash modulo (hash % bucket_count), and the
// std::unordered_map lookups of variable names do hundreds of those per frame. This is
// libgcc's ARM version for ARMv5 (CLZ, then one compare/add/subtract step per quotient bit),
// without its special cases (dividing by 1 or a power of two takes the same path), and with
// the remainder taken from the division itself instead of a multiply. One routine
// serves __udivsi3, __aeabi_uidiv and __aeabi_uidivmod (quotient in r0, remainder in r1),
// so libgcc's _udivsi3.o is never linked.

#if REGML_DSI

asm(R"(
    .section .itcm.regml_udiv, "ax", %progbits
    .syntax unified
    .arm
    .align 2
    .global __udivsi3
    .global __aeabi_uidiv
    .global __aeabi_uidivmod
    .type __udivsi3, %function
    .type __aeabi_uidiv, %function
    .type __aeabi_uidivmod, %function
__udivsi3:
__aeabi_uidiv:
__aeabi_uidivmod:
    cmp     r1, #0
    beq     .Lregml_udiv_zero
    cmp     r0, r1
    movlo   r1, r0
    movlo   r0, #0
    bxlo    lr
    clz     r3, r0
    clz     r2, r1
    sub     r3, r2, r3
    rsbs    r3, r3, #31
    addne   r3, r3, r3, lsl #1
    mov     r2, #0
    addne   pc, pc, r3, lsl #2
    nop
    .set    regml_shift, 32
    .rept   32
    .set    regml_shift, regml_shift - 1
    cmp     r0, r1, lsl #regml_shift
    adc     r2, r2, r2
    subcs   r0, r0, r1, lsl #regml_shift
    .endr
    mov     r1, r0
    mov     r0, r2
    bx      lr
.Lregml_udiv_zero:
    @ Like libgcc: quotient 0 (its __aeabi_idiv0 does nothing here).
    mov     r0, #0
    bx      lr
    .size __udivsi3, . - __udivsi3
    .size __aeabi_uidiv, . - __aeabi_uidiv
    .size __aeabi_uidivmod, . - __aeabi_uidivmod
    .text
    .thumb
)");

#endif
