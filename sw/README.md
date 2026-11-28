# sw/

The LGPU software stack: a fork of Lavapipe from Mesa 26.3.1. Mesa itself
stays an external pinned dependency (see `third_party/PINS.yaml`); this
directory holds the fork's LGPU-specific work and patch queue.

Stage 1 work: REC replaces `lvp_execute.c` as the packet recorder — the
driver records the HW-doc §6.1 packet stream instead of executing commands
in software, and the same stack drives the FL/CL/RTL models live or via
recorded traces (`tools/trace/`).
