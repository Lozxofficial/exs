/* The kernel lives in the top 2 GiB of the address space (-mcmodel=kernel). */
ENTRY(_start)

PHDRS {
    text   PT_LOAD FLAGS(5); /* r-x */
    rodata PT_LOAD FLAGS(4); /* r-- */
    data   PT_LOAD FLAGS(6); /* rw- */
}

SECTIONS {
    . = 0xFFFFFFFF80000000;
    __kernel_start = .;

    .text : {
        __text_start = .;
        *(.text .text.*)
        __text_end = .;
    } :text

    . = ALIGN(4096);
    .rodata : {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    } :rodata

    . = ALIGN(4096);
    .data : {
        __data_start = .;
        *(.data .data.*)
    } :data
    /* Coverage builds only (make COVERAGE=1): profile counters, MC/DC
       bitmaps, records and names, kept below __kernel_end. */
    __llvm_prf_cnts : { *(__llvm_prf_cnts) } :data
    __llvm_prf_bits : { *(__llvm_prf_bits) } :data
    __llvm_prf_data : { *(__llvm_prf_data) } :data
    __llvm_prf_names : { *(__llvm_prf_names) } :data
    .bss : { *(COMMON) *(.bss .bss.*) } :data

    __kernel_end = .;

    /DISCARD/ : { *(.eh_frame*) *(.note*) *(.comment) }
}
