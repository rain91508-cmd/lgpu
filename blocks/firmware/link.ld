OUTPUT_ARCH(riscv)
ENTRY(_start)
MEMORY { RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 16M }
SECTIONS {
  . = ORIGIN(RAM);
  .text : { *(.text.start) *(.text*) } > RAM
  .rodata : { *(.rodata*) } > RAM
  .data : { *(.data*) } > RAM
  .tohost : { *(.tohost) } > RAM
  .bss : { _bss_start = .; *(.bss*) *(COMMON) _bss_end = .; } > RAM
  . = ALIGN(16);
  _stack_bottom = .;
  . += 64K;
  _stack_top = .;
}
