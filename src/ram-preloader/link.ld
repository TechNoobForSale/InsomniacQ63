SECTIONS {
  . = 0x209000;
  .text : { *(.text*) *(.rodata*) *(.q63def) . = ALIGN(4); *(.data*) }
  /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
  ASSERT(. <= 0x20b800, "too big")
  ASSERT(SIZEOF(.bss) == 0, "bss")
}
