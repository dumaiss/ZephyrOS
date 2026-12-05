"""Host checks for the IPC substrate acceptance image.

Pins the structural facts the `ipc-selftest` image, its client program and
its replay depend on, without booting anything:

  - the build wiring (target, system file, image names, manifests);
  - the pinned ABI: the CALL syscall number, the frame and argument-block
    layouts and the descriptor conventions in abi/kos/ipc.h;
  - the residency classification: the substrate is `fixed-required`, the
    driver loader is `cold`, and production links all of them, so no
    object is test-linked;
  - the client program's data fits the syscall argument window, including
    every libkos marshalling block;
  - the SDK surface and the container manifests the loader validates;
  - the copy paths: the caller-buffer probe's window layout (code above the
    0100h-02FFh buffer it names), the driver I/O buffer rule in the
    container manifests, the loader's range check and native common
    mapping continuations.

Run with: `python3 -m unittest tests.test_ipc_selftest`.
"""

import json
import os
import re
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tests"))

import mapcheck  # noqa: E402

MAKEFILE = os.path.join(ROOT, "Makefile")
ABI = os.path.join(ROOT, "abi", "kos", "ipc.h")
SDK_HEADER = os.path.join(ROOT, "user", "sdk", "include", "kos", "ipc.h")
SDK_INTERNAL = os.path.join(ROOT, "user", "sdk", "src", "kos_internal.h")
SDK_SOURCE = os.path.join(ROOT, "user", "sdk", "src", "ipc.c")
SDK_GATE = os.path.join(ROOT, "user", "sdk", "src", "ipcgate.asm")
EXE_MK = os.path.join(ROOT, "user", "sdk", "exe.mk")
# The generic exe_program rule.
RULE_MK = os.path.join(ROOT, "mk", "kos.mk")
RESIDENCY = os.path.join(ROOT, "config", "residency-mk2.json")
SYSTEM_JSON = os.path.join(ROOT, "systems", "ipc.json")
CLIENT_DIR = os.path.join(ROOT, "tests", "target", "ipc")
DRIVER_MANIFESTS = os.path.join(CLIENT_DIR, "manifests")

IMAGE_SUBDIR = os.path.join(ROOT, "build-ipc-selftest")
PROD_SUBDIR = os.path.join(ROOT, "build-mk2")
# The driver images, reports and boot manifest belong to the IPC image's
# own module directory (one `$(MODULES)` per build, no subdirectory).
MODULE_DIR = os.path.join(IMAGE_SUBDIR, "sys", "modules")
DRIVER_DIR = os.path.join(IMAGE_SUBDIR, "sys", "modules")

SYSCALL_WINDOW_BASE = 0x0100
SYSCALL_WINDOW_END = 0x2000
SPLIT = 0x6000

# The manifest also pins every declarable fact the packer can check: the
# load order and the images that may name each dependency.
LOADS_BEFORE = {
    "ioc": [],
    "fat": ["ioc"],
    "vfs": ["ioc", "fat"],
    "echo": ["ioc", "fat", "vfs"],
    "con": ["ioc", "fat", "vfs", "echo"],
    "irqx": ["ioc", "fat", "vfs", "echo", "con"],
}
IPC_ENDPOINT_VERSION = 1


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def symbols(map_path):
    found = {}
    with open(map_path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            match = re.match(r"\s*([0-9A-Fa-f]{8})\s+(\S+)(?:\s+\S+)?\s*$",
                             line)
            if match:
                found[match.group(2)] = int(match.group(1), 16)
    return found


class TestIpcBuildWiring(unittest.TestCase):
    def test_makefile_has_the_acceptance_image(self):
        text = read(MAKEFILE)
        for token in ('ACCEPTANCE_IMAGE,ipc,build-ipc-selftest,ipc,,-ipc-selftest',
                      'systems/$(SYSTEM).json', 'ipc-selftest: ipc-image',
                      'tests.test_ipc_selftest_sim', 'exe_program,ipccopy'):
            self.assertIn(token, text)
        system = json.loads(read(SYSTEM_JSON))
        self.assertIn('ipccopy.exe', system['store'])
        self.assertEqual(system['boot'], '/system/ipccopy.exe')

    def test_makefile_builds_the_probe_above_its_caller_buffer(self):
        text = read(MAKEFILE)
        self.assertIn("ipccopy.c ipccopy_entry.asm", text)
        self.assertIn("NO_CRT0=1,ENTRY=ipc_copy_entry", text)
        self.assertIn("LOWBASE=0x0300,CODEBASE=0x0360", text)

    def test_exe_rule_owns_the_code_base_option(self):
        text = read(RULE_MK)
        self.assertIn("CODEBASE=", text)
        self.assertIn("LOWBASE=", text)
        self.assertIn("'-b _KOS_SDK_DATA = $$($(1)_LOWBASE)'", text)
        self.assertIn("'-b _CODE = $$($(1)_CODEBASE)'", text)

    def test_container_data_area_is_named_for_the_rule(self):
        text = read(MAKEFILE)
        self.assertIn("--dataseg DRIVER_IO", text)

    def test_loader_and_packer_enforce_the_driver_tiers(self):
        text = read(os.path.join(ROOT, "kernel", "driver",
                                "driver_loader.c"))
        # The nucleus loader refuses a segment whose allocation leaves its
        # tier (the hot tier 6000h-DFFFh, which contains the io role's
        # 8000h-BFFFh driver I/O window, and the boot/bulk tier
        # 0000h-5FFFh); the packer refuses the same set at build time.
        self.assertIn("DRIVER_HOT_BASE", text)
        self.assertIn("DRIVER_HOT_END", text)
        self.assertIn("DRIVER_BOOT_END", text)
        packer = read(os.path.join(ROOT, "tools", "modpack.py"))
        self.assertIn('"io": (0x8000, 0xC000)', packer)
        self.assertIn('"hot": (0x6000, 0xE000)', packer)
        self.assertIn("does not fit its tier", packer)

    def test_makefile_builds_the_substrate_and_the_loader(self):
        text = read(MAKEFILE)
        for token in ('ipc:kernel/ipc/ipc.c', 'ipc_asm:kernel/ipc/ipc_asm.asm',
                      'driver_loader:kernel/driver/driver_loader.c',
                      'kernel/vfs/router.c', 'kernel/syscall/object.c',
                      '$(BUILD)/store.json', 'tools/systemgen.py', 'modpack.py plan',
                      '$(MODULES)/ipc_%.rel:', '--codeseg BOOT --dataseg BOOT_DATA',
                      '--dataseg HOT', '--dataseg DRIVER_IO'):
            self.assertIn(token, text)
        system = json.loads(read(SYSTEM_JSON))
        self.assertEqual(system['drivers'][2:], ['tests/target/ipc/manifests/' + name
            for name in ('ioc', 'fat', 'vfs', 'echo', 'con', 'irqx')])

    def test_client_program_is_an_ordinary_sdk_program(self):
        text = read(MAKEFILE)
        self.assertIn("exe_program,ipc,tests/target/ipc", text)
        self.assertIn("ACCEPTANCE_IMAGE,ipc,", text)

    def test_dispatch_is_routed_in_the_dispatcher_proper(self):
        # 06h-0Bh reach the object family from the production switch, and
        # no acceptance hook routes a syscall.
        text = read(os.path.join(ROOT, "kernel", "syscall.c"))
        self.assertIn("KOS_SYSCALL_BIND", text)
        self.assertIn("kos_object_dispatch", text)
        self.assertNotIn("KOS_SYSCALL_IPC_LOOKUP", text)
        self.assertNotIn("kos_target_test_syscall", text)
        self.assertNotIn("KOS_TARGET_TEST_BUILD", text)


class TestIpcAbi(unittest.TestCase):
    def test_pinned_numbers_and_layouts(self):
        text = read(ABI)
        for pattern, value in (
                ("KOS_SYSCALL_CALL", 0x07),
                ("KOS_IPC_FRAME_SIZE", 32),
        ):
            match = re.search(r"#define %s\s+(0x[0-9A-Fa-f]+|[0-9]+)" % pattern,
                              text)
            self.assertIsNotNone(match, pattern)
            self.assertEqual(int(match.group(1), 0), value, pattern)

    def test_argument_blocks_and_frame_are_static_asserted(self):
        text = read(ABI)
        for token in ("sizeof(struct kos_ipc_frame) == KOS_IPC_FRAME_SIZE",
                      "sizeof(struct kos_ipc_call_args) == 44",
                      "offsetof(struct kos_ipc_call_args, frame) == 10",
                      "offsetof(struct kos_ipc_call_args, status) == 42",
                      "offsetof(struct kos_ipc_frame, status) == 30"):
            self.assertIn(token, text, token)

    def test_the_window_rule_is_documented(self):
        text = read(ABI)
        self.assertIn('KOS_USER_BUFFER_BASE', text)
        gate = read(os.path.join(ROOT, 'kernel/syscall/entry.asm'))
        self.assertIn('map_ops.inc', gate)
        dispatch = read(os.path.join(ROOT, 'kernel/syscall.c'))
        self.assertIn('addr < KOS_USER_BUFFER_BASE || addr >= KOS_USER_BUFFER_END', dispatch)

    def test_the_driver_io_rule_is_documented(self):
        text = read(os.path.join(ROOT, 'tools/modpack.py'))
        self.assertIn('"io": (0x8000, 0xC000)', text)


class TestIpcResidency(unittest.TestCase):
    def test_classification_covers_the_substrate(self):
        residency = mapcheck.load_mk2_residency(RESIDENCY)
        for name in ('ipc', 'ipc_asm', 'pages_mk2', 'page_copy_mk2', 'dat_map_mk2'):
            self.assertIn(name, residency.fixed)
        self.assertIn('driver_loader', residency.sets[1])
        self.assertNotIn('ipc_common', residency.fixed)

    def test_production_linker_script_lists_the_substrate(self):
        text = read(MAKEFILE)
        for token in ('ipc:kernel/ipc/ipc.c', 'ipc_asm:kernel/ipc/ipc_asm.asm',
                      'driver_loader:kernel/driver/driver_loader.c',
                      'page_copy_mk2:kernel/memory/mk2/page_copy.asm',
                      'object:kernel/syscall/object.c', 'vfs_router:kernel/vfs/router.c'):
            self.assertIn(token, text)

    def test_production_image_carries_the_substrate(self):
        found = symbols(os.path.join(PROD_SUBDIR, 'konaos-mk2.map'))
        for name in ('_ipc_install_endpoint', '_kos_driver_copy', '_ipc_nucleus_call', 'kos_driver_stack'):
            self.assertGreaterEqual(found[name], 0x2000)
            self.assertLess(found[name], 0x6000)
        self.assertGreaterEqual(found['_driver_load_all'], 0x16000)
        self.assertLess(found['_driver_load_all'], 0x1A000)
        self.assertNotIn('_ipc_lookup', found)


class TestIpcImageLayout(unittest.TestCase):
    def setUp(self):
        self.map_path = os.path.join(IMAGE_SUBDIR, "konaos.map")
        if not os.path.exists(self.map_path):
            self.fail("build-ipc-selftest missing; run make ipc-selftest")
        self.syms = symbols(self.map_path)

    def test_substrate_is_fixed_and_the_bodies_are_cold(self):
        for name in ('_ipc_install_endpoint', '_driver_boot', '_kos_driver_copy', '_ipc_invoke'):
            self.assertGreaterEqual(self.syms[name], 0x2000)
            self.assertLess(self.syms[name], SPLIT)
        self.assertGreaterEqual(self.syms['_kos_object_dispatch'], 0x6000)
        self.assertLess(self.syms['_kos_object_dispatch'], 0xA000)
        self.assertGreaterEqual(self.syms['_driver_load_all'], 0x16000)
        self.assertLess(self.syms['_driver_load_all'], 0x1A000)
        self.assertGreaterEqual(self.syms['kos_dat_enter'], 0xE000)
        self.assertLess(self.syms['kos_dat_enter'], 0xEC00)
        self.assertEqual(self.syms['kos_driver_stack'], 0x5D00)
        self.assertEqual(self.syms['kos_driver_stack_top'], 0x5F00)

    def test_six_driver_containers_are_packed_and_manifested(self):
        if not os.path.exists(os.path.join(MODULE_DIR, "echo.mod")):
            self.fail("the IPC image's driver images are not packed; "
                          "run make ipc-selftest")
        # The drivers are not linked into the kernel: they are
        # containers in the recovery store, named by the boot manifest the
        # loader reads.  The image carries no blob symbol.
        for name in ("echo", "con", "ioc", "fat", "vfs", "irqx"):
            self.assertNotIn("_ipc_%s_mod" % name, self.syms, name)

        # The image also boots the SIO and console drivers
        # its SDK programs print through, ahead of the synthetic set.
        order = ["sio.mod", "console-serial.mod",
                 "ioc.mod", "fat.mod", "vfs.mod",
                 "echo.mod", "con.mod", "irqx.mod"]
        with open(os.path.join(DRIVER_DIR, "drivers.man"), "rb") as handle:
            data = handle.read()
        self.assertEqual(len(data), 24 * len(order))
        names = [data[i * 24:(i + 1) * 24].split(b"\0")[0].decode()
                 for i in range(len(order))]
        self.assertEqual(names, order)

        # Every named container is a driver image whose io segment fits
        # the 8000h-BFFFh I/O window and whose hot segment fits its tier.
        with open(os.path.join(DRIVER_DIR, "drivers.plan.json"),
                  encoding="utf-8") as handle:
            report = json.load(handle)
        self.assertEqual(report["order"], order)
        for entry in report["drivers"]:
            self.assertGreaterEqual(entry["hot_base"], 0x6000, entry)
            self.assertLess(entry["hot_base"], 0xE000, entry)
            if entry["io_base"] is not None:
                self.assertGreaterEqual(entry["io_base"], 0x8000, entry)
                self.assertLess(entry["io_base"], 0xC000, entry)
            if entry["boot_base"] is not None:
                self.assertGreaterEqual(entry["boot_base"], 0, entry)
                self.assertLess(entry["boot_base"], 0x6000, entry)
        nucleus = report["nucleus"]
        self.assertLessEqual(nucleus["driver_hot_bytes"],
                             nucleus["driver_hot_capacity_bytes"])
        self.assertLessEqual(nucleus["driver_boot_bytes"],
                             nucleus["driver_boot_capacity_bytes"])


class TestIpcClientWindow(unittest.TestCase):
    """Every block the syscall gate touches must fit its caller window."""

    def setUp(self):
        self.report_path = os.path.join(IMAGE_SUBDIR, "sys", "user", "ipc",
                                        "ipc.report.json")
        self.map_path = os.path.join(IMAGE_SUBDIR, "sys", "user", "ipc", "ipc.map")
        if not os.path.exists(self.report_path):
            self.fail("the client program has not been built")
        with open(self.report_path, encoding="utf-8") as handle:
            self.report = json.load(handle)
        self.syms = symbols(self.map_path)

    def test_every_marshalling_block_is_in_the_caller_window(self):
        for name, size in (("kos_ipc_raw_req", 4),
                           ("kos_ipc_call_block", 44),
                           ("kos_bind_block", 8),
                           ("kos_scratch", 16)):
            address = self.syms["_" + name]
            self.assertGreaterEqual(address, SYSCALL_WINDOW_BASE, name)
            self.assertLessEqual(address + size, SYSCALL_WINDOW_END, name)

    def test_the_manifest_pins_the_shared_scratch(self):
        scratch = self.report["scratch"]
        self.assertEqual(scratch["symbol"], "kos_scratch")
        self.assertEqual(scratch["size"], 16)
        self.assertEqual(self.report["entry"]["symbol"], "kos_entry")


class TestIpcCopyPathLayout(unittest.TestCase):
    """The probe's caller buffer, driver data and descriptor bounds."""

    def setUp(self):
        self.report_path = os.path.join(IMAGE_SUBDIR, "sys", "user", "ipccopy",
                                        "ipccopy.report.json")
        self.map_path = os.path.join(IMAGE_SUBDIR, "sys", "user", "ipccopy",
                                     "ipccopy.map")
        self.kernel_map = os.path.join(IMAGE_SUBDIR, "konaos.map")
        if not os.path.exists(self.report_path) or \
                not os.path.exists(self.kernel_map):
            self.fail("the ipc image has not been built")

    def test_probe_links_its_code_above_the_caller_buffer(self):
        with open(self.report_path, encoding="utf-8") as handle:
            report = json.load(handle)
        syms = symbols(self.map_path)
        # 0100h-02FFh is the 512-byte buffer the probe names as a caller
        # buffer: the image is loaded there, so its code starts above it
        # and the entry offset points into the code.
        self.assertEqual(syms["s__KOS_SDK_DATA"], 0x0300)
        self.assertEqual(syms["s__CODE"], 0x0360)
        self.assertGreaterEqual(report["header"]["entry_offset"], 0x0300 -
                                0x0100)
        self.assertGreater(syms["ipc_copy_entry"], 0x0360)
        self.assertLess(syms["_ipc_copy_entry"], syms["s__DATA"])
        end = SYSCALL_WINDOW_BASE + report["header"]["image_size"] + \
            report["header"]["bss_size"]
        self.assertLessEqual(end, SYSCALL_WINDOW_END,
                             "the probe ends at %04Xh" % end)
        print("ipc: probe image %d bytes + bss %d bytes ends at %04Xh, "
              "code base %04Xh"
              % (report["header"]["image_size"],
                 report["header"]["bss_size"], end, syms["s__CODE"]))

    def test_probe_uses_no_c_runtime(self):
        text = read(MAKEFILE)
        self.assertIn("ipccopy.c ipccopy_entry.asm", text)
        entry = read(os.path.join(CLIENT_DIR, "ipccopy_entry.asm"))
        self.assertIn("ipc_copy_entry::", entry)
        self.assertIn("jp\t_ipc_copy_entry", entry)

    def test_every_container_data_area_is_a_driver_io_area(self):
        for name in ("echo", "con", "ioc", "fat", "vfs", "irqx"):
            manifest = json.loads(read(os.path.join(DRIVER_MANIFESTS,
                                                    name + ".json")))
            roles = [segment["role"] for segment in manifest["segments"]]
            self.assertIn("hot", roles, name)
            self.assertIn("io", roles, name)
            self.assertIn("boot", roles, name)
            payload = [(segment.get("image_areas") or []) +
                       (segment.get("bss_areas") or [])
                       for segment in manifest["segments"]]
            hot = manifest["segments"][roles.index("hot")]
            self.assertEqual(hot["image_areas"], ["_CODE"], name)
            self.assertEqual(
                manifest["segments"][roles.index("io")]["bss_areas"],
                ["_DRIVER_IO"], name)
            for areas in payload:
                self.assertTrue(areas, name)

            # The packer reserves each io block inside 8000h-BFFFh and the
            # loader places the hot segment in 6000h-DFFFh; the plan is the
            # address table the replay pins the loader's own report to.
            report_path = os.path.join(MODULE_DIR,
                                       name + ".report.json")
            self.assertTrue(os.path.exists(report_path), report_path)
            with open(report_path, encoding="utf-8") as handle:
                report = json.load(handle)
            io = [segment for segment in report["segments"]
                  if segment["role"] == "io"]
            self.assertEqual(len(io), 1, name)
            self.assertLessEqual(io[0]["image_size"] +
                                 io[0]["bss_size"], 0x4000, name)



    def test_descriptor_window_covers_the_common_page(self):
        text = read(os.path.join(ROOT, 'kernel/ipc/ipc.c'))
        self.assertIn('(uint32_t)addr + length > 0x10000u', text)
        self.assertIn('addr < KOS_USER_BUFFER_BASE', text)
        self.assertIn('kos_driver_copy', text)

    def test_irqx_driver_arms_the_correction_profile(self):
        driver = read(os.path.join(CLIENT_DIR, "irqx.c"))
        header = read(os.path.join(CLIENT_DIR, "..", "include",
                                   "ipc_test.h"))
        self.assertIn("IPC_IRQX_TC_APERTURE", driver)
        self.assertIn("IRQX_COPY_BYTES", header)
        self.assertIn("IPC_FRAME_SLOW_IO", header)
        self.assertIn("IPC_CON_SLOW_BYTES", header)
        # The con driver's deliberate slow buffer lives in its own hot
        # segment (con_slow.c, a _HOT area), outside the 8000h-BFFFh
        # driver I/O window, exercising the general native copy path.
        slow = read(os.path.join(CLIENT_DIR, "con_slow.c"))
        self.assertIn("ipc_con_slow_buffer", slow)
        self.assertIn("--dataseg HOT", read(MAKEFILE))
        manifest = json.loads(read(os.path.join(DRIVER_MANIFESTS,
                                                "con.json")))
        hot = [segment for segment in manifest["segments"]
               if segment["role"] == "hot"][0]
        self.assertIn("_HOT", hot["bss_areas"])


class TestIpcSdkSurface(unittest.TestCase):
    def test_client_wrappers_are_declared(self):
        text = read(SDK_HEADER)
        for token in ("int bind(const char *path",
                      "int unbind(unsigned char handle)",
                      "int chdir(const char *path)",
                      "int getcwd(char *buffer",
                      "int list(const char *path",
                      "int call("):
            self.assertIn(token, text, token)
        # The raw gate stub is SDK-private: the public header does not
        # name it and kos_internal.h declares it.
        internal = read(SDK_INTERNAL)
        self.assertIn("int kos_ipc_raw_call(struct kos_ipc_call_req *req)",
                      internal)
        self.assertNotIn("kos_ipc_raw_call", text)

    def test_sdk_owns_the_gate_and_the_cache(self):
        text = read(SDK_SOURCE)
        # No lookup and no cache: a client binds a name and
        # the kernel resolves it, so the SDK holds only the marshalling
        # blocks.
        self.assertIn("kos_ipc_call_block", text)
        self.assertIn("kos_bind_block", text)
        self.assertNotIn("KOS_IPC_CACHE_ENTRIES", text)
        self.assertNotIn("kos_ipc_lookup", text)
        gate = read(SDK_GATE)
        self.assertIn("_kos_ipc_raw_call", gate)
        # The carry records a structural refusal, so an IPC status carried
        # in HL is never confused with -errno.
        self.assertIn("_exe_runtime_error", gate)
        self.assertIn("ipcgate.asm", read(EXE_MK))

    def test_container_manifests_are_driver_manifests(self):
        for name in ("echo", "con", "ioc", "fat", "vfs", "irqx"):
            path = os.path.join(DRIVER_MANIFESTS, "%s.json" % name)
            self.assertTrue(os.path.exists(path), path)
            manifest = json.loads(read(path))
            # A driver manifest carries no module type and no version
            # field: the packer validates the shape.
            self.assertNotIn("type", manifest, name)
            self.assertNotIn("abi", manifest, name)
            self.assertIn("ipc_%s_init" % name,
                          manifest["init"], name)
            for endpoint in manifest["endpoints"]:
                self.assertIn("dispatch", endpoint, name)
                self.assertEqual(endpoint["version"],
                                 IPC_ENDPOINT_VERSION, name)
            # The source manifest names its dependencies symbolically: a
            # protocol type, `TYPE:instance` or a raw `#class`, with a
            # trailing `?` for the optional one.  tools/systemgen.py
            # resolves every entry against the selected set and refuses a
            # name that is missing or ambiguous (tests/test_systemgen.py);
            # the packer then refuses a resolved set it cannot place.
            for dependency in manifest.get("depends") or []:
                self.assertRegex(dependency,
                                 r"^(#[0-9]+|[A-Z]+(:[0-9]+)?)\??$",
                                 "%s: %s" % (name, dependency))

    def test_the_system_file_carries_the_client_program(self):
        system = json.loads(read(SYSTEM_JSON))
        self.assertIn("sio", system["drivers"])
        self.assertIn("ipc.exe", system["store"])


if __name__ == "__main__":
    unittest.main()
