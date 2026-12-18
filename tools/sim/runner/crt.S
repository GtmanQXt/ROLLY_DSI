    .syntax unified
    .arm
    .section .crt0, "ax"
    .global _start
_start:
    mov r0, sp
    bic sp, sp, #7
    ldr r1, =sim_start_c
    bx r1
    .pool
