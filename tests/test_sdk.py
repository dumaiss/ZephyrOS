#!/usr/bin/env python3
"""User SDK acceptance tests.

The SDK is the only way a native EXE is built: `user/sdk/` provides crt0,
libkos and klibc, `user/sdk/exe.mk` provides the one-line `exe_program`
rule, and the public native ABI lives once in `abi/kos/`.  These tests pin
that contract:

* `libkos` is one object per source, exports only the SDK surface and
  contains no kernel code;
* `hello.exe` is packed from a manifest derived entirely from its link map
  (no hand-entered size), validates as a EXE v2 container, and pulls in
  neither the filesystem nor the diagnostic library members;
* every EXE program source compiles against the ABI and the SDK include
  root alone -- never a kernel header;
* the Z80 simulator executes the SDK startup path: `_splitargs` turns the
  kernel's raw command tail into argv with the documented quoting, and the
  `helloworld` image boots `hello.exe` as `/system/hello.exe` through the
  unmodified production launcher, prints the greeting and is re-executed
  after a clean exit 0.

The named native build artifacts are required prerequisites.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import ihx  # noqa: E402
import pack_image  # noqa: E402
import exepack  # noqa: E402
import exemanifest  # noqa: E402
from replay import ConsoleReplay  # noqa: E402
from cpu_fixture import flat_machine, flat_memory
from z80sim import Z80, read_symbols  # noqa: E402

RET = 0x1234
STACK = 0xFFFE
STEP_LIMIT = 20000000
LOAD_BASE = 0x0100
STACK_TOP = 0xE000
WINDOW_END = 0x2000

SDK_DIR = "user/sdk"
SDK_SRC = os.path.join(SDK_DIR, "src")
SDK_INCLUDE = os.path.join(SDK_DIR, "include")
EXE_MK = os.path.join(SDK_DIR, "exe.mk")
# The generic exe_program rule: the in-tree exe.mk is
# a thin wrapper that sets the in-tree roots and includes this file.
RULE_MK = os.path.join("mk", "kos.mk")

LIBKOS = os.path.join("build-mk2", "sys", "user", "sdk", "libkos.lib")
HELLO_OBJDIR = os.path.join("build-mk2", "sys", "user", "hello")
HELLO_JSON = os.path.join(HELLO_OBJDIR, "hello.json")
HELLO_MAP = os.path.join(HELLO_OBJDIR, "hello.map")
HELLO_EXE = os.path.join("build-mk2", "sys", "user", "hello.exe")

IMAGE_SUBDIR = "build-helloworld"
IMAGE_NAME = "konaos-helloworld.bin"
BOOT_PROGRAM = "/system/hello.exe"

# The include roots a EXE program may resolve a quoted include against: its
# own directory, the public ABI, the SDK, and the SDK rule's INCLUDES=.
PROGRAM_INCLUDE_ROOTS = (SDK_INCLUDE, "abi")

# Kernel/production include roots a program header must never resolve into.
KERNEL_INCLUDE_ROOTS = ("kernel", "drivers", "formats", "platform", "boot",
                        "config", "linker")


# What `hello` links: crt0, the shared runtime, the program, the console
# protocol client with its IPC gate, the argv members, and the
# printf/string helpers it actually calls.
HELLO_LIBRARY_MODULES = {
    "kos_crt0", "kos_runtime", "hello", "args", "console_proto", "ipc",
    "kos_gate", "kos_ipcgate", "nsgate", "kos_segstart", "printf",
    "kos_strlen", "utoa", "ultoa", "itoa", "ltoa", "kos_divmod",
}

# Kernel drivers a program must not link: the filesystem, the diagnostic
# and the exec wrappers are archive members that stay out unless called.
FORBIDDEN_HELLO_MODULES = ("fs", "fsgate", "diaggate", "exec", "console_io")


def _read(rel_or_abs):
    path = rel_or_abs
    if not os.path.isabs(path):
        path = os.path.join(ROOT, path)
    return Path(path).read_text()


def _symbols(rel_map):
    """Parse an sdldz80 map into {symbol: (address, module)}.

    The area symbols (`s__DATA`, `l__DATA`, `l__CODE`) carry no module
    name: they are the linker's own bounds, and the manifest is derived
    from them."""
    table = {}
    pattern = re.compile(r"^\s*([0-9A-Fa-f]{8})\s+(\S+)\s*(\S*)\s*$")
    for line in _read(rel_map).splitlines():
        match = pattern.match(line)
        if match is None:
            continue
        value, name, module = match.groups()
        if name.startswith("."):
            continue
        table[name] = (int(value, 16), module)
    return table


def _linked_modules(symbols):
    return {module for _address, module in symbols.values() if module}


def _ar_members(path):
    """Return the archive member names that carry an object (skip indexes).

    `sdar` stores names past the 16-byte header field in a `//` string
    table and refers to them as `/offset`, so those are resolved here."""
    data = Path(path).read_bytes()
    assert data[:8] == b"!<arch>\n", "%s is not an ar archive" % path
    names = []
    strings = ""
    pos = 8
    while pos + 60 <= len(data):
        header = data[pos:pos + 60]
        name = header[0:16].decode("ascii").strip()
        size = int(header[48:58].decode("ascii").strip())
        if name == "//":
            strings = data[pos + 60:pos + 60 + size].decode("ascii")
        elif name.startswith("/") and name[1:].isdigit():
            offset = int(name[1:])
            end = strings.index("\n", offset)
            names.append(strings[offset:end].rstrip("/"))
        elif name.endswith(".rel/"):
            names.append(name[:-1])
        pos += 60 + size + (size & 1)
    return names


def _rule_sources(variable, board="mk2"):
    """The source list of one ``:=`` assignment in user/sdk/exe.mk, a
    per-board list (``$(NAME.$(KOS_BOARD))``) expanded for `board` (the
    tree's build/ is the Zephyr-80 build)."""
    match = re.search(r"^%s[ \t]*:=[ \t]*((?:.*\\\n)*.*)"
                      % re.escape(variable), _read(EXE_MK), re.M)
    assert match is not None, "exe.mk defines no %s" % variable
    sources = []
    for word in match.group(1).replace("\\\n", " ").split():
        per_board = re.match(r"^\$\(([\w.]+)\.\$\(KOS_BOARD\)\)$", word)
        if per_board:
            sources += _rule_sources("%s.%s" % (per_board.group(1), board))
        else:
            sources.append(word)
    return sources


def _split_call_arguments(text, start):
    """Split the top-level arguments of the call whose body starts at
    `start` (just past the opening parenthesis)."""
    depth = 1
    args = [""]
    index = start
    while index < len(text):
        char = text[index]
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
            if depth == 0:
                break
        if char == "," and depth == 1:
            args.append("")
        elif char not in "\\\n":
            args[-1] += char
        index += 1
    return [arg.strip() for arg in args]


def _declared_programs():
    """Every declared EXE: (name, dir, sources, options).

    The declarations live in the top-level Makefile and in the
    sub-project fragments it includes (user/helloworld/Makefile)."""
    programs = []
    for name in ("Makefile", os.path.join("user", "helloworld", "Makefile")):
        text = _read(name)
        for match in re.finditer(r"\$\(eval \$\(call\s+exe_program,",
                                 text):
            args = _split_call_arguments(text, match.end())
            programs.append((args[0], args[1], args[2].split(), args[3:]))
    return programs




def _program_options(options, key):
    return [option[len(key) + 1:] for option in options
            if option.startswith(key + "=")]


def _far_sources(options):
    """Every far source of a program: the FAR1=..FAR4= lists,
    colon-separated like the rule's specs."""
    sources = []
    for n in ("1", "2", "3", "4"):
        for value in _program_options(options, "FAR" + n):
            sources += [source for source in value.split(":") if source]
    return sources


def _program_include_roots(options):
    roots = []
    for value in _program_options(options, "INCLUDES"):
        roots += value.split(":")
    return roots


def _program_files(directory, sources, extra):
    """The declared sources plus the program's own headers."""
    paths = [os.path.join(directory, name) for name in sources]
    for name in sorted(os.listdir(os.path.join(ROOT, directory))):
        if name.endswith(".h"):
            paths.append(os.path.join(directory, name))
    return paths


def _sdk_sources():
    paths = []
    for dirpath, _dirnames, filenames in os.walk(os.path.join(ROOT, SDK_SRC)):
        for filename in filenames:
            if filename.endswith((".c", ".asm")):
                paths.append(os.path.join(dirpath, filename))
    return sorted(paths)


def _quoted_includes(path):
    return re.findall(r'#\s*include\s+"([^"]+)"', _read(path))


class TestSdkLibrary(unittest.TestCase):
    """libkos is the whole user-space library, one member per source."""

    @classmethod
    def setUpClass(cls):
        path = os.path.join(ROOT, LIBKOS)
        if not os.path.exists(path):
            raise AssertionError("libkos has not been built")
        cls.members = _ar_members(path)

    def test_every_sdk_source_is_its_own_archive_member(self):
        sources = (_rule_sources("KOS_SDK_C_SRC")
                   + _rule_sources("KOS_SDK_ASM_SRC"))
        self.assertTrue(sources, "exe.mk lists no library sources")
        expected = sorted(os.path.splitext(os.path.basename(source))[0]
                          + ".rel" for source in sources)
        self.assertEqual(sorted(self.members), expected,
                         "libkos members do not match the SDK sources")
        # One member per source file, so an unused helper is never linked.
        self.assertEqual(len(self.members), len(set(self.members)))
        self.assertTrue(all(os.path.isfile(os.path.join(ROOT, SDK_SRC, source))
                            for source in sources))
        # Startup and runtime are linked explicitly rather than archived.
        self.assertNotIn("crt0.rel", self.members)
        self.assertNotIn("runtime.rel", self.members)

    def test_library_is_named_libkos_and_lives_under_the_sdk_build(self):
        self.assertTrue(LIBKOS.startswith(os.path.join("build-mk2", "sys", "user")))
        self.assertTrue(all(name.endswith(".rel") for name in self.members))

    def test_no_archive_member_is_kernel_code(self):
        for member in self.members:
            self.assertNotIn("kernel", member)
            self.assertFalse(member.startswith("vfs"),
                             "kernel object %s is in libkos" % member)

    def test_sdk_sources_include_only_the_abi_and_the_sdk(self):
        for path in _sdk_sources():
            rel = os.path.relpath(path, ROOT).replace(os.sep, "/")
            for include in _quoted_includes(path):
                self.assertNotIn("<", include, "%s: %s" % (rel, include))
                self.assertFalse(include.startswith("/"), rel)
                self.assertNotIn("..", include, rel)
                head = include.split("/")[0]
                self.assertNotIn(
                    head, KERNEL_INCLUDE_ROOTS,
                    "%s includes kernel header %s" % (rel, include))


class TestHelloExe(unittest.TestCase):
    """hello.exe is packed from the map, not from hand-entered numbers."""

    @classmethod
    def setUpClass(cls):
        for path in (HELLO_JSON, HELLO_MAP, HELLO_EXE):
            if not os.path.exists(os.path.join(ROOT, path)):
                raise AssertionError(
                    "%s has not been built; run make build/user/hello.exe"
                    % path)
        cls.manifest = exepack.load_manifest(os.path.join(ROOT, HELLO_JSON), board="mk2")
        cls.symbols = _symbols(HELLO_MAP)
        cls.image = Path(os.path.join(ROOT, HELLO_EXE)).read_bytes()

    def test_manifest_is_exactly_what_the_link_map_implies(self):
        derived = exemanifest.build_manifest(
            os.path.join(ROOT, HELLO_MAP), "hello.exe", "kos_entry", 256,
            "kos_scratch:16", stack_top=STACK_TOP)
        self.assertEqual(derived, self.manifest)

    def test_sizes_come_from_the_map(self):
        self.assertEqual(self.manifest["image_size"],
                         self.symbols["s__DATA"][0] - LOAD_BASE)
        self.assertEqual(self.manifest["bss_size"],
                         self.symbols["l__DATA"][0])
        # The image is the low data, the code and the program's
        # constants (_RCONST, after the code).
        self.assertEqual(self.manifest["image_size"],
                         self.symbols["l__KOS_SDK_DATA"][0] +
                         self.symbols["l__CODE"][0] +
                         self.symbols.get("l__RCONST", (0,))[0])

    def test_container_validates_and_enters_after_low_data(self):
        fields, geometry = exepack.validate_image(self.image, board="mk2")
        self.assertEqual(fields["entry_offset"], 0x5D)
        self.assertEqual(geometry["entry"], LOAD_BASE + 0x5D)
        self.assertEqual(geometry["image_size"], self.manifest["image_size"])
        self.assertEqual(geometry["stack_base"], STACK_TOP - 256)
        self.assertEqual(self.manifest["stack_size"], 256)

    def test_entry_symbol_is_crt0_not_entry_assembly(self):
        self.assertEqual(self.manifest["entry"], "kos_entry")
        self.assertEqual(self.symbols["kos_entry"],
                         (LOAD_BASE + 0x5D, "kos_crt0"))
        # A program never writes entry assembly: no .asm beside the demo.
        for name in os.listdir(os.path.join(ROOT, "user", "helloworld")):
            self.assertFalse(name.endswith(".asm"),
                             "the demo carries entry assembly: %s" % name)

    def test_scratch_stays_inside_the_syscall_window(self):
        scratch = self.manifest["scratch"]
        address = self.symbols[scratch["symbol"]][0]
        self.assertGreaterEqual(address, LOAD_BASE)
        self.assertLessEqual(address + scratch["size"], WINDOW_END)

    def test_hello_links_no_filesystem_or_diagnostic_member(self):
        modules = _linked_modules(self.symbols)
        self.assertEqual(modules, HELLO_LIBRARY_MODULES)
        for name in FORBIDDEN_HELLO_MODULES:
            self.assertNotIn(name, modules)
        for symbol in self.symbols:
            for prefix in ("_kos_fs_", "_kos_diag_", "_vfs_", "_kernel_"):
                self.assertFalse(
                    symbol.startswith(prefix),
                    "hello.exe links kernel/FS/diag symbol %s" % symbol)

    def test_no_exe_manifest_is_checked_in(self):
        """Every EXE manifest is generated, and so is the ROMFS store
        manifest: an image's store is described by its
        systems/<name>.json and nothing else."""
        checked_in = []
        for base in ("tests/target", "user/monitor", "user/helloworld"):
            for dirpath, _dirnames, filenames in os.walk(
                    os.path.join(ROOT, base)):
                for filename in filenames:
                    if filename.endswith(".json"):
                        checked_in.append(
                            os.path.join(dirpath, filename)
                            .replace(ROOT + os.sep, "").replace(os.sep, "/"))
        # tests/target/ipc/manifests/*.json are the synthetic driver
        # manifests (acceptance images only), not EXE manifests.
        checked_in = [path for path in checked_in
                      if not path.startswith(
                          "tests/target/ipc/manifests/")]
        self.assertEqual(checked_in, [])
        system = json.loads(_read("systems/helloworld.json"))
        self.assertIn("hello.exe", system["store"])


class TestSdkBoundary(unittest.TestCase):
    """A program sees the ABI and the SDK, and nothing else."""

    def test_every_program_is_declared_once_by_the_generic_rule(self):
        programs = _declared_programs()
        # `ipc` and `ipccopy` are the resident-driver acceptance client
        # and its caller-buffer probe: declared by the same generic rule,
        # but only the KOS_IPC_SELFTEST configuration builds them.  `ns`
        # and `nschild` are the namespace acceptance client and the child
        # it execs (KOS_NS_SELFTEST); `fs_selftest` and `fs_child` are the
        # filesystem outcome programs (KOS_FS_SELFTEST); `xmem_selftest`
        # and `xmem_child` are the extended-memory outcome programs
        # (KOS_XMEM_SELFTEST);
        # `exe2probe`, `exe2seg` and `exe2big` are the
        # EXE v2 loader-outcome programs the subsystem process selftest
        # runs; `fardemo` is the SDK far-code demo and
        # `xmem_far` the far-code outcome program;
        # `events` is the device-event acceptance program the
        # KOS_EVENTS_SELFTEST configuration builds;
        # `beat` is the device-event board check the production store
        # carries; `iobench` is the I/O bench the filesystem image's
        # store and a card copy carry;
        # `hwtest` is the production store's feature exerciser and the
        # runner of those outcome programs; `shell` is the native shell,
        # the store's boot program; `iomix`/`iomix_child` and `iostream`
        # are the console-order and stream outcome programs the filesystem
        # image's store carries (`tests/test_io_sim.py`); `readphase` is
        # the read-path measurement program the phase image's card carries
        # (`tests/test_readpath.py`); `vblank` and `sound` are the card
        # programs the production replays run (`tests/test_vblank.py`,
        # `tests/test_sound.py`); `gfxtest` is the graphics foundation
        # outcome program the production replays run
        # (`tests/test_gfx.py`); `krestest`, `kresread` and `kresload`
        # (the catalog cache and the stepwise loader) are the KRES
        # KonaOS edition outcome programs the production replays run
        # (`tests/test_kres_native.py`); `tui_test` is the TUI SDK
        # outcome program (`tests/test_tui.py`) and `tui_wide` the same
        # source built with TUI_GRID=128x35, `tui_putwide` its put_text
        # equivalence mode on that capacity; `textbench` is the
        # direct-text measurement program a card copy carries
        # (`tests/test_textbench.py`); `sndprobe` and `sndtest` are the
        # sound-series card programs the production replays run
        # (`tests/test_snd.py`), `sndpcm` libsnd's PCM player's
        # (`tests/test_snd_pcm.py`); `ztrkres` is the KRES-backed ZTR loader
        # exercised there; `readertest` and `readermap` are the reader
        # outcome programs (`tests/test_reader.py`); `mouse` is the mouse
        # outcome program (`tests/test_mouse.py`); `tui_mplaced` and
        # `tui_mdeclared` are the mouse probe placed
        # (`tests/test_exeplace.py`); `gfx_mouse` is the graphics
        # pointer example (`tests/test_gfx.py`); `joy` is the
        # game-controller outcome program (`tests/test_joy.py`); `serial`
        # is the serial-hold card program (`tests/test_serial.py`);
        # `persona` is the Mk2 personality probe
        # (`tests/test_mk2_personality.py`); `xobject` the Mk2
        # large-object probe, `xzone` the Mk2 data-zone probe and `zview`
        # the placed one; `zaccept` combines different zone widths and a
        # large object (`tests/test_mk2_programs.py`); `ezaccept` and
        # `ezlow` are the executable-zone acceptance programs
        # (`tests/test_exec_zones.py`).
        self.assertEqual(sorted(set(name for name, _d, _s, _o in programs)),
                         ["beat", "devtest", "events",
                          "exe2big", "exe2probe", "exe2seg", "exetest",
                          "ezaccept", "ezdyn", "ezlow", "far_data",
                          "fardemo", "fs_child", "fs_selftest",
                          "gfx_mouse", "gfxtest",
                          "hello",
                          "hwtest", "iobench", "iomix", "iomix_child",
                          "iostream", "ipc", "ipccopy", "joy",
                          "kresload", "kresread", "krestest", "monitor",
                          "mouse", "ns",
                          "nschild", "perf_printf", "perf_probe", "persona", "readermap", "readertest",
                          "readphase", "rt", "serial",
                          "shell", "sndpcm", "sndprobe", "sndtest", "sound",
                          "textbench", "timer",
                          "tui_core_probe", "tui_demo", "tui_dialog",
                          "tui_keys", "tui_mdeclared", "tui_mouse",
                          "tui_mplaced", "tui_mprobe", "tui_putwide", "tui_test",
                          "tui_wide",
                          "tui_widget_probe",
                          "vblank",
                          "xmem_child",
                          "xmem_far",
                          "xmem_selftest", "xobject", "xzone", "zaccept",
                          "ztrkres", "zview"])
        names = [name for name, _d, _s, _o in programs]
        self.assertEqual(len(names), len(set(names)))
        for name, directory, _sources, _options in programs:
            self.assertTrue(
                os.path.isdir(os.path.join(ROOT, directory)))

    def test_the_program_file_includes_the_umbrella_header(self):
        for name, directory, sources, options in _declared_programs():
            if _program_options(options, "NO_CRT0"):
                continue  # the raw-return child has no C startup at all
            path = os.path.join(ROOT, directory, sources[0])
            self.assertIn("kos.h", _quoted_includes(path),
                          "%s (%s) does not include kos.h"
                          % (name, sources[0]))

    def test_every_quoted_include_resolves_inside_the_sdk_boundary(self):
        # ZONES= puts the generated zones.h on the program's path (on the
        # board whose declaration has it).
        zoned = set(name for name, _d, _s, options in _declared_programs()
                    if _program_options(options, "ZONES"))
        for name, directory, sources, options in _declared_programs():
            extra = _program_include_roots(options)
            generated = {"zones.h"} if name in zoned else set()
            roots = [os.path.join(ROOT, directory)]
            roots += [os.path.join(ROOT, r) for r in PROGRAM_INCLUDE_ROOTS]
            roots += [os.path.join(ROOT, r) for r in extra]
            # The far-code sources (FAR1=..FAR4=) are
            # program sources too and see exactly the same include
            # surface.
            for source in _far_sources(options):
                if source not in sources:
                    sources = sources + [source]
            for path in _program_files(directory, sources, extra):
                for include in _quoted_includes(os.path.join(ROOT, path)):
                    if include in generated:
                        continue
                    found = [r for r in roots
                             if os.path.exists(os.path.join(r, include))]
                    self.assertTrue(
                        found, "%s: %s is not on a program include path"
                        % (path, include))
                    resolved = os.path.relpath(found[0], ROOT)
                    self.assertNotIn(
                        resolved.split(os.sep)[0], KERNEL_INCLUDE_ROOTS,
                        "%s reaches %s" % (path, resolved))

    def test_rule_compiles_with_the_abi_and_sdk_include_roots_only(self):
        rule = _read(RULE_MK)
        match = re.search(r"^EXE_CFLAGS\s*:=\s*(.+)$", rule, re.M)
        self.assertIsNotNone(match, "mk/kos.mk defines no EXE_CFLAGS")
        flags = match.group(1)
        self.assertIn("--nostdinc", flags)
        # The ABI root first, exactly as the OS tree has always compiled:
        # the in-tree wrapper supplies its values.
        self.assertIn("-I$(EXE_ABI_ROOT) -I$(KOS_INCLUDE)", flags)
        for root in KERNEL_INCLUDE_ROOTS:
            self.assertNotIn("-I %s" % root, flags,
                             "the program rule adds -I %s" % root)
        self.assertNotIn("konaos" + "/", rule)
        wrapper = _read(EXE_MK)
        self.assertIn("EXE_ABI_ROOT := abi", wrapper)
        self.assertIn("KOS_INCLUDE  := $(KOS_SDK_ROOT)/include", wrapper)
        self.assertIn("KOS_SDK_ROOT := user/sdk", wrapper)
        # ASM sources see the ABI only (the SDK's asm uses no C header).
        self.assertIn("EXE_ASFLAGS := -I$(EXE_ABI_ROOT)", rule)

    def test_the_one_no_crt0_program_is_the_caller_buffer_probe(self):
        no_crt0 = [name for name, _d, _s, options in _declared_programs()
                   if _program_options(options, "NO_CRT0")]
        # `ipccopy` is the caller-buffer probe, which links without the C
        # startup so that CODEBASE= can lift its code above the
        # 0100h-02FFh buffer it names as a caller buffer.
        self.assertEqual(sorted(no_crt0), ["ipccopy"])
        for name, _d, _s, options in _declared_programs():
            if _program_options(options, "NO_CRT0"):
                self.assertTrue(_program_options(options, "ENTRY"),
                                "%s owns an entry" % name)

    def test_far_programs_declare_their_sources_and_areas(self):
        programs = {name: (directory, sources, options)
                    for name, directory, sources, options in _declared_programs()}
        for name in ("fardemo", "xmem_far", "far_data"):
            directory, sources, options = programs[name]
            self.assertTrue(_program_options(options, "ZONES"), name)
            self.assertTrue(_program_options(options, "OVERLAYS"), name)
            self.assertTrue(_program_options(options, "PLACE"), name)
            self.assertFalse(_far_sources(options), name)
            for source in sources:
                self.assertTrue(os.path.isfile(os.path.join(ROOT, directory, source)))
                self.assertNotIn("#pragma bank", _read(os.path.join(directory, source)))
        self.assertTrue(_program_options(programs["far_data"][2], "DATASEGS"))
        self.assertTrue(_program_options(programs["far_data"][2], "BLOBS"))

    def test_the_moved_headers_have_one_owner(self):
        for name in ("types.h", "errno.h", "syscall.h", "fs.h", "process.h",
                     "diag.h"):
            self.assertTrue(os.path.isfile(
                os.path.join(ROOT, "abi", "kos", name)),
                "abi/kos/%s is missing" % name)
        for name in ("fs.h", "syscall.h"):
            for owner in ("drivers/include", "kernel/include",
                          "formats/include"):
                self.assertFalse(
                    os.path.isfile(os.path.join(ROOT, owner, name)),
                    "%s/%s mirrors a public ABI header" % (owner, name))

    def test_sdk_headers_are_the_only_user_headers(self):
        self.assertTrue(os.path.isfile(
            os.path.join(ROOT, SDK_INCLUDE, "kos.h")))
        for name in ("console.h", "fs.h", "process.h", "diag.h"):
            self.assertTrue(os.path.isfile(
                os.path.join(ROOT, SDK_INCLUDE, "kos", name)))


class TestZonesRule(unittest.TestCase):
    """The program rule's ZONES= option (mk/kos.mk): Mk2 only, and it
    hands the zones to the header, the placer and the manifest."""

    def make(self, board):
        tmp = tempfile.mkdtemp(prefix="koszonesrule-")
        with open(os.path.join(tmp, "Makefile"), "w") as handle:
            handle.write("KOS_SDK_ROOT := %s\nKOS_BOARD := %s\n"
                         "KOS_RULES := %s\nKOS_TOOLS := %s\n"
                         "include $(KOS_RULES)\n"
                         "$(eval $(call exe_program,zp,.,zp.c,"
                         "ZONES=story=2+3:work=5+1))\n"
                         % (tmp, board, os.path.join(ROOT, RULE_MK),
                            os.path.join(ROOT, "tools")))
        os.mkdir(os.path.join(tmp, "lib"))
        for name in ("zp.c", "lib/crt0.rel", "lib/libkos.lib"):
            open(os.path.join(tmp, name), "w").close()
        return subprocess.run(["make", "-n", "-C", tmp, "zp"],
                              capture_output=True, text=True)

    def test_zones_reaches_the_header_the_placer_and_the_manifest(self):
        result = self.make("mk2")
        self.assertEqual(result.returncode, 0, result.stderr)
        out = result.stdout
        self.assertIn("exepack.py zones 'story=2+3:work=5+1' "
                      "build/user/zp/zones.h", out)
        self.assertIn("-Ibuild/user/zp", out)
        self.assertIn("'--zones=story=2+3:work=5+1'", out)
        self.assertIn("--zones 'story=2+3:work=5+1'", out)


class TestProgramRuleSdkInputs(unittest.TestCase):
    """The program rule's SDK inputs (mk/kos.mk): a program object
    depends on every SDK header, kos/ included, and a linked library's
    declared pointer members reach the placer with their callers."""

    def tree(self, options):
        tmp = tempfile.mkdtemp(prefix="kossdkrule-")
        self.addCleanup(shutil.rmtree, tmp)
        with open(os.path.join(tmp, "Makefile"), "w") as handle:
            handle.write("KOS_SDK_ROOT := %s\nKOS_BOARD := mk2\n"
                         "KOS_RULES := %s\nKOS_TOOLS := %s\n"
                         "include $(KOS_RULES)\n"
                         "$(eval $(call exe_program,zp,.,zp.c,%s))\n"
                         % (tmp, os.path.join(ROOT, RULE_MK),
                            os.path.join(ROOT, "tools"), options))
        for name in ("lib", "include/kos", "include/abi/kos",
                     "build/user/zp"):
            os.makedirs(os.path.join(tmp, name))
        for name in ("zp.c", "lib/crt0.rel", "lib/libkos.lib",
                     "lib/libkres.lib", "include/kos.h",
                     "include/kos/kres.h", "include/abi/kos/abi.h",
                     "build/user/zp/zp.rel"):
            open(os.path.join(tmp, name), "w").close()
        # The object is newer than every input.
        os.utime(os.path.join(tmp, "build/user/zp/zp.rel"),
                 (2000000000, 2000000000))
        return tmp

    def make(self, tmp, target):
        return subprocess.run(["make", "-n", "-C", tmp, target],
                              capture_output=True, text=True)

    def test_a_program_object_rebuilds_when_a_kos_header_changes(self):
        tmp = self.tree("")
        result = self.make(tmp, "build/user/zp/zp.rel")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("zp.c -o build/user/zp/zp.rel", result.stdout)
        os.utime(os.path.join(tmp, "include/kos/kres.h"),
                 (2000000100, 2000000100))
        result = self.make(tmp, "build/user/zp/zp.rel")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("zp.c -o build/user/zp/zp.rel", result.stdout)

    def test_declared_members_reach_the_placer_with_their_callers(self):
        tmp = self.tree("LIBS=kres,ZONES=exec=4+2/code,OVERLAYS=vm@exec")
        result = self.make(tmp, "zp")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("'--declared=libkres.lib(kres_reader.rel)'",
                      result.stdout)
        self.assertIn("'--declared=libkres.lib(kres_catalog.rel@"
                      "kres_util.rel)'", result.stdout)
        self.assertIn("'--declared=libkres.lib(kres_xmem.rel@"
                      "kres_load.rel+kres_catalog.rel)'", result.stdout)


class TestMk2LayoutRule(unittest.TestCase):
    """The program rule's Zephyr-80 Mk2 layout options (mk/kos.mk):
    OVERLAYS=, DATASEGS=, PERMANENT=, PRIVATE= and STACK_TOP= reach zones.h, the
    placer and the manifest; the Zephyr-80 far layout is refused on Mk2
    naming its Mk2 spelling, and the Mk2 options are refused on
    Zephyr-80."""

    def make(self, board, options):
        tmp = tempfile.mkdtemp(prefix="koslayoutrule-")
        with open(os.path.join(tmp, "Makefile"), "w") as handle:
            handle.write("KOS_SDK_ROOT := %s\nKOS_BOARD := %s\n"
                         "KOS_RULES := %s\nKOS_TOOLS := %s\n"
                         "include $(KOS_RULES)\n"
                         "$(eval $(call exe_program,zp,.,zp.c vm.c,%s))\n"
                         % (tmp, board, os.path.join(ROOT, RULE_MK),
                            os.path.join(ROOT, "tools"), options))
        os.mkdir(os.path.join(tmp, "lib"))
        for name in ("zp.c", "vm.c", "a.bin", "b.bin", "lib/crt0.rel",
                     "lib/libkos.lib"):
            open(os.path.join(tmp, name), "w").close()
        return subprocess.run(["make", "-n", "-C", tmp, "zp"],
                              capture_output=True, text=True)

    def test_the_options_reach_the_header_the_placer_and_the_manifest(self):
        result = self.make("mk2", "ZONES=exec=4+2/code:story=6+1,"
                           "OVERLAYS=vm@exec,DATASEGS=lv@story,"
                           "PERMANENT=zp.c,STACK_TOP=0x8000,"
                           "PLACE=vm.c=vm")
        self.assertEqual(result.returncode, 0, result.stderr)
        out = result.stdout
        self.assertIn("exepack.py zones 'exec=4+2/code:story=6+1' "
                      "build/user/zp/zones.h --overlays 'vm@exec' "
                      "--datasegs 'lv@story'", out)
        self.assertRegex(out, r"exeplace.py link \S+ build/user/zp/place "
                         r"256 build/user/zp/zp.rel "
                         r"'build/user/zp/vm.rel=vm'\s+--board=mk2 "
                         r"'--zones=exec=4\+2/code:story=6\+1' "
                         r"'--overlays=vm@exec' '--datasegs=lv@story' "
                         r"--stack-top=0x8000")
        self.assertIn("--stack-top 0x8000", out)
        self.assertIn("--board mk2", out)

    def test_a_data_only_segment_reaches_zones_h_and_the_placer(self):
        result = self.make("mk2", "ZONES=exec=4+2/code:story=6+1,"
                           "OVERLAYS=vm@exec,DATASEGS=lv@story:zdyn@exec,"
                           "PLACE=vm.c=vm:zp.c=zdyn,STACK_TOP=0x8000")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--datasegs 'lv@story:zdyn@exec'", result.stdout)
        self.assertRegex(result.stdout, r"'build/user/zp/zp.rel=zdyn'.*"
                         r"'--datasegs=lv@story:zdyn@exec'")
        tmp = tempfile.mkdtemp(prefix="koszones-")
        self.addCleanup(shutil.rmtree, tmp)
        header = os.path.join(tmp, "zones.h")
        subprocess.run([sys.executable, os.path.join(ROOT, "tools",
                                                     "exepack.py"),
                        "zones", "exec=4+2/code:story=6+1", header,
                        "--overlays", "vm@exec", "--datasegs",
                        "lv@story:zdyn@exec"], check=True)
        with open(header) as handle:
            text = handle.read()
        self.assertRegex(text, r"#define SEG_VM\s+1u")
        self.assertRegex(text, r"#define SEG_ZDYN\s+2u")
        self.assertRegex(text, r"#define SEG_LV\s+3u")

    def test_private_sources_reach_the_placer(self):
        result = self.make("mk2", "ZONES=exec=4+2/code,OVERLAYS=vm@exec,"
                           "PLACE=vm.c=vm,PRIVATE=vm.c:src/zp.c")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("'--private=build/user/zp/vm.rel' "
                      "'--private=build/user/zp/zp.rel'", result.stdout)

    def test_an_unplaced_mk2_program_names_the_conventional_stack_top(self):
        result = self.make("mk2", "BLOBS=a.bin:b.bin")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--stack-top 0xE000", result.stdout)
        self.assertIn("--blobs blobs/a.bin:blobs/b.bin", result.stdout)
        self.assertNotIn("zp.seg.json", result.stdout)

    def test_the_zephyr_80_far_layout_names_its_mk2_spelling(self):
        cases = {
            "FAR1=vm.c": "zp: FAR1= is the Zephyr-80 far layout; on "
                         "Zephyr-80 Mk2 declare a CODE zone and a named "
                         "overlay: ZONES=exec=4+2/code OVERLAYS=far1@exec "
                         "PLACE=<source>=far1",
            "DATA2=vm.c": "zp: DATA2= is the Zephyr-80 far layout; on "
                          "Zephyr-80 Mk2 declare a DATA zone and a bound "
                          "DATA segment",
            "RESIDENT=vm.c": "zp: RESIDENT= is the Zephyr-80 layout; on "
                             "Zephyr-80 Mk2 write PERMANENT=vm.c",
        }
        for option, words in cases.items():
            result = self.make("mk2", option)
            self.assertNotEqual(result.returncode, 0, option)
            self.assertIn(words, result.stderr, option)



class TestSdkSplitterInSimulator(unittest.TestCase):
    """crt0's argv comes from `splitargs`; run the linked bytes.

    The program's own image is loaded into the application bank exactly as
    the loader places it, and the splitter is called the way crt0 calls it
    (HL = tail, DE = argv, capacity on the stack).  The cases are
    docs/exe-format.md section 5: whitespace, both quote forms, the two
    escapes, adjacent pieces, empty words, an unterminated quote and the
    stored-capacity cap.  This is the argv half of the startup contract;
    the end-to-end transport from the kernel is asserted by the exec
    acceptance replay (tests/test_fs_selftest_sim.py).
    """

    TAIL = 0x1200
    ARGV = 0x1280
    BLOCK = 0x1300  # a startup block staged inside the program's bank
    CAPACITY = 16

    @classmethod
    def setUpClass(cls):
        if not os.path.exists(os.path.join(ROOT, HELLO_JSON)):
            raise AssertionError("hello.exe has not been built")
        manifest = exepack.load_manifest(os.path.join(ROOT, HELLO_JSON), board="mk2")
        ihx_path = os.path.join(ROOT, HELLO_OBJDIR, manifest["input"])
        cls.image = ihx.parse_ihx(Path(ihx_path).read_text())
        cls.manifest = manifest
        cls.symbols = read_symbols(os.path.join(ROOT, HELLO_MAP))

    def split(self, tail):
        z = flat_machine(bytes([0xFF]) * 0x10000)
        bank = flat_memory(z)
        for address, byte in self.image.items():
            bank[address] = byte
        raw = tail.encode("ascii")
        bank[self.TAIL:self.TAIL + len(raw)] = raw
        bank[self.TAIL + len(raw)] = 0
        bank[self.ARGV:self.ARGV + 2 * self.CAPACITY] = b"\x00" * 32
        z.sp = STACK
        z.hl = self.TAIL
        z.de = self.ARGV
        z.push16(self.CAPACITY)
        z.push16(RET)
        z.pc = self.symbols["_splitargs"]
        for _ in range(200000):
            z.step()
            if z.pc == RET:
                break
        else:
            raise AssertionError("_splitargs did not return")
        argc = z.de
        words = []
        for index in range(min(argc, self.CAPACITY)):
            pointer = (bank[self.ARGV + 2 * index]
                       | (bank[self.ARGV + 2 * index + 1] << 8))
            chars = []
            while bank[pointer] != 0:
                chars.append(chr(bank[pointer]))
                pointer += 1
            words.append("".join(chars))
        return argc, words

    def test_whitespace_separates_words(self):
        self.assertEqual(self.split(""), (0, []))
        self.assertEqual(self.split("one"), (1, ["one"]))
        self.assertEqual(self.split("  spaced   out  "), (2, ["spaced", "out"]))
        self.assertEqual(self.split("a\tb  c"), (3, ["a", "b", "c"]))

    def test_double_quotes_group_join_and_escape(self):
        self.assertEqual(self.split('two words "a b" tail'),
                         (4, ["two", "words", "a b", "tail"]))
        self.assertEqual(self.split('a b "c d" e '),
                         (4, ["a", "b", "c d", "e"]))
        # Adjacent pieces join into one word; only \" and \\ escape.
        self.assertEqual(self.split('ab"c d"e'), (1, ["abc de"]))
        self.assertEqual(self.split(r'a "b\"c" d'), (3, ["a", 'b"c', "d"]))
        self.assertEqual(self.split(r'a "b\\c" d'), (3, ["a", "b\\c", "d"]))
        self.assertEqual(self.split(r'a "b\qc" d'), (3, ["a", "b\\qc", "d"]))

    def test_single_quotes_are_literal(self):
        self.assertEqual(self.split("a 'b c' d"), (3, ["a", "b c", "d"]))
        self.assertEqual(self.split("'a\"b\\c'"), (1, ['a"b\\c']))
        self.assertEqual(self.split("a'b'c"), (1, ["abc"]))

    def test_backslash_escapes_outside_quotes(self):
        self.assertEqual(self.split(r"a\ b"), (1, ["a b"]))
        self.assertEqual(self.split(r"a\"b"), (1, ['a"b']))
        self.assertEqual(self.split(r"a\\b"), (1, ["a\\b"]))
        self.assertEqual(self.split("trailing\\"), (1, ["trailing\\"]))

    def test_empty_words_and_an_unterminated_quote(self):
        self.assertEqual(self.split("''"), (1, [""]))
        self.assertEqual(self.split('""'), (1, [""]))
        self.assertEqual(self.split("a '' b"), (3, ["a", "", "b"]))
        self.assertEqual(self.split("a \"\" b"), (3, ["a", "", "b"]))
        self.assertEqual(self.split("''\"\""), (1, [""]))
        self.assertEqual(self.split('a "b c'), (2, ["a", "b c"]))
        self.assertEqual(self.split("a 'b c"), (2, ["a", "b c"]))

    def machine(self):
        """A CPU with the linked program image in application bank 1."""
        z = flat_machine(bytes([0xFF]) * 0x10000)
        bank = flat_memory(z)
        for address, byte in self.image.items():
            bank[address] = byte
        z.sp = STACK
        return z, bank

    def startup_block(self, bank, tail):
        """Write a startup block v1 into the program's bank."""
        raw = tail.encode("ascii")
        bank[self.BLOCK] = 1
        bank[self.BLOCK + 1] = len(raw)
        bank[self.BLOCK + 2:self.BLOCK + 2 + len(raw)] = raw
        bank[self.BLOCK + 2 + len(raw)] = 0

    def test_crt0_splits_the_tail_into_main_argv(self):
        """Run crt0 itself: it must hand main() the copied words.

        Stopping at `_main` reads exactly what crt0 passes (HL = argc,
        DE = argv) before the program's own syscalls can invalidate the
        kernel's page-zero block."""
        z, bank = self.machine()
        self.startup_block(bank, 'one "two words" three')
        z.hl = self.BLOCK
        z.push16(RET)
        z.pc = self.symbols["kos_entry"]
        for _ in range(200000):
            z.step()
            if z.pc == self.symbols["_main"]:
                break
        else:
            raise AssertionError("crt0 did not reach main")
        argc, argv = z.hl, z.de
        self.assertEqual(argc, 3)
        # The words live in the program's own data, not in the startup
        # block: the kernel resets page zero on the first syscall.
        self.assertNotEqual(argv, self.BLOCK + 2)
        image_end = LOAD_BASE + self.manifest["image_size"]
        words = []
        for index in range(argc):
            pointer = argv + 2 * index
            self.assertGreaterEqual(pointer, image_end)
            while bank[pointer] != 0:
                pointer += 1
        for index in range(argc):
            address = bank[argv + 2 * index] | (bank[argv + 2 * index + 1] << 8)
            word = []
            while bank[address] != 0:
                word.append(chr(bank[address]))
                address += 1
            words.append("".join(word))
        self.assertEqual(words, ["one", "two words", "three"])

    def test_crt0_gives_an_empty_command_line_for_a_bad_block(self):
        for version, length in ((0x02, 3), (0x01, 126)):
            z, bank = self.machine()
            self.startup_block(bank, "one")
            bank[self.BLOCK] = version
            bank[self.BLOCK + 1] = length
            z.hl = self.BLOCK
            z.push16(RET)
            z.pc = self.symbols["kos_entry"]
            for _ in range(200000):
                z.step()
                if z.pc == self.symbols["_main"]:
                    break
            else:
                raise AssertionError("crt0 did not reach main")
            self.assertEqual(z.hl, 0, "version/length %02X/%d must be empty"
                             % (version, length))

    def test_argc_is_counted_beyond_the_stored_capacity(self):
        tail = " ".join("w%d" % i for i in range(20))
        argc, words = self.split(tail)
        self.assertEqual(argc, 20)
        self.assertEqual(words, ["w%d" % i for i in range(self.CAPACITY)])


class TestHelloWorldImage(ConsoleReplay, unittest.TestCase):
    """Boot the helloworld image: a user program needs no kernel change."""

    IMAGE_SUBDIR = IMAGE_SUBDIR
    IMAGE_NAME = IMAGE_NAME
    GREETING = "Hello, KonaOS!"
    REPORT = "boot: /system/hello.exe exit 0"
    MONITOR = "KonaOS native monitor"
    CONSOLE_BOUND = "console: driver OK"

    @classmethod
    def setUpClass(cls):
        cls.replay = cls.open(IMAGE_SUBDIR, IMAGE_NAME)
        cls.z = cls.replay.make_cpu()
        cls.replay.start_kernel(cls.z)
        # The demo is the boot program: it prints the greeting once, the
        # launcher reports its exit, and the monitor has the machine.
        cls.replay.run_until_count(cls.z, cls.REPORT, 1)
        cls.replay.run_to(cls.z, "Z80> ")
        cls.serial = bytes(cls.z.sio_tx)
        cls.transcript = cls.replay.trace(cls.z)

    def test_kernel_carries_the_demo_as_its_boot_program(self):
        self.assertIn(BOOT_PROGRAM.encode("ascii"), self.replay.image)
        # The generated setting, not the kernel, names it: the image
        # carries the string this System's boot header was written with.
        with open(os.path.join(ROOT, IMAGE_SUBDIR, "boot_program.h"),
                  encoding="utf-8") as handle:
            header = handle.read()
        self.assertIn('#define KOS_BOOT_PROGRAM "%s"\n' % BOOT_PROGRAM,
                      header)
        # The monitor is the fallback the policy names, not the boot
        # program.
        self.assertIn("#define KOS_BOOT_AFTER_MONITOR 1\n", header)

    def test_demo_prints_the_greeting_on_the_bound_console(self):
        self.assertIn(self.CONSOLE_BOUND, self.transcript)
        self.assertIn(self.GREETING, self.transcript)

    def test_demo_exits_zero_and_the_monitor_follows(self):
        out = self.transcript.replace("\n", "")
        self.assertIn(self.GREETING + self.REPORT, out)
        self.assertEqual(out.count(self.GREETING), 1,
                         "the demo ran more than once")
        self.assertEqual(out.count(self.REPORT), 1)
        self.assertNotIn("fail", self.transcript.lower())
        # The image is an acceptance build: one run, then the monitor.
        self.assertIn(self.MONITOR, out)

    def test_early_console_still_reports_the_machine(self):
        self.assertIn(b"kernel entry: OK", self.serial)
        self.assertIn(b"KonaOS 0.0", self.serial)


if __name__ == "__main__":
    unittest.main()
