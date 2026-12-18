// Double comparisons for the DSi's ARM9, in ARM code and placed in ITCM.
//
// The game logic compares doubles thousands of times a frame (depths, positions, the GML
// comparison operators), and each comparison is a library call: the soft-float ABI has no
// compare instruction. libgcc's ARM routines go through two more calls and three stack
// operations for each one. These do the work directly: finite operands compare as sign and
// magnitude integers, and only infinities and NaNs take the longer path. The results are
// libgcc's for every input, NaNs included. Defining every symbol of libgcc's _arm_cmpdf2.o
// keeps that object out of the link (it is no longer copied to ITCM: see Makefile.blocksds).
//
// Flags as T_cdcmple sets them: Z when equal, C clear when a < b, and C set with Z clear
// when the operands are unordered. Only ip and the flags change.

#if REGML_DSI

#define REGML_DCMP_CORE(name, alo, ahi, blo, bhi)                                                \
    "    .type " #name ", %function\n"                                                          \
    #name ":\n"                                                                                 \
    "    mov     ip, " #ahi ", lsl #1\n"                                                       \
    "    mvns    ip, ip, asr #21\n"                                                             \
    "    movne   ip, " #bhi ", lsl #1\n"                                                       \
    "    mvnsne  ip, ip, asr #21\n"                                                             \
    "    beq     3f\n"                                                                          \
    "1:  orr     ip, " #alo ", " #blo "\n"                                                    \
    "    orr     ip, ip, " #ahi ", lsl #1\n"                                                   \
    "    orrs    ip, ip, " #bhi ", lsl #1\n"                                                   \
    "    beq     2f\n"                                                                          \
    "    teq     " #ahi ", " #bhi "\n"                                                        \
    "    bmi     4f\n"                                                                          \
    "    cmp     " #ahi ", #0\n"                                                               \
    "    blt     5f\n"                                                                          \
    "    cmp     " #ahi ", " #bhi "\n"                                                        \
    "    cmpeq   " #alo ", " #blo "\n"                                                        \
    "    bx      lr\n"                                                                          \
    "5:  cmp     " #bhi ", " #ahi "\n"                                                        \
    "    cmpeq   " #blo ", " #alo "\n"                                                        \
    "    bx      lr\n"                                                                          \
    "4:  cmp     " #bhi ", " #ahi "\n"                                                        \
    "    bx      lr\n"                                                                          \
    "2:  cmp     ip, ip\n"                                                                      \
    "    bx      lr\n"                                                                          \
    "3:  mov     ip, " #ahi ", lsl #1\n"                                                       \
    "    mvns    ip, ip, asr #21\n"                                                             \
    "    bne     6f\n"                                                                          \
    "    orrs    ip, " #alo ", " #ahi ", lsl #12\n"                                           \
    "    bne     7f\n"                                                                          \
    "6:  mov     ip, " #bhi ", lsl #1\n"                                                       \
    "    mvns    ip, ip, asr #21\n"                                                             \
    "    bne     1b\n"                                                                          \
    "    orrs    ip, " #blo ", " #bhi ", lsl #12\n"                                           \
    "    beq     1b\n"                                                                          \
    "7:  cmp     ip, #0\n"                                                                      \
    "    bx      lr\n"                                                                          \
    "    .size " #name ", . - " #name "\n"

#define REGML_DCMP_WRAP(name, core, cond_true, cond_false)                                       \
    "    .global " #name "\n"                                                                   \
    "    .type " #name ", %function\n"                                                          \
    #name ":\n"                                                                                 \
    "    str     lr, [sp, #-8]!\n"                                                              \
    "    bl      " #core "\n"                                                                  \
    "    mov" #cond_true "   r0, #1\n"                                                         \
    "    mov" #cond_false "   r0, #0\n"                                                        \
    "    ldr     lr, [sp], #8\n"                                                                \
    "    bx      lr\n"                                                                          \
    "    .size " #name ", . - " #name "\n"

asm("    .section .text.tdcmp, \"ax\", %progbits\n"
    "    .syntax unified\n"
    "    .arm\n"
    "    .align 2\n"
    // a against b, and b against a.
    REGML_DCMP_CORE(T_core_ab, r0, r1, r2, r3)
    REGML_DCMP_CORE(T_core_ba, r2, r3, r0, r1)

    "    .global T_cdcmple\n"
    "    .global T_cdcmpeq\n"
    "    .type T_cdcmple, %function\n"
    "    .type T_cdcmpeq, %function\n"
    "T_cdcmple:\n"
    "T_cdcmpeq:\n"
    "    b       T_core_ab\n"
    "    .global T_cdrcmple\n"
    "    .type T_cdrcmple, %function\n"
    "T_cdrcmple:\n"
    "    b       T_core_ba\n"

    // a == b: bitwise equal and not a NaN, or both zeros.
    "    .global T_dcmpeq\n"
    "    .type T_dcmpeq, %function\n"
    "T_dcmpeq:\n"
    "    teq     r0, r2\n"
    "    teqeq   r1, r3\n"
    "    bne     1f\n"
    "    mov     ip, r1, lsl #1\n"
    "    mvns    ip, ip, asr #21\n"
    "    movne   r0, #1\n"
    "    bxne    lr\n"
    "    orrs    ip, r0, r1, lsl #12\n"
    "    moveq   r0, #1\n"
    "    movne   r0, #0\n"
    "    bx      lr\n"
    "1:  orr     ip, r0, r2\n"
    "    orr     ip, ip, r1, lsl #1\n"
    "    orrs    ip, ip, r3, lsl #1\n"
    "    moveq   r0, #1\n"
    "    movne   r0, #0\n"
    "    bx      lr\n"
    "    .size T_dcmpeq, . - T_dcmpeq\n"

    REGML_DCMP_WRAP(T_dcmplt, T_core_ab, cc, cs)
    REGML_DCMP_WRAP(T_dcmple, T_core_ab, ls, hi)
    REGML_DCMP_WRAP(T_dcmpge, T_core_ba, ls, hi)
    REGML_DCMP_WRAP(T_dcmpgt, T_core_ba, cc, cs)

    // T_eqdf2 and T_nedf2: 0 when equal, 1 otherwise (unordered included).
    "    .global T_eqdf2\n"
    "    .global T_nedf2\n"
    "    .type T_eqdf2, %function\n"
    "    .type T_nedf2, %function\n"
    "T_eqdf2:\n"
    "T_nedf2:\n"
    "    str     lr, [sp, #-8]!\n"
    "    bl      T_core_ab\n"
    "    moveq   r0, #0\n"
    "    movne   r0, #1\n"
    "    ldr     lr, [sp], #8\n"
    "    bx      lr\n"
    // T_cmpdf2, T_ltdf2 and T_ledf2: -1, 0 or 1, and 1 when unordered.
    "    .global T_cmpdf2\n"
    "    .global T_ltdf2\n"
    "    .global T_ledf2\n"
    "    .type T_cmpdf2, %function\n"
    "    .type T_ltdf2, %function\n"
    "    .type T_ledf2, %function\n"
    "T_cmpdf2:\n"
    "T_ltdf2:\n"
    "T_ledf2:\n"
    "    str     lr, [sp, #-8]!\n"
    "    bl      T_core_ab\n"
    "    moveq   r0, #0\n"
    "    mvncc   r0, #0\n"
    "    movhi   r0, #1\n"
    "    ldr     lr, [sp], #8\n"
    "    bx      lr\n"
    // T_gedf2 and T_gtdf2: -1, 0 or 1, and -1 when unordered (b against a: unordered reads
    // as b > a).
    "    .global T_gedf2\n"
    "    .global T_gtdf2\n"
    "    .type T_gedf2, %function\n"
    "    .type T_gtdf2, %function\n"
    "T_gedf2:\n"
    "T_gtdf2:\n"
    "    str     lr, [sp, #-8]!\n"
    "    bl      T_core_ba\n"
    "    moveq   r0, #0\n"
    "    movcc   r0, #1\n"
    "    mvnhi   r0, #0\n"
    "    ldr     lr, [sp], #8\n"
    "    bx      lr\n"
    "    .text\n"
    "    .thumb\n");

#endif
asm(R"(
    .text
    .arm
    .align 2
    .global flagsT_le, flagsT_rle, flagsL_le, flagsL_rle
    .type flagsT_le, %function
    .type flagsT_rle, %function
    .type flagsL_le, %function
    .type flagsL_rle, %function
flagsT_le:  push {r4, lr}
    bl T_cdcmple
    mrs r0, cpsr
    and r0, r0, #0x60000000
    pop {r4, pc}
flagsT_rle: push {r4, lr}
    bl T_cdrcmple
    mrs r0, cpsr
    and r0, r0, #0x60000000
    pop {r4, pc}
flagsL_le:  push {r4, lr}
    bl L_cdcmple
    mrs r0, cpsr
    and r0, r0, #0x60000000
    pop {r4, pc}
flagsL_rle: push {r4, lr}
    bl L_cdrcmple
    mrs r0, cpsr
    and r0, r0, #0x60000000
    pop {r4, pc}
    .thumb
)");
