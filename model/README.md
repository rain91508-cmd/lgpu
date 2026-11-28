# model/

The three model levels, all consuming identical packet streams and the
shared parameters in `common/params.py`:

- `fl/` — Python functional model (Stage 1).
- `cl/` — PyMTL3 cycle-level model (Stage 2).
- `rtl/` — PyMTL3 RTL, converted to Verilog (Stage 3).

Interfaces (HW doc §6 formats + the Xlgpu ISA) freeze before the
implementations; a higher level is validated by differential runs against
the level below on the same traces.
