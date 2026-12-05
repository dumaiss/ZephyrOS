#!/usr/bin/env python3
"""Generate the deterministic cross-page pattern asset (test artifact).

The asset is KOS_RFST_CROSSPAGE_SIZE (0xC040) bytes:

    byte i = ((i & 0xFF) ^ ((i >> 8) & 0xFF)) & 0xFF

Packed into the test ROMFS it crosses multiple 8-KiB windows, so a
bounded romfs_read() exercises page transitions. tests/test_romfs_sim.py
checks the bytes read by the target. tests/target/include/romfs_selftest.h
pins the size.
"""

import sys
from pathlib import Path

SIZE = 0xC040


def pattern(size=SIZE):
    return bytes(((i & 0xFF) ^ ((i >> 8) & 0xFF)) & 0xFF for i in range(size))


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    data = pattern()
    Path(argv[1]).write_bytes(data)
    print("gen_asset: %s (%d bytes)" % (argv[1], len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
