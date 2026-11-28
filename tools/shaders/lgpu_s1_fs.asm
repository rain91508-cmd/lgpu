# LGPU S1 fragment shader: constant color from the param block.
#
# Entry ABI (ISA spec section 9): a0 = param block pointer. The S1 param
# block layout (set by the llvmpipe FS shim in lp_lgpu_fs.c) is four
# consecutive f32 values: r, g, b, a at byte offsets 0, 4, 8, 12.
# The shader ignores all interpolated inputs: it reads its pixel CSRs
# into scratch (exercising the CSR path), loads the constant color,
# issues rtwrite for RT 0, and exits.
    csrr  t0, lgpu.pix.x
    csrr  t1, lgpu.pix.y
    csrr  t2, lgpu.laneid
    flw   f8, 0(a0)
    flw   f9, 4(a0)
    flw   f10, 8(a0)
    flw   f11, 12(a0)
    addi  t3, zero, 0
    rtwrite t3, f8
    endpgm
