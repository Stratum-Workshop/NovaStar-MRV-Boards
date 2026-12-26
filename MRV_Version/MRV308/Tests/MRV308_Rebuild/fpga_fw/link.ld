/* MRV308_Rebuild soft-CPU firmware: everything in the code/data EBR at 0 (mrv_soc code banks A 16 KiB + B 8 KiB = 24 KiB) */
ENTRY(_start)
MEMORY { RAM (rwx) : ORIGIN = 0, LENGTH = 24K }
STACK_SIZE = 1024;                 /* deepest path measured with -fstack-usage: about 0.6 KiB */
SECTIONS
{
    .text : { *(.text.start) *(.text*) } > RAM
    .rodata : { *(.rodata*) *(.srodata*) } > RAM
    .data : { . = ALIGN(4); __data_start = .; *(.sdata*) *(.data*) } > RAM
    __global_pointer$ = __data_start + 0x800;
    .bss (NOLOAD) : { . = ALIGN(4); __bss_start = .; *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > RAM
    __stack_top = ORIGIN(RAM) + LENGTH(RAM);
    ASSERT(__bss_end + STACK_SIZE <= __stack_top, "firmware + stack do not fit the RAM")
}
