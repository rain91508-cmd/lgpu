# LGPU S1 fragment shader: constant color from the param block.
#
# Entry ABI (ISA spec section 9): a0 = param block pointer. The S1 param
# block layout (set by the llvmpipe FS shim in lp_lgpu_fs.c) is four
# consecutive f32 values: r, g, b, a at byte offsets 0, 4, 8, 12.
# The shader ignores all interpolated inputs: it reads its pixel CSRs
# into scratch (exercising the CSR path), loads the constant color
# into the x-register group at x10 (a0..a3 — caller-saved, since
# the shader is entered like a function and the group must not
# clobber callee-saved registers; Zfinx spellings: flw names the
# x registers that receive the values), issues rtwrite for RT 0,
# and exits. The param pointer is copied to t0 first because the
# group itself overwrites a0.
    csrr  t0, lgpu.pix.x
    csrr  t1, lgpu.pix.y
    csrr  t2, lgpu.laneid
    mv    t0, a0
    flw   a0, 0(t0)
    flw   a1, 4(t0)
    flw   a2, 8(t0)
    flw   a3, 12(t0)
    addi  t3, zero, 0
    rtwrite t3, a0
    endpgm
