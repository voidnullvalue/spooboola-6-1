ENTRY(peripheral_reset)

MEMORY {
    FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 64K
    SRAM  (rw) : ORIGIN = 0x20000000, LENGTH = 6K
}

SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > FLASH
    .text : { *(.text*) *(.rodata*) } > FLASH
    .mailbox (NOLOAD) : { KEEP(*(.mailbox)) } > SRAM
    .state (NOLOAD) : { KEEP(*(.state)) } > SRAM
    .unexpected : { *(.data*) *(.bss*) *(COMMON) } > SRAM
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
    __stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    ASSERT(SIZEOF(.vectors) == 192, "Unexpected vector table size")
    ASSERT(SIZEOF(.mailbox) == 44, "Mailbox ABI changed")
    ASSERT(ADDR(.state) + SIZEOF(.state) <= __stack_top - 1024,
           "Insufficient stack reserve")
    ASSERT(SIZEOF(.unexpected) == 0, "Unexpected runtime initialization storage")
}
