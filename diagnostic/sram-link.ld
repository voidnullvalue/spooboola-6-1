ENTRY(diagnostic_reset)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1800
}
SECTIONS {
    .mailbox (NOLOAD) : { KEEP(*(.mailbox)) } > SRAM
    .vectors ALIGN(256) : { KEEP(*(.vectors)) } > SRAM
    .text : { *(.text*) *(.rodata*) } > SRAM
    .unexpected : { *(.data*) *(.bss*) *(COMMON) } > SRAM
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
    __stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    ASSERT(SIZEOF(.unexpected) == 0, "Unexpected runtime initialization storage")
    ASSERT(SIZEOF(.mailbox) == 44, "Mailbox ABI changed")
    ASSERT(ADDR(.vectors) == 0x20000100, "Vector table placement changed")
    ASSERT(ADDR(.text) + SIZEOF(.text) <= __stack_top - 1024, "Insufficient stack reserve")
}
