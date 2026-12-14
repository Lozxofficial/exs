/* exs BIOS boot sector: the BIOS loads it to 0x7C00. A linker script rather
   than -Ttext, which newer ld.lld refuses below its default image base. */
ENTRY(_start)
SECTIONS
{
    . = 0x7C00;
    .text : { *(.text .text.*) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
