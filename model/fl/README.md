# model/fl/

The Python functional model (Stage 1): executes the recorded packet
stream functionally — no timing — and defines the arithmetic (plan S0-5:
FL is the bit-exact reference for CL and RTL; SFU behavior is defined
here per the D-ISA-12 contract).

Exit target: triangle and Mandelbulb pixel-exact through
app → driver → packets → FL → PNG against the llvmpipe goldens in
`tests/goldens/`. Not yet implemented — Stage 1 work.
