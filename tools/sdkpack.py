#!/usr/bin/env python3
"""Assemble the standalone KonaOS SDK tree.

`make sdk` runs this tool; it lays out

    build-mk2/sys/kos-sdk-<version>-mk2/
      VERSION          "<version> abi <n>", n = EXE_MK2_ABI_VERSION
      include/         kos.h, tui.h, kos/*.h, klibc/*.h, and every abi/kos/
                       header they include (copied with their include
                       paths: "kos/…" and "klibc/…" resolve inside the
                       tree, the ABI copies under include/abi/kos/*.h)
      lib/             libkos.lib (the runtime object folded in), libtui.lib,
                       libtui_128x35.lib, libtui_widgets.lib, libgfx.lib,
                       crt0.rel
      tools/           exepack.py, exemanifest.py, exeplace.py, ihx.py,
                       kimg.py, kimglz.py (LZ scene payloads), exerun.py (make run), pcmconv.py (KonaOS
                       PCM, libsnd's snd_pcm_*); kres, the KRES
                       container tool, an executable for the build host
      mk/kos.mk        the standalone build rules
      mk/board.mk      the CPU board the libraries are built for
                       (KOS_BOARD): every program is packed for it
      template/        Makefile + hello.c
      examples/        hello, fardemo (__banked), files (open/read/list),
                       fardata (bound DATA and independent CODE views),
                       tui_demo, tui_keys, tui_dialog, tui_mouse, gfx_mouse
      docs/            sdk.md, tui.md, exe-format.md

Nothing in the tree names a path outside it: every copied file is checked
(the docs are the tree's documentation and describe the OS tree too, so
they are exempt), and the header closure is proved complete by resolving
every quoted include the way SDCC will.

Usage:
    sdkpack.py --version V [--board mk2] --libkos FILE --libtui FILE
               --libtui-wide FILE --libtui-widgets FILE --libgfx FILE
               --libkres FILE --crt0 FILE --kres FILE [--root DIR]
               [--out DIR] [--tar FILE]

With --tar the tree is also written as a .tar.gz with pinned metadata
(member order, mtimes, ownership), so the same tree always packs to the
same bytes.
"""

import argparse
import gzip
import posixpath
import re
import shutil
import sys
import tarfile
from pathlib import Path

BOARDS = ("mk2",)
TOOL_FILES = ("exepack.py", "exemanifest.py", "exeplace.py", "ihx.py", "kimg.py", "kimglz.py",
              "exerun.py", "pcmconv.py")
DOC_FILES = ("sdk.md", "tui.md", "exe-format.md")
SDK_INCLUDE = "user/sdk/include"
SDK_TEMPLATE = "user/sdk/template"
SDK_EXAMPLES = "user/sdk/examples"
ABI_ROOT = "abi"

# Tokens a copied file may not name: the SDK must stand alone.
FORBIDDEN = ("abi/", "user/sdk")

INCLUDE_RE = re.compile(r'#\s*include\s+"([^"]+)"')
ABI_RE = re.compile(r"^\s*#define\s+EXE_MK2_ABI_VERSION\s+(\d+)\s*u?\s*$", re.M)


class PackError(Exception):
    """Standalone SDK admission refusal with ordinary Exception message lifetime."""
    pass


def abi_version(header_text):
    """Return EXE_MK2_ABI_VERSION parsed from borrowed format-header text.

    Raise PackError if the decimal #define pattern is absent; first match wins.
    No file access or input mutation."""
    match = ABI_RE.search(header_text)
    if match is None:
        raise PackError("formats/include/exe.h defines no EXE_MK2_ABI_VERSION")
    return int(match.group(1))


def sdk_headers(root):
    """Return ordered (relative destination,source Path) SDK header pairs.

    root is a repository Path. Three top-level headers precede lexically sorted
    kos and klibc glob results. This enumerates paths, not file contents; missing
    fixed paths are checked by build_tree."""
    base = root / SDK_INCLUDE
    copies = [("include/kos.h", base / "kos.h"),
              ("include/tui.h", base / "tui.h"),
              ("include/tui_widgets.h", base / "tui_widgets.h")]
    for path in sorted((base / "kos").glob("*.h")):
        copies.append(("include/kos/%s" % path.name, path))
    for path in sorted((base / "klibc").glob("*.h")):
        copies.append(("include/klibc/%s" % path.name, path))
    return copies


def abi_headers(root, headers):
    """Return transitively required ABI destination/source pairs for SDK headers.

    Args:
        root: Repository Path containing ABI and SDK include trees.
        headers: Borrowed (destination,source Path) header pairs.
    Returns:
        dict: ABI headers reached by quoted-include traversal.
    Raises:
        PackError: A quoted include resolves nowhere among enumerated sources.
        OSError: A traversed source cannot be read.

    Resolve relative-to-includer, then ABI root, then SDK root. Only quoted
    includes are scanned; preprocessor conditions are not evaluated. A visited
    destination set terminates cycles. Inputs are unchanged; reads only.

    Algorithm:
        Build destination-source universe, then traverse quoted includes with a
        visited destination set. Resolve includer-relative before ABI then SDK
        roots; accumulate only ABI destinations, preserving shallow source Paths."""
    # Phase 1: Enumerate destination/source universe before dependency traversal.
    sources = dict(headers)
    for path in sorted((root / ABI_ROOT / "kos").glob("*.h")):
        sources["include/%s/kos/%s" % (ABI_ROOT, path.name)] = path

    def resolve(dest, include):
        """Return the first known destination for include relative to dest.

        Reads captured sources; tries includer directory, ABI include root then
        SDK include root. Raises PackError when none matches; no filesystem access
        or mutation beyond the enclosing traversal."""
        candidates = (
            posixpath.normpath(posixpath.join(posixpath.dirname(dest),
                                              include)),
            posixpath.join("include", ABI_ROOT, include),
            posixpath.join("include", include),
        )
        for candidate in candidates:
            if candidate in sources:
                return candidate
        raise PackError('%s: #include "%s" resolves nowhere inside the SDK'
                        % (dest, include))

    # Phase 2: Traverse quoted include closure, terminating cycles with seen set.
    abi = {}
    pending = list(headers)
    seen = set()
    while pending:
        dest, source = pending.pop()
        if dest in seen:
            continue
        seen.add(dest)
        for include in INCLUDE_RE.findall(source.read_text()):
            target = resolve(dest, include)
            if target.startswith("include/%s/" % ABI_ROOT):
                abi[target] = sources[target]
            if target not in seen:
                pending.append((target, sources[target]))
    return abi


# The packed files that are host executables (mode 755 in the tree and
# the archive; everything else is 644).
EXECUTABLES = ("tools/kres",)


def tree_files(root, headers, abi, libkos, libtui, libtui_wide,
               libtui_widgets, libgfx, libkres, libsnd, crt0, kres):
    """Return ordered SDK (destination,source) pairs without copying files.

    root is a repository Path; headers is the SDK pair list and abi is the ABI
    destination map. libkos/libtui/libtui_wide/libtui_widgets/libgfx/libkres/
    libsnd/crt0/kres are caller-supplied built file paths. Paths are wrapped as
    Path objects, not validated. Includes fixed tool/template/example/doc lists;
    input containers remain unchanged. See docs/development.md for SDK setup."""
    files = []
    files += headers
    files += sorted(abi.items())
    files += [
        ("lib/libkos.lib", Path(libkos)),
        ("lib/libtui.lib", Path(libtui)),
        ("lib/libtui_128x35.lib", Path(libtui_wide)),
        ("lib/libtui_widgets.lib", Path(libtui_widgets)),
        ("lib/libgfx.lib", Path(libgfx)),
        ("lib/libkres.lib", Path(libkres)),
        ("lib/libsnd.lib", Path(libsnd)),
        ("lib/crt0.rel", Path(crt0)),
        ("mk/kos.mk", root / "mk" / "kos.mk"),
    ]
    files += [("tools/%s" % name, root / "tools" / name)
              for name in TOOL_FILES]
    files += [("tools/kres", Path(kres))]
    files += [("template/%s" % name, root / SDK_TEMPLATE / name)
              for name in ("Makefile", "hello.c")]
    files += [("examples/%s" % name, root / SDK_EXAMPLES / name)
              for name in ("Makefile", "hello.c", "fardemo.c",
                           "fardemo_far.c", "files.c", "fardata.c",
                           "fardata_far.c", "levels.c", "tui_demo.c",
                           "tui_keys.c", "tui_dialog.c", "tui_mouse.c",
                           "gfx_mouse.c")]
    files += [("docs/%s" % name, root / "docs" / name)
              for name in DOC_FILES]
    return files


def board_mk(board):
    """Return makefile text setting KOS_BOARD to board, without validating it."""
    return ("# The CPU board this SDK's libraries are built for: mk/kos.mk\n"
            "# compiles and packs every program for it.\n"
            "KOS_BOARD := %s\n" % board)


def build_tree(root, out, version, libkos, libtui, libtui_wide,
               libtui_widgets, libgfx, libkres, libsnd, crt0, kres,
               board="mk2"):
    """Validate inputs, replace out and populate a standalone SDK tree.

    Args:
        root: Repository root path.
        out: Destination tree; an existing tree is recursively deleted.
        version: Text written to VERSION with parsed native ABI number.
        libkos: Built base SDK archive path.
        libtui: Default-grid TUI archive path.
        libtui_wide: Wide-grid TUI archive path.
        libtui_widgets: Widgets archive path.
        libgfx: Graphics archive path.
        libkres: Resource archive path.
        libsnd: Sound archive path.
        crt0: Native startup object path.
        kres: Host KRES executable path.
        board: Supported board name, default mk2.
    Returns:
        list[str]: VERSION, board makefile and copied destinations in source-list order.
    Raises:
        PackError: Unsupported board, missing input/include closure, or copied
            non-doc content containing a forbidden tree dependency.
        OSError: Reads, removal, creation, copy or chmod fails.
        UnicodeEncodeError: root cannot be encoded as ASCII during token checks.
    Side effects:
        Deletes existing out only after all listed inputs pass existence checks;
        writes files, copies contents and applies 755 to tools/kres, 644 to others.
    Algorithm:
        Validate required built inputs and derive ABI/header closure. Enumerate
        and check every copy source before deleting the destination. Create
        metadata and copy files in declared order, then inspect non-doc bytes for
        forbidden paths. Failure after deletion leaves a partial/rejected tree;
        there is no staging directory, transactional publication or rollback.

    Documentation copies are exempt from forbidden-token checks and can link
    checkout-only references; this routine does not bundle all practical guides."""
    # Phase 1: Validate board, built files and transitive quoted-header closure.
    if board not in BOARDS:
        raise PackError("unknown board %r" % board)
    root = Path(root)
    out = Path(out)
    for path in (root / "formats/include/exe.h", Path(libkos), Path(libtui),
                 Path(libtui_wide), Path(libtui_widgets), Path(libgfx),
                 Path(libkres), Path(libsnd), Path(crt0), Path(kres)):
        if not path.is_file():
            raise PackError("%s is missing" % path)
    abi = abi_version((root / "formats/include/exe.h").read_text())
    headers = sdk_headers(root)
    files = tree_files(root, headers, abi_headers(root, headers), libkos,
                       libtui, libtui_wide, libtui_widgets, libgfx, libkres,
                       libsnd, crt0, kres)
    for _dest, source in files:
        if not Path(source).is_file():
            raise PackError("%s is missing" % source)

    # Phase 2: Replace the destination only after every copy source exists.
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / "VERSION").write_text("%s abi %d\n" % (version, abi))
    (out / "mk").mkdir()
    (out / "mk" / "board.mk").write_text(board_mk(board))
    # Phase 3: Copy in declared order and set packaged executable/file modes.
    for dest, source in files:
        target = out / dest
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        target.chmod(0o755 if dest in EXECUTABLES else 0o644)

    # Phase 4: Reject external dependencies after copying; no rollback is provided.
    for dest, _source in files:
        if dest.startswith("docs/"):
            continue
        data = (out / dest).read_bytes()
        for token in FORBIDDEN + (str(root),):
            if token.encode("ascii") in data:
                raise PackError("%s names %r; the SDK must stand alone"
                                % (dest, token))
    return ["VERSION", "mk/board.mk"] + [dest for dest, _source in files]


def walk_tree(tree, prefix=""):
    """Yield (Path,relative_name) for tree entries in lexical preorder.

    prefix defaults empty and is prepended with POSIX separators. Directories
    are yielded before descendants; tree itself is not yielded. Filesystem errors
    propagate during iteration. Caller retains tree ownership; no writes occur."""
    for path in sorted(Path(tree).iterdir(), key=lambda entry: entry.name):
        name = posixpath.join(prefix, path.name) if prefix else path.name
        yield path, name
        if path.is_dir():
            yield from walk_tree(path, name)


def pack_tar(tree, tarball):
    """Write tree to tarball as reproducible gzip/tar, retaining tree basename.

    Args are filesystem paths. Member order uses walk_tree; timestamps, owner
    IDs/names and gzip filename/time are fixed. Directory or owner-executable
    entries get mode 755, others 644. Files are read in contexts. OSError/tar
    errors propagate; the output is opened/truncated first and can remain partial.
    Parent directories are not created and no rollback occurs.

    Algorithm:
        Open/truncate output then gzip/tar contexts. Walk lexical preorder,
        normalize metadata and stream each non-directory input under a context.
        Close nested streams on error; partial tarball remains."""
    # Phase 1: Establish nested output/gzip/tar lifetimes before member traversal.
    with open(tarball, "wb") as raw:
        gz = gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0)
        with gz, tarfile.open(fileobj=gz, mode="w") as tar:
            # Phase 2: Normalize metadata and stream each ordered member context.
            for path, name in walk_tree(tree, Path(tree).name):
                info = tar.gettarinfo(str(path), arcname=name)
                info.mtime = 0
                info.uid = info.gid = 0
                info.uname = info.gname = ""
                info.mode = 0o755 if info.isdir() or \
                    (path.stat().st_mode & 0o100) else 0o644
                if info.isdir():
                    tar.addfile(info)
                else:
                    with open(path, "rb") as source:
                        tar.addfile(info, source)


def main(argv):
    """Build SDK and optional tar from argv without program name; return status.

    Argparse exits 2 on invalid/missing options. Return 1 with stderr for
    PackError/OSError; otherwise print destinations and return 0. Without --out,
    use root/build/kos-sdk-VERSION (the Makefile supplies its selected build path).
    Build-tree/tar side effects and partial publication remain as their contracts
    state; unexpected encoding/type errors propagate."""
    parser = argparse.ArgumentParser(prog="sdkpack.py")
    parser.add_argument("--version", required=True)
    parser.add_argument("--board", default="mk2", choices=BOARDS,
                        help="the CPU board the libraries are built for")
    parser.add_argument("--libkos", required=True)
    parser.add_argument("--libtui", required=True)
    parser.add_argument("--libtui-wide", required=True,
                        help="libtui built for 128 x 35 (TUI_GRID=128x35)")
    parser.add_argument("--libtui-widgets", required=True)
    parser.add_argument("--libgfx", required=True)
    parser.add_argument("--libkres", required=True)
    parser.add_argument("--libsnd", required=True)
    parser.add_argument("--crt0", required=True)
    parser.add_argument("--kres", required=True,
                        help="the host kres tool (make kres-host)")
    parser.add_argument("--root", default=None,
                        help="the repository root (default: this tool's)")
    parser.add_argument("--out", default=None,
                        help="the tree to write (default: "
                             "<root>/build/kos-sdk-<version>)")
    parser.add_argument("--tar", default=None,
                        help="also write the tree to this .tar.gz")
    args = parser.parse_args(argv)
    root = Path(args.root).resolve() if args.root else \
        Path(__file__).resolve().parent.parent
    out = Path(args.out) if args.out else \
        root / "build" / ("kos-sdk-%s" % args.version)
    try:
        dests = build_tree(root, out, args.version, args.libkos,
                           args.libtui, args.libtui_wide,
                           args.libtui_widgets, args.libgfx, args.libkres,
                           args.libsnd, args.crt0, args.kres,
                           args.board)
        if args.tar:
            pack_tar(out, args.tar)
    except (PackError, OSError) as exc:
        print("sdkpack: %s" % exc, file=sys.stderr)
        return 1
    print("sdkpack: %s (%d files)"
          % (out, len(dests)))
    if args.tar:
        print("sdkpack: %s" % args.tar)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
