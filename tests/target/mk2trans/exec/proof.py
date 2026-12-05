#!/usr/bin/env python3
"""Write build-mk2trans/exec/proof.json: the T-states, masked spans and stack
use of the production view and activation operations
(kernel/memory/mk2/view_ops.asm) and the SDK's Mk2 veneer engine and
banked-call adapter (user/sdk/src/mk2/vcall.asm, bcall.asm), the owner's
R1 limits beside them, the byte ledger and the source and image hashes
(test-only; `make mk2trans`).

Every cost is measured on the simulator from the instruction that makes
the call (RST 28h, CALL) to the next one; masked = T executed with IFF1
clear; stack = program-stack bytes below the starting SP.
"""

import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import xpsim  # noqa: E402
from xpsim import (OP_CLOSE, OP_ENTER, OP_LEAVE, OP_OPEN,  # noqa: E402
                   OP_REPLACE)

ROOT = xpsim.ROOT

# The owner's R1 budget for the executable operations: row -> (total
# limit, masked limit or None).
R1 = {
    "exec.enter.first": (1200, 1130),
    "exec.enter.nested.over_other": (1250, 1180),
    "exec.enter.nested.same_top": (1250, 1180),
    "exec.leave.to_below": (1300, 1230),
    "exec.leave.to_own": (1300, 1230),
    "exec.enter.refused.stale": (1650, None),
    "exec.enter.refused.handler": (1650, None),
    "exec.enter.refused.pool_full": (1650, None),
    "exec.leave.refused.not_top": (1650, None),
    "exec.leave.refused.stale": (1650, None),
    "exec.leave.refused.handler": (1650, None),
    "veneer.ordinary.cached": (3300, 2400),
    "veneer.banked.cached": (2850, 2400),
}


def measure(P, prepare, **boot):
    z = P.boot(**boot)
    done = prepare(z)
    t0, sp0 = z.tstates, z.sp
    masked = 0
    rst28 = rst30 = 0
    low = sp0
    while not done(z):
        before = z.tstates
        iff = z.iff1
        if xpsim.hardware(z)[16] & 1:
            rst28 += z.pc == 0x0028
            rst30 += z.pc == 0x0030
        z.step()
        if not iff:
            masked += z.tstates - before
        if z.sp < 0x4000:
            low = min(low, z.sp)
    return {"t": z.tstates - t0, "masked_t": masked, "rst28": rst28,
            "rst30": rst30, "stack_bytes": sp0 - low}


def rows(P):
    out = {}
    v = lambda seg: P.views[seg]
    frag = lambda name, **r: (lambda z: P.start_fragment(z, name, **r))
    scen = lambda name: (lambda z: P.start_scenario(z, name))

    def rst(op, value_of, setup=None, e=0):
        def prepare(z):
            arg = value_of(z, setup(z) if setup else None)
            return P.start_fragment(z, "p_rst", hl=(op << 8) | arg, de=e)
        return prepare

    def enter_a(z):
        return P.rst28(z, OP_ENTER, v(1))[2]

    def enter_ab(z):
        P.rst28(z, OP_ENTER, v(1))
        return P.rst28(z, OP_ENTER, v(2))[2]

    def enter_ab_outer(z):
        outer = P.rst28(z, OP_ENTER, v(1))[2]
        P.rst28(z, OP_ENTER, v(2))
        return outer

    def enter_a_story(z):
        P.rst28(z, OP_OPEN, P.arm_data_view(z, 3, 10, [0x66]))
        return enter_a(z)

    def full(z):
        P.kput(z, "_kos_acts", bytes([1, 2, 9, 0]) * 16)

    def handler(z):
        P.kput(z, "_kos_event_in_handler", b"\x01", xpsim.PROCESS_PID)

    def leave_in_handler(z):
        cookie = enter_a(z)
        handler(z)
        return cookie

    table = [
        ("exec.enter.first", rst(OP_ENTER, lambda z, s: v(1))),
        ("exec.enter.nested.over_other",
         rst(OP_ENTER, lambda z, s: v(2), enter_a)),
        ("exec.enter.nested.same_top",
         rst(OP_ENTER, lambda z, s: v(1), enter_a)),
        ("exec.enter.other_zone", rst(OP_ENTER, lambda z, s: v(3), enter_a)),
        ("exec.leave.to_below", rst(OP_LEAVE, lambda z, s: s, enter_ab)),
        ("exec.leave.to_own", rst(OP_LEAVE, lambda z, s: s, enter_a)),
        ("exec.leave.to_own.data_view_open",
         rst(OP_LEAVE, lambda z, s: s, enter_a_story)),
        ("exec.enter.refused.stale", rst(OP_ENTER, lambda z, s: v(1) ^ 3)),
        ("exec.enter.refused.handler", rst(OP_ENTER, lambda z, s: v(1),
                                           handler)),
        ("exec.enter.refused.pool_full", rst(OP_ENTER, lambda z, s: v(1),
                                             full)),
        ("exec.leave.refused.not_top", rst(OP_LEAVE, lambda z, s: s,
                                           enter_ab_outer)),
        ("exec.leave.refused.stale",
         rst(OP_LEAVE, lambda z, s: s ^ 3, enter_a)),
        ("exec.leave.refused.handler",
         rst(OP_LEAVE, lambda z, s: s, leave_in_handler)),
        ("view.refused.h0", rst(0, lambda z, s: v(1))),
        ("call.direct.nop", frag("p_dnop")),
        ("veneer.nop", frag("p_vnop")),
        ("veneer.u16", frag("p_v16")),
        ("banked.nop", frag("p_bnop")),
        ("banked.ordinal0.nop", frag("p_pnop")),
    ]
    for name, prepare in table:
        out[name] = measure(P, prepare)
    direct = out["call.direct.nop"]
    for row, raw in (("veneer.ordinary.cached", "veneer.nop"),
                     ("veneer.banked.cached", "banked.nop"),
                     ("banked.ordinal0", "banked.ordinal0.nop")):
        out[row] = dict(out[raw])
        out[row]["t"] -= direct["t"]
        out[row]["masked_t"] -= direct["masked_t"]
        out[row]["note"] = "%s round trip minus call.direct.nop" % raw

    def data_story(z):
        P.rst28(z, OP_OPEN, P.arm_data_view(z, 3, 10, [0x66]))
        return P.start_scenario(z, "_s_data")
    for name, s in (("scenario.a_b_a", scen("_s_aba")),
                    ("scenario.a_c_a", scen("_s_cross")),
                    ("scenario.a_a_x4", scen("_s_self")),
                    ("scenario.basic_x4", scen("_s_basic")),
                    ("scenario.banked_x3", scen("_s_banked")),
                    ("scenario.overlay_with_data_view", data_story),
                    ("startup.view_cache", scen("_kos_vcall_init"))):
        out[name] = measure(P, s)

    for pages in (1, 2, 5):
        def data(op, pages=pages):
            def prepare(z):
                zones = (xpsim.zone(xpsim.USE_DATA, 2, pages), 0, 0, 0)
                P.kput(z, "_kos_zone_state", bytes(zones),
                       8 * xpsim.PROCESS_PID)
                pg = xpsim.DATA_PAGES[:pages]
                view = P.arm_data_view(z, 1, 10, pg)
                other = P.arm_data_view(z, 1, 10, pg[::-1], index=14)
                below = P.arm_data_view(z, 1, 10, pg, index=13)
                if op == "close_below":
                    P.rst28(z, OP_OPEN, below)
                    P.rst28(z, OP_OPEN, view)
                    return P.start_fragment(z, "p_rst",
                                            hl=(OP_CLOSE << 8) | view)
                if op in ("close_own", "replace"):
                    P.rst28(z, OP_OPEN, view)
                if op == "replace":
                    return P.start_fragment(z, "p_rst",
                                            hl=(OP_REPLACE << 8) | other,
                                            de=view)
                code = OP_OPEN if op == "open" else OP_CLOSE
                return P.start_fragment(z, "p_rst", hl=(code << 8) | view)
            return prepare
        for op in ("open", "close_own", "close_below", "replace"):
            out["data.%s.%dpage" % (op, pages)] = \
                measure(P, data(op), segments=False)
    return out


def r1(measurements):
    out = {}
    for row, (total, masked) in R1.items():
        m = measurements[row]
        ok = m["t"] <= total and (masked is None or m["masked_t"] <= masked)
        out[row] = {"t": m["t"], "masked_t": m["masked_t"],
                    "limit_t": total, "limit_masked_t": masked, "ok": ok}
    return out


def area_sizes(rel):
    sizes = {}
    with open(rel) as handle:
        for line in handle:
            m = re.match(r"A (\S+) size ([0-9A-F]+)", line)
            if m:
                sizes[m.group(1)] = int(m.group(2), 16)
    return sizes


def ledger(P):
    k = P.ksyms
    kernel = os.path.join(xpsim.BUILD, "kernel")
    prog = os.path.join(xpsim.BUILD, "prog")
    ops = area_sizes(os.path.join(kernel, "kernel_memory_mk2_view_ops.rel"))
    view = area_sizes(os.path.join(kernel, "kernel_memory_mk2_view.rel"))
    vcall = area_sizes(os.path.join(prog, "user_sdk_src_mk2_vcall.rel"))
    bcall = area_sizes(os.path.join(prog, "user_sdk_src_mk2_bcall.rel"))
    return {
        "view_ops": {area: ops.get(area, 0) for area in
                     ("_CODE", "_DATA", "_COMMON", "_COMMON_DATA")},
        "view_ops.activation_pool": k["_kos_acts_end"] - k["_kos_acts"],
        "view_ops.zone_rows": k["_kos_zone_state_end"] -
        k["_kos_zone_state"],
        "view_c": {area: view.get(area, 0) for area in ("_CODE", "_DATA")},
        "sdk.vcall": {area: vcall.get(area, 0) for area in
                      ("_CODE", "_DATA")},
        "sdk.bcall": {area: bcall.get(area, 0) for area in
                      ("_CODE", "_DATA")},
        "sdk.veneer_bytes": 6,
        "sdk.bank_table_bytes": 8,
    }


def sources():
    paths = sorted(os.path.join("tests/target/mk2trans/exec", f)
                   for f in os.listdir(HERE)
                   if f.endswith((".asm", ".c", ".h", ".py")))
    paths += ["tests/test_mk2_transitions.py", "kernel/memory/mk2/view_ops.asm",
              "kernel/memory/mk2/map_ops.inc", "kernel/memory/mk2/view.h",
              "kernel/memory/mk2/view.c", "user/sdk/src/mk2/vcall.asm",
              "user/sdk/src/mk2/bcall.asm"]
    out = {}
    for path in paths:
        with open(os.path.join(ROOT, path), "rb") as handle:
            out[path] = hashlib.sha256(handle.read()).hexdigest()
    for path in (xpsim.KERNEL_BIN, xpsim.PROG_IHX):
        with open(path, "rb") as handle:
            out[os.path.relpath(path, ROOT)] = \
                hashlib.sha256(handle.read()).hexdigest()
    return out


def main(argv):
    outdir = argv[1] if len(argv) > 1 else xpsim.BUILD
    P = xpsim.Proof()
    m = rows(P)
    result = {"measurements": m, "r1": r1(m), "bytes": ledger(P),
              "sha256": sources(),
              "listings": "build-mk2trans/exec/{kernel,prog}/*.rst (linked)"}
    path = os.path.join(outdir, "proof.json")
    with open(path, "w") as handle:
        json.dump(result, handle, indent=1, sort_keys=True)
        handle.write("\n")
    print("mk2trans exec: %s" % path)
    for name in sorted(m):
        print("  %-36s %6d T  masked %5d  stack %2d" %
              (name, m[name]["t"], m[name]["masked_t"],
               m[name]["stack_bytes"]))
    for name, row in sorted(result["r1"].items()):
        print("  R1 %-33s %6d/%-6s %s" % (
            name, row["limit_t"], row["limit_masked_t"] or "-",
            "ok" if row["ok"] else "OVER"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
