ENTRY(_start)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1800
}
SECTIONS {
    .text : { *(.text*) *(.rodata*) } > SRAM
    .result (NOLOAD) : {
        . = ALIGN(4);
        __result = .;
        . += 4;
    } > SRAM
    __stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    ASSERT(__result + 4 <= __stack_top - 128, "Insufficient stack space")
}
