"""Explicit Mk2 SRAM mappings for isolated CPU and SDK fragments.

The real simulator executes each instruction.  These fixtures supply only
initial memory and DAT state; they do not emulate calls or instructions.
"""
from z80sim import Z80


def flat_machine(image=b"", *, mapper_strict=True):
    """Eight consecutive SRAM pages in both banks, mapped as one 64KiB RAM."""
    z = Z80(b"", image, board="mk2", mapper_strict=mapper_strict)
    z.mapper.entries[:] = list(range(0x40, 0x48)) * 2
    z.mapper.dat_bank = 0
    z.mapper.map_enable = 1
    return z


def flat_memory(z):
    """The physical SRAM span selected by flat_machine's initial mappings."""
    return memoryview(z.phys)[0x80000:0x90000]
