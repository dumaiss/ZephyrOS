#!/usr/bin/env python3
"""Execute native ROMFS metadata, bounded-copy and corruption outcomes."""
import hashlib
import json
import os
import tempfile
import unittest

from tests.test_mk2_nucleus import Mk2NucleusCase, PAGE, common, nucleus, fixed_entries
from tests.replay import splice_store, ConsoleReplay
from tests.subsys.gen_crosspage import pattern
import romfspack

KOS_EINVAL = 2
KOS_ENOENT = 5


class RomfsSimBase(Mk2NucleusCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.production_rom = cls.rom
        root = os.path.dirname(os.path.dirname(__file__))
        with open(os.path.join(root, "build-mk2", "sys", "modules", "sio.mod"), "rb") as handle:
            cls.sio_mod = handle.read()
        cls.asset = pattern()
        with tempfile.TemporaryDirectory(prefix="native-romfs-") as tmp:
            files = []
            for name, kind, data in (("sio.mod", "MOD", cls.sio_mod), ("crosspage.bin", "DATA", cls.asset)):
                path = os.path.join(tmp, name)
                with open(path, "wb") as handle:
                    handle.write(data)
                files.append({"name": name, "type": kind, "path": path})
            manifest = os.path.join(tmp, "store.json")
            with open(manifest, "w") as handle:
                json.dump({"files": files}, handle)
            stream, _ = romfspack.pack(manifest, os.path.join(tmp, "store.romfs"))
        cls.entries = {e["name"]: e for e in romfspack.parse_image(stream)[1]}
        cls.rom = splice_store(cls.production_rom, stream, board="mk2")

    def setUp(self):
        self.scratch = self.syms["kos_gate_stack"]

    def patch_rom(self, z, logical, data):
        start = 8 * PAGE + logical
        z.phys[start:start + len(data)] = data

    def boot_romfs(self):
        return self.to_driver_load(self.machine())

    def init_romfs(self, z):
        return self.call(z, "_romfs_init")

    def lookup(self, z, name, out_addr):
        text = self.scratch + 0x140
        for i, value in enumerate(name + b"\0"):
            z.phys[common(text) + i] = value
        return self.call(z, "_romfs_lookup_ci", hl=text, de=out_addr)

    def read_file(self, z, name, offset, count):
        record, buf = self.scratch + 0x100, self.scratch
        self.assertEqual(self.lookup(z, name.encode(), record), 0)
        got = self.call(z, "_romfs_read", hl=record, stack=(offset & 0xFFFF, offset >> 16, buf, count))
        return got, bytes(z.phys[common(buf):common(buf) + count])

    def call_rom_access(self, z, page, offset, length, null=False):
        req = self.scratch + 0x100
        z.phys[common(req):common(req) + 5] = bytes([page, offset & 255, offset >> 8, length & 255, length >> 8])
        self.call(z, "_rom_access_copy", hl=0 if null else req)
        return z.a

    def staging(self, z):
        at = nucleus(self.syms["_rom_access_staging"])
        return bytes(z.phys[at:at + 128])


class TestSubsystemRomfsReplay(RomfsSimBase):
    def test_boot_loads_sio_from_romfs_and_selftest_passes(self):
        saved = self.rom
        try:
            self.rom = self.production_rom
            replay = ConsoleReplay.open("build-mk2", "konaos-mk2.bin", "konaos-mk2.map")
            boot = self.boot(replay.make_cpu())
        finally:
            self.rom = saved
        self.assertIn("console: driver OK", replay.trace(boot))
        self.assertNotIn(b"PANIC", bytes(boot.sio_tx))
        z = self.boot_romfs()
        chunks = []
        for at in range(0, len(self.sio_mod), 128):
            count = min(128, len(self.sio_mod) - at)
            got, data = self.read_file(z, "SIO.MOD", at, count)
            self.assertEqual(got, count)
            chunks.append(data)
        actual = b"".join(chunks)
        self.assertEqual(hashlib.sha256(actual).digest(), hashlib.sha256(self.sio_mod).digest())
        record = self.scratch + 0x100
        self.assertEqual(self.lookup(z, b"sio.mod", record), 0)
        self.assertEqual(bytes(z.phys[common(record) + 8:common(record) + 10]), b"\x01\x00")
        for at, count, expected in ((len(actual), 0, 0), (len(actual), 1, 0xFFFE), (len(actual) + 1, 0, 0xFFFE)):
            self.assertEqual(self.read_file(z, "sio.mod", at, count)[0], expected)
        boundary = PAGE - self.entries["crosspage.bin"]["offset"] % PAGE
        for at, count in ((0, 16), (len(self.asset) - 16, 16), (boundary - 16, 32)):
            got, data = self.read_file(z, "crosspage.bin", at, count)
            self.assertEqual(got, count)
            self.assertEqual(data, self.asset[at:at + count])

    def test_mutated_asset_is_detected_by_selftest(self):
        z = self.boot_romfs()
        at = self.entries["crosspage.bin"]["offset"]
        self.patch_rom(z, at, bytes([self.asset[0] ^ 255]))
        got, data = self.read_file(z, "crosspage.bin", 0, 16)
        self.assertEqual(got, 16)
        self.assertNotEqual(data, self.asset[:16])
        self.assertEqual(data, bytes([self.asset[0] ^ 255]) + self.asset[1:16])

    def test_mutated_container_byte_fails_the_checksum(self):
        z = self.boot_romfs()
        changed = 0x30
        self.patch_rom(z, self.entries["sio.mod"]["offset"] + changed, bytes([self.sio_mod[changed] ^ 1]))
        chunks = []
        for at in range(0, len(self.sio_mod), 128):
            got, data = self.read_file(z, "sio.mod", at, min(128, len(self.sio_mod) - at))
            self.assertEqual(got, len(data))
            chunks.append(data)
        actual = b"".join(chunks)
        self.assertNotEqual(sum(actual) & 0xFFFF, sum(self.sio_mod) & 0xFFFF)
        self.assertEqual(actual[:changed], self.sio_mod[:changed])
        self.assertEqual(actual[changed + 1:], self.sio_mod[changed + 1:])


class TestCorruptStoreReplay(RomfsSimBase):
    def test_corrupt_store_panics_before_module_execution(self):
        z = self.machine()
        self.patch_rom(z, 10, b"\x01")
        self.boot(z)
        tx = bytes(z.sio_tx)
        self.assertIn(b"PANIC: romfs: corrupt recovery image\r\n", tx)
        self.assertNotIn(b"console: driver OK", tx)
        self.assertNotIn(b"console: driver failed", tx)


class TestRomAccessPrimitive(RomfsSimBase):
    def test_valid_copy_stages_window_bytes(self):
        z = self.boot_romfs()
        entries = bytes(z.mapper.entries)
        self.assertEqual(self.call_rom_access(z, 8, 0x100, 16), 0)
        self.assertEqual(self.staging(z)[:16], self.rom[8 * PAGE + 0x100:8 * PAGE + 0x110])
        for i in range(16):
            if i not in (3, 4):
                self.assertEqual(z.mapper.entries[i], entries[i])
        self.assertEqual(fixed_entries(z), fixed_entries(None))

    def test_page_selection_reads_the_requested_page(self):
        z = self.boot_romfs()
        self.assertEqual(self.call_rom_access(z, 9, 0, 32), 0)
        self.assertEqual(self.staging(z)[:32], self.rom[9 * PAGE:9 * PAGE + 32])
        self.assertNotEqual(self.rom[9 * PAGE:9 * PAGE + 32], self.rom[8 * PAGE:8 * PAGE + 32])

    def test_window_edge_is_allowed(self):
        z = self.boot_romfs()
        self.assertEqual(self.call_rom_access(z, 8, 0x1F80, 128), 0)
        self.assertEqual(self.staging(z), self.rom[9 * PAGE - 128:9 * PAGE])

    def test_window_overrun_is_rejected_before_mapping(self):
        z = self.boot_romfs()
        before, canary = bytes(z.mapper.entries), self.staging(z)
        for page, offset, length in ((8, 0x1F81, 128), (8, 0x2000, 1), (0x2B, 0x1FFF, 2)):
            self.assertEqual(self.call_rom_access(z, page, offset, length), KOS_EINVAL)
        self.assertEqual(bytes(z.mapper.entries), before)
        self.assertEqual(self.staging(z), canary)

    def test_invalid_page_length_and_null_are_rejected(self):
        z = self.boot_romfs()
        before, canary = bytes(z.mapper.entries), self.staging(z)
        for page, offset, length in ((7, 0, 1), (0x2C, 0, 1), (8, 0, 0), (8, 0, 129), (8, 0x1F80, 129)):
            self.assertEqual(self.call_rom_access(z, page, offset, length), KOS_EINVAL)
        self.assertEqual(self.call_rom_access(z, 8, 0, 1, null=True), KOS_EINVAL)
        self.assertEqual(bytes(z.mapper.entries), before)
        self.assertEqual(self.staging(z), canary)

    def test_iff_state_is_saved_and_restored(self):
        for enabled in (False, True):
            z = self.boot_romfs()
            z.iff1 = z.iff2 = enabled
            self.assertEqual(self.call_rom_access(z, 8, 0x40, 8), 0)
            self.assertEqual((z.iff1, z.iff2), (enabled, enabled))

    def test_last_recovery_page_is_usable(self):
        z = self.boot_romfs()
        self.assertEqual(self.call_rom_access(z, 0x2B, 0, 128), 0)
        self.assertEqual(self.staging(z), self.rom[0x2B * PAGE:0x2B * PAGE + 128])


class TestRomfsReaderRejections(RomfsSimBase):
    def assert_init_rejects(self, mutation):
        z = self.boot_romfs()
        mutation(z)
        self.assertNotEqual(self.init_romfs(z), 0)
        self.assertEqual(self.lookup(z, b"sio.mod", self.scratch + 0x100), 0xFFFE)

    def test_valid_image_initializes(self):
        z = self.boot_romfs()
        self.assertEqual(self.init_romfs(z), 0)
        out = self.scratch + 0x100
        for spelling in (b"sio.mod", b"SIO.MOD", b"Sio.Mod", b"sio.MOD"):
            self.assertEqual(self.lookup(z, spelling, out), 0)
            raw = z.phys[common(out):common(out) + 10]
            self.assertEqual(int.from_bytes(raw[4:8], "little"), len(self.sio_mod))
            self.assertEqual(int.from_bytes(raw[8:10], "little"), 1)
        self.assertEqual(self.lookup(z, b"absent.mod", out), 0xFFFB)


    def test_bad_magic(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 0, b"XRFS"))

    def test_bad_version(self):
            self.assert_init_rejects(lambda z: self.patch_rom(z, 4, b"\x02"))

    def test_bad_entry_size(self):
            self.assert_init_rejects(lambda z: self.patch_rom(z, 5, b"\x20"))

    def test_nonzero_header_reserved(self):
            self.assert_init_rejects(lambda z: self.patch_rom(z, 10, b"\x01\x00"))

    def test_mismatched_directory_size(self):
            self.assert_init_rejects(lambda z: self.patch_rom(z, 8, b"\x24\x00"))

    def test_image_size_beyond_capacity(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 12, b"\x00\x00\x90\x00"))

    def test_unsupported_entry_flags(self):
            # First entry flags field is at header 16 + 32.
            self.assert_init_rejects(lambda z: self.patch_rom(z, 16 + 32, b"\x07\x00"))

    def test_entry_reserved_nonzero(self):
            self.assert_init_rejects(lambda z: self.patch_rom(z, 16 + 34, b"\x01\x00"))

    def test_entry_offset_into_table(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 16 + 24, b"\x10\x00\x00\x00"))

    def test_entry_size_leaves_image(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 16 + 28, b"\xFF\xFF\xFF\x00"))

    def test_unterminated_name(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 16, b"X" * 24))

    def test_empty_name(self):
            self.assert_init_rejects(
                lambda z: self.patch_rom(z, 16, b"\x00"))
