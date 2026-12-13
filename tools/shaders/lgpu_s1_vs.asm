# LGPU S1 vertex shader: passthrough copy, attribute record -> output slot.
#
# Entry ABI (ISA spec section 9): a1 = this lane's attribute record,
# a2 = this lane's output slot, a3 = record stride in bytes. The S1
# record layout (set by the llvmpipe VS shim in lp_lgpu_vs.c) is 32
# bytes: vec4 position at offset 0, vec4 color at offset 16, identical
# in the attribute record and the output slot, so the shader is a plain
# 32-byte copy loop (8 x lw/sw on the 32-bit base) and a3 equals the
# record size.
    addi  t0, zero, 0        # byte offset within the record
    addi  t1, zero, 32       # record size in bytes
loop:
    add   t2, a1, t0
    lw    t3, 0(t2)
    add   t4, a2, t0
    sw    t3, 0(t4)
    addi  t0, t0, 4
    blt   t0, t1, loop
    endpgm
