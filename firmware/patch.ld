ENTRY(wl_monitor_hook)

MEMORY
{
    PATCH (rwx) : ORIGIN = 0x00218400, LENGTH = 0x1000
}

SECTIONS
{
    .text : {
        *(.text*)
    } > PATCH

    .rodata : ALIGN(4) {
        *(.rodata*)
    } > PATCH

    .data : ALIGN(4) {
        *(.data*)
    } > PATCH

    .bss : ALIGN(4) {
        *(.bss*)
        *(COMMON)
    } > PATCH

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.attributes*)
        *(.comment*)
        *(.note*)
    }
}
