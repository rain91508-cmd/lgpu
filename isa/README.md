# isa/

The Xlgpu shader ISA: `docs/spec/isa/LGPU_Shader_ISA_Spec.md` is the spec (moved 2026-12-27; this folder keeps the code), and
`lgpu_isa.py` is the shared machine-readable definition (CSR map,
instruction groups, descriptor constants) imported by the FL model, the
compiler retarget, and the RTL decoder. One source of truth — if the spec
and the Python disagree, that is a bug in one of them; fix both together.
