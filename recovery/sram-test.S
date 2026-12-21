.syntax unified
.cpu cortex-m0plus
.thumb
.global _start
.thumb_func
_start:
    ldr r0, =__stack_top
    mov sp, r0
    ldr r0, =__result
    ldr r1, =0x50415254
    ldr r2, =0x01020304
    eors r1, r2
    str r1, [r0]
done:
    wfi
    b done
