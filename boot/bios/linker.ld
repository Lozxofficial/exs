/* exs BIOS loader, stage 2: loaded by stage 1 to 0x8000 and run there. The
   parts real mode uses (entry.S) come first so that they stay below 64 KiB;
   .bss holds the buffers the BIOS reads into, so all of it stays below the
   stack's bottom in the EBDA's way (0x70000 is far from both). */
ENTRY(_start)
SECTIONS
{
    . = 0x8000;
    .text : { *(.text.entry) *(.data.entry) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    . = ALIGN(16);
    __bss_start = .;
    .bss : { *(.bss .bss.*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
ASSERT(__bss_end <= 0x70000, "stage 2 is too big for the memory below 0x70000")
