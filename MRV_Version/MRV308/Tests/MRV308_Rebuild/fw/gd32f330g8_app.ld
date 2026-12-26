/* MRV308_Rebuild application slot inside the factory package layout (docs/02 §1.1):
 *   0x08000000-0x08000BFF  factory bootloader (never touched)
 *   0x08000C00-0x08000CFF  package header (written by host/make_package.py)
 *   0x08000D00-0x0800F7FF  this application (vectors first)
 *   0x0800F800 / F804 / FFFC  bootloader markers + checksum (make_package.py)
 * SRAM 8 KiB; at least 1.5 KiB must remain for the stack. */
MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08000D00, LENGTH = 0xEB00
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 8K
}
_estack    = ORIGIN(RAM) + LENGTH(RAM);
_min_stack = 1536;

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH
    .text : { *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
    _sidata = LOADADDR(.data);
    .data : { _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > RAM AT > FLASH
    .bss  : { _sbss = .; *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
    _sstack_guard = _ebss;
    ASSERT(_estack - _sstack_guard >= _min_stack, "SRAM: less than 1.5 KiB left for the stack")
    /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
