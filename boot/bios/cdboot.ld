/* exs BIOS boot stub for CDs: the BIOS loads it to 0x7C00. Stage 2 is read
   to 0x8000, over the stub's padding, so the stub itself has to end there. */
ENTRY(_start)
SECTIONS
{
    . = 0x7C00;
    .text : { *(.text .text.*) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
ASSERT(. <= 0x8000, "the CD boot stub runs into stage 2 at 0x8000")
