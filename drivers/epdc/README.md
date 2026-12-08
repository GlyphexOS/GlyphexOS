# EPDC Driver

This is the core of the entire project.

## Responsibilities
- Initialize EPDC clocks and power
- Load waveform
- Allocate and manage frame buffers
- Submit full and partial update regions
- Wait for update completion
- Support multiple waveform modes (GC16, A2, DU, etc.)
- Provide a clean framebuffer / damage-region API to userspace

## References
- i.MX6SLL Reference Manual — EPDC chapter
- Mainline Linux EPDC drivers (for algorithm ideas only; do not copy code)
- Extracted waveform from the original device

Partial updates are mandatory for acceptable page-turn performance. Full refreshes should be used sparingly.
