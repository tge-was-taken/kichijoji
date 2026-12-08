/* The driver sits at 0x80200000, past the retail 2 MB; PCSX-Redux runs with -8mb so it is RAM. */
ENTRY(driver_vblank)
SECTIONS
{
	. = 0x80200000;
	.text : { *(.text .text.*) }
	.rodata : { *(.rodata .rodata.* .rodata1) }
	.data : { *(.data .data.* .sdata .sdata.*) }
	.bss : { *(.bss .bss.* .sbss .sbss.* COMMON) }
	.patch_pc : { KEEP(*(.patch_pc)) }
	.patch : { KEEP(*(.patch)) }
	/DISCARD/ : { *(.comment) *(.reginfo) *(.MIPS.abiflags) *(.MIPS.options) *(.pdr) *(.mdebug.*) *(.gnu.attributes) *(.note.*) }
}
