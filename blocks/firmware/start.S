// start.S — bare-metal entry for the LGPU EXEC firmware.
// Spike boots at 0x80000000 in M-mode; set up a stack and call main.
// A return from main exits via HTIF tohost (the M0 firmware never
// returns; the harness tears the Spike process down).
    .section .text.start
    .globl _start
_start:
    la      t0, _trap_handler
    csrw    mtvec, t0
    li      t0, 0x6000
    csrs    mstatus, t0
    la      sp, _stack_top
    la      t0, _bss_start
    la      t1, _bss_end
1:  bgeu    t0, t1, 2f
    sd      zero, 0(t0)
    addi    t0, t0, 8
    j       1b
2:  call    main
    slli    a0, a0, 1
    ori     a0, a0, 1
    la      t0, tohost
    sd      a0, 0(t0)
1:  j       1b

    .section .text.start
    .balign 4
_trap_handler:
    li      t0, (0xEE << 1) | 1
    la      t1, tohost
    sd      t0, 0(t1)
1:  j       1b

    .section .tohost, "aw", @progbits
    .align 6
    .globl tohost
tohost:   .dword 0
    .align 6
    .globl fromhost
fromhost: .dword 0
