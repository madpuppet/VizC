/*
 * MadUAE link script for Amiga programs.
 *
 * The program is linked at address 0 with its relocations kept (--emit-relocs), then elf2hunk turns every output section
 * into a hunk of an Amiga executable, which the loader (AmigaOS, or MadUAE's trackloader bootblock) relocates to wherever
 * it allocated memory. Sections named .MEMF_CHIP go to chip RAM: put data the custom chips read (copper lists, bitplanes,
 * sprites, samples) there with __attribute__((section(".MEMF_CHIP"))) in C, or "section .MEMF_CHIP,data" in vasm.
 *
 * .maduae_entry (support/crt0.asm) comes first: execution starts at the first byte of the first hunk.
 */
ENTRY(_start)

SECTIONS
{
    .text 0 :
    {
        KEEP(*(.maduae_entry))
        *(.text .text.* .gnu.linkonce.t.*)
        *(.rodata .rodata.* .gnu.linkonce.r.*)
        . = ALIGN(4);
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP(*(.init_array .ctors))
        __init_array_end = .;
    }

    .data :
    {
        *(.data .data.* .gnu.linkonce.d.*)
        *(.sdata .sdata.*)
    }

    .MEMF_CHIP :
    {
        *(.MEMF_CHIP .MEMF_CHIP.*)
    }

    .bss (NOLOAD) :
    {
        *(.bss .bss.* .gnu.linkonce.b.*)
        *(.sbss .sbss.*)
        *(COMMON)
    }

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame_hdr)
        *(.gnu.attributes)
    }
}
