ENTRY(diagnostic_reset)
MEMORY {
    VECTORS (rx) : ORIGIN = 0x08000000, LENGTH = 0x200
    DIAGNOSTIC (rx) : ORIGIN = 0x0800fa00, LENGTH = 0x600
    SRAM (rw) : ORIGIN = 0x20000000, LENGTH = 0x1800
}
SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > VECTORS
    .text : { *(.text*) *(.rodata*) } > DIAGNOSTIC
    .mailbox (NOLOAD) : { KEEP(*(.mailbox)) } > SRAM
    .unexpected : { *(.data*) *(.bss*) *(COMMON) } > SRAM
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
    __stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    ASSERT(SIZEOF(.unexpected) == 0, "Unexpected runtime initialization storage")
    ASSERT(SIZEOF(.mailbox) == 44, "Mailbox ABI changed")
}
