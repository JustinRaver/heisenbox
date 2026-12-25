OUTPUT_ARCH("riscv")
ENTRY(_start)
SECTIONS
{
  . = 0x80200000;
  .text.init : { *(.text.init) }
  . = ALIGN(0x1000);
  .text : { *(.text) }
  . = ALIGN(0x1000);
  .data : { *(.data) *(.data.string) }
  .bss : { *(.bss) }
}
