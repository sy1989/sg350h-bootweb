/* Development-only placement. Not a vendor BTL container or flash payload.
 * 0x98000000 is the D840N load address; the F7005 build rewrites this address
 * to 0x93000000 so its 120 MiB upload buffer stays inside the measured
 * 0x93000000-0x9D6F9000 free window. */
ENTRY(bootweb_standalone)
EXTERN(bw_lwip_bind)
SECTIONS {
    . = 0x98000000;
    .text : { KEEP(*(.text.entry)) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    . = ALIGN(16);
    __bss_start = .;
    .bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.eh_frame*) }
}
