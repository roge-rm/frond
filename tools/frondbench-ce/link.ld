/* MIPS and SH-3. pack.py makes the exe from these sections. */
ENTRY(entry)
SECTIONS {
    __image_base__ = 0x10000;
    . = 0x11000;
    .text : { *(.text*) *(.rodata*) *(.names) }
    . = ALIGN(4096);
    .data : { *(.idata) *(.data* .sdata*) }
    . = ALIGN(4096);
    .bss : { *(.bss* .sbss* .scommon) *(COMMON) }
    __bss_end__ = .;
    /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.gnu.attributes) *(.note*) *(.eh_frame*) }
}
