ENTRY(guest_main)

SECTIONS
{
    . = 0x100000;

    .text : ALIGN(16) {
        *(.text.guest_main)
        *(.text .text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(16) {
        *(.data .data.*)
    }

    /* Coverage data stays in the loaded image; the host-side llvm-cov reads
     * the mapping sections and debug info from the ELF file. */
    __llvm_covmap : ALIGN(8) {
        *(__llvm_covmap)
    }

    __llvm_covfun : ALIGN(8) {
        *(__llvm_covfun)
    }

    __llvm_prf_data : ALIGN(8) {
        __start___llvm_prf_data = .;
        KEEP(*(__llvm_prf_data))
        __stop___llvm_prf_data = .;
    }

    __llvm_prf_cnts : ALIGN(8) {
        __start___llvm_prf_cnts = .;
        KEEP(*(__llvm_prf_cnts))
        __stop___llvm_prf_cnts = .;
    }

    __llvm_prf_bits : ALIGN(8) {
        __start___llvm_prf_bits = .;
        KEEP(*(__llvm_prf_bits))
        __stop___llvm_prf_bits = .;
    }

    __llvm_prf_names : ALIGN(8) {
        __start___llvm_prf_names = .;
        KEEP(*(__llvm_prf_names))
        __stop___llvm_prf_names = .;
    }

    .bss : ALIGN(16) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        __bss_end = .;
    }

    __image_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame_hdr)
    }
}
