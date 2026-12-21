ENTRY(peripheral_reset)
MEMORY {
    SRAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1800
}
PROVIDE(__sram_image_base = 0x20000100);
SECTIONS {
    .mailbox (NOLOAD) : { KEEP(*(.mailbox)) } > SRAM
    .vectors __sram_image_base : { KEEP(*(.vectors)) } > SRAM
    .text : { *(.text*) *(.rodata*) } > SRAM
    .state (NOLOAD) : { KEEP(*(.state)) } > SRAM
    .unexpected : { *(.data*) *(.bss*) *(COMMON) } > SRAM
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
    __stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    ASSERT(SIZEOF(.mailbox) == 44, "Mailbox ABI changed")
    ASSERT((ADDR(.vectors) & 0xff) == 0, "Vector table must be aligned")
    ASSERT(SIZEOF(.state) <= 1024, "Runtime state grew unexpectedly")
    ASSERT(ADDR(.state) + SIZEOF(.state) <= __stack_top - 1024,
           "Insufficient stack reserve")
    ASSERT(SIZEOF(.unexpected) == 0, "Unexpected runtime initialization storage")
}
