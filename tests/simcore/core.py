"""The simulator's C Z80 core (ctypes side).

`make_core_class(Machine, Ctc, tables)` returns `z80sim.Z80`: a subclass of
the board class `z80sim.Machine` whose registers and counters live in the
C `struct core` (z80core.h) and whose `step()` and `run()` run the C core.  Memory stays the Python bytearrays: the core
writes through their buffers, so `z.phys[...]` and `z.rd()` see the same
bytes. The instance keeps its mapper state (16 entries, the
control bits) in the C struct and the 1 MiB physical array in `z.phys`;
`z.mapper` is a view that reads and writes that state, and translates
through the C core.  Ports other than the mapper call the instance's `io_in` /
`io_out` attributes, so wrappers installed on an instance (the CTC's, a
test's) keep working.  An attached CTC moves its counting state into C;
the V9958 frame clock calls back into Python while its period is set.

The library is `build/sim/libz80core.so` (`make sim-core`).
"""

import ctypes
import os

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LIBRARY = os.path.join(ROOT, "build", "sim", "libz80core.so")

CORE_OK, CORE_PYERR, CORE_EXIT, CORE_INDEXERR = range(4)
RUN_REASONS = ("limit", "stop", "out", "halt")

IO_IN = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int)
IO_OUT = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int)
CLOCK = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int64)
ACCEPT = ctypes.CFUNCTYPE(ctypes.c_int)

REGISTERS = ("a", "f", "b", "c", "d", "e", "h", "l",
             "alt_a", "alt_f", "alt_b", "alt_c",
             "alt_d", "alt_e", "alt_h", "alt_l",
             "pc", "sp", "ix", "iy", "i", "im")
FLAGS = ("iff1", "iff2", "halted", "int_pending")
COUNTERS = ("int_vector", "ei_delay")


class CtcChannelState(ctypes.Structure):
    _fields_ = [("control_follows", ctypes.c_int32),
                ("counter_mode", ctypes.c_int32),
                ("prescaler", ctypes.c_int32),
                ("interrupt_enabled", ctypes.c_int32),
                ("constant", ctypes.c_int32),
                ("down", ctypes.c_int32),
                ("running", ctypes.c_int32),
                ("requested", ctypes.c_int32),
                ("remaining", ctypes.c_int64)]


class CtcState(ctypes.Structure):
    _fields_ = [("vector_base", ctypes.c_int32),
                ("pad", ctypes.c_int32),
                ("ch", CtcChannelState * 4),
                ("delivered", ctypes.c_int64 * 4),
                ("expiries", ctypes.c_int64 * 4)]


class CoreState(ctypes.Structure):
    _fields_ = ([(name, ctypes.c_int32) for name in REGISTERS] +
                [(name, ctypes.c_int32) for name in
                 ("iff1", "iff2", "halted", "int_pending", "int_vector",
                  "ei_delay")] +
                [("cycles", ctypes.c_int64),
                 ("tstates", ctypes.c_int64),
                 ("one_t", ctypes.c_int32 * 256),
                 ("ed_t", ctypes.c_int32 * 256),
                 ("dd_t", ctypes.c_int32 * 256),
                 ("ed_block", ctypes.c_int32 * 256),
                 ("interrupt_tstates", ctypes.c_int32),
                 ("ctc", ctypes.POINTER(CtcState)),
                 ("py_clock", ctypes.c_int32),
                 ("pad0", ctypes.c_int32),
                 ("io_in", IO_IN),
                 ("io_out", IO_OUT),
                 ("clock", CLOCK),
                 ("err", ctypes.c_int32),
                 ("err_arg", ctypes.c_int32),
                 ("msg", ctypes.c_char * 96),
                 ("stop_out_port", ctypes.c_int32),
                 ("out_hit", ctypes.c_int32),
                 ("py_accept", ctypes.c_int32),
                 ("pad1", ctypes.c_int32),
                 ("accept", ACCEPT),
                 ("nmi_pending", ctypes.c_int32),
                 ("pad2", ctypes.c_int32),
                 ("rt_hz", ctypes.c_int64),
                 ("rt_acc", ctypes.c_int64),
                 ("rt_ticks", ctypes.c_int64),
                 ("nmi_count", ctypes.c_int64),
                 ("dat_bank", ctypes.c_int32),
                 ("map_enable", ctypes.c_int32),
                 ("dat_strict", ctypes.c_int32),
                 ("dat", ctypes.c_int32 * 16),
                 ("phys", ctypes.c_void_p),
                 ("phys_len", ctypes.c_int64),
                 ("prof", ctypes.c_void_p)])


# The optional profiler (z80core.h, struct core_prof): Mk2 only.
PROF_PHYS = 1 << 20
PROF_CTX_MAX = 16
PROF_CLASSES = 8
MASK_OWNER_NMI = PROF_PHYS


class ProfState(ctypes.Structure):
    _fields_ = ([(name, ctypes.c_int32) for name in
                 ("enabled", "ctx", "nctx", "nmi_ctx", "irq_ctx",
                  "nmi_depth", "irq_depth", "masked")] +
                [("mask_start", ctypes.c_int64),
                 ("mask_owner", ctypes.c_int32),
                 ("mask_worst_owner", ctypes.c_int32)] +
                [(name, ctypes.c_int64) for name in
                 ("mask_worst", "mask_worst_start", "mask_total",
                  "mask_sections", "nmi_takes", "irq_takes")] +
                [("accept_t", ctypes.c_int64 * 2),
                 ("idle_t", ctypes.c_int64 * PROF_CTX_MAX),
                 ("cls_t", (ctypes.c_int64 * PROF_CLASSES) * PROF_CTX_MAX),
                 ("t", ctypes.c_void_p),
                 ("n", ctypes.c_void_p),
                 ("cls", ctypes.c_void_p),
                 ("mask_t", ctypes.c_void_p),
                 ("mask_n", ctypes.c_void_p),
                 ("mask_max", ctypes.c_void_p),
                 ("merged_ticks", ctypes.c_int64),
                 ("merged_pa", ctypes.c_int32),
                 ("pad", ctypes.c_int32)])


class Profile:
    """A profiler attached to a Mk2 `Z80` (`z.profile = Profile(z, n)`
    or `Profile(z, n).attach()`): `nctx` host contexts plus the two the
    core selects itself, `nmi_ctx` and `irq_ctx` (the last two).  The
    arrays are the C core's own memory; `enabled` starts it, `ctx`
    selects the host context, `cls` (a bytearray view) classes physical
    addresses.  Detached it costs the core one test a step."""

    def __init__(self, z, nctx):
        total = nctx + 2
        if total > PROF_CTX_MAX:
            raise ValueError("at most %d host contexts" % (PROF_CTX_MAX - 2))
        self.z = z
        self.state = ProfState()
        self.state.nctx = total
        self.state.nmi_ctx = nctx
        self.state.irq_ctx = nctx + 1
        self._t = (ctypes.c_uint64 * (total * PROF_PHYS))()
        self._n = (ctypes.c_uint32 * PROF_PHYS)()
        self._cls = (ctypes.c_uint8 * PROF_PHYS)()
        self._mask_t = (ctypes.c_uint64 * (PROF_PHYS + 1))()
        self._mask_n = (ctypes.c_uint32 * (PROF_PHYS + 1))()
        self._mask_max = (ctypes.c_uint32 * (PROF_PHYS + 1))()
        for name in ("t", "n", "cls", "mask_t", "mask_n", "mask_max"):
            setattr(self.state, name,
                    ctypes.addressof(getattr(self, "_" + name)))
        self.cls = memoryview(self._cls).cast("B")

    def attach(self):
        self.z._c.prof = ctypes.addressof(self.state)
        object.__setattr__(self.z, "_profile", self)
        return self

    def detach(self):
        self.z._c.prof = None
        object.__setattr__(self.z, "_profile", None)

    def arrays(self):
        """(t, n, mask_t, mask_n, mask_max) as numpy arrays over the
        core's memory: t is [contexts][PROF_PHYS]."""
        import numpy
        total = self.state.nctx
        return (numpy.ctypeslib.as_array(self._t).reshape(total, PROF_PHYS),
                numpy.ctypeslib.as_array(self._n),
                numpy.ctypeslib.as_array(self._mask_t),
                numpy.ctypeslib.as_array(self._mask_n),
                numpy.ctypeslib.as_array(self._mask_max))


_lib = None


def library():
    """The loaded core library; a missing build is an error naming its
    target."""
    global _lib
    if _lib is None:
        if not os.path.isfile(LIBRARY):
            raise RuntimeError(
                "the simulator core %s is missing; run `make sim-core`"
                % LIBRARY)
        lib = ctypes.CDLL(LIBRARY)
        lib.core_step.argtypes = [ctypes.POINTER(CoreState)]
        lib.core_step.restype = ctypes.c_int
        lib.core_clock.argtypes = [ctypes.POINTER(CoreState), ctypes.c_int64]
        lib.core_clock.restype = None
        lib.core_accept.argtypes = [ctypes.POINTER(CoreState)]
        lib.core_accept.restype = ctypes.c_int
        lib.core_run.argtypes = [ctypes.POINTER(CoreState), ctypes.c_int64,
                                 ctypes.c_char_p, ctypes.c_int, ctypes.c_int,
                                 ctypes.POINTER(ctypes.c_int64)]
        lib.core_run.restype = ctypes.c_int
        lib.core_rd.argtypes = [ctypes.POINTER(CoreState), ctypes.c_int]
        lib.core_rd.restype = ctypes.c_int
        lib.core_wr.argtypes = [ctypes.POINTER(CoreState), ctypes.c_int,
                                ctypes.c_int]
        lib.core_wr.restype = None
        lib.core_translate.argtypes = [ctypes.POINTER(CoreState),
                                       ctypes.c_int]
        lib.core_translate.restype = ctypes.c_int
        _lib = lib
    return _lib


def _register(name):
    def get(self):
        return getattr(self._c, name)

    def put(self, value):
        setattr(self._c, name, int(value))
    return property(get, put)


def _flag(name):
    def get(self):
        return bool(getattr(self._c, name))

    def put(self, value):
        setattr(self._c, name, 1 if value else 0)
    return property(get, put)


class _ChannelView:
    """A CtcChannel whose counting state lives in the C core's CTC."""

    _NAMES = ("control_follows", "counter_mode", "prescaler",
              "interrupt_enabled", "constant", "down", "running",
              "requested", "remaining")
    _BOOLS = ("control_follows", "counter_mode", "interrupt_enabled",
              "running", "requested")

    def __init__(self, state, channel):
        object.__setattr__(self, "_s", state)
        object.__setattr__(self, "index", channel.index)
        object.__setattr__(self, "writes", channel.writes)
        for name in self._NAMES:
            setattr(self, name, getattr(channel, name))

    def __getattr__(self, name):
        if name in _ChannelView._NAMES:
            value = getattr(self._s, name)
            return bool(value) if name in _ChannelView._BOOLS else value
        raise AttributeError(name)

    def __setattr__(self, name, value):
        if name in _ChannelView._NAMES:
            setattr(self._s, name, int(value))
        else:
            object.__setattr__(self, name, value)


class _CounterView:
    """`delivered` / `expiries`: a list-like view of a C int64[4]."""

    def __init__(self, array):
        self._a = array

    def __getitem__(self, index):
        if isinstance(index, slice):
            return list(self._a)[index]
        return self._a[index]

    def __setitem__(self, index, value):
        self._a[index] = value

    def __len__(self):
        return 4

    def __iter__(self):
        return iter(list(self._a))

    def __eq__(self, other):
        return list(self._a) == list(other)

    def __repr__(self):
        return repr(list(self._a))


class _EntryView:
    """`Mk2Mapper.entries`: a list-like view of the C int32[16]."""

    def __init__(self, array):
        self._a = array

    def __getitem__(self, index):
        if isinstance(index, slice):
            return list(self._a)[index]
        return self._a[index]

    def __setitem__(self, index, value):
        self._a[index] = value

    def __len__(self):
        return len(self._a)

    def __iter__(self):
        return iter(list(self._a))

    def __eq__(self, other):
        return list(self._a) == list(other)

    def __repr__(self):
        return repr(list(self._a))


def make_core_class(Machine, Ctc, tables):
    """The simulator's `Z80`: the board class `Machine` (z80sim.py) with
    the C core's registers, stepping, interrupts and clock.  `tables` is
    (ONE_BYTE_T, ED_T, DD_T, ED_BLOCK, INTERRUPT_TSTATES)."""
    one_t, ed_t, dd_t, ed_block, interrupt_tstates = tables
    lib = library()

    class CtcBound(Ctc):
        """A Ctc whose state the C core counts."""

        @property
        def vector_base(self):
            return self._cs.vector_base

        @vector_base.setter
        def vector_base(self, value):
            self._cs.vector_base = int(value)

        def advance(self, tstates):
            raise AssertionError("a C-bound CTC is advanced by the core")

    class MapperView(Machine.Mapper):
        """A Mk2Mapper whose state lives in the C core and whose
        translation runs there; reset, I/O decode and the entry pattern
        are Mk2Mapper's (z80sim.py)."""

        def __init__(self, cpu, seed, strict):
            object.__setattr__(self, "_cpu", cpu)
            object.__setattr__(self, "_s", cpu._c)
            super().__init__(seed, strict)

        def _make_entries(self):
            return _EntryView(self._s.dat)

        @property
        def dat_bank(self):
            return self._s.dat_bank

        @dat_bank.setter
        def dat_bank(self, value):
            self._s.dat_bank = int(value)

        @property
        def map_enable(self):
            return self._s.map_enable

        @map_enable.setter
        def map_enable(self, value):
            self._s.map_enable = int(value)

        @property
        def strict(self):
            return bool(self._s.dat_strict)

        @strict.setter
        def strict(self, value):
            self._s.dat_strict = 1 if value else 0

        def physical(self, la):
            return lib.core_translate(ctypes.byref(self._s), int(la))

    class CZ80(Machine):
        """The board with the C core as its CPU."""

        CORE = "c"

        def __init__(self, page0, page1, board="mk2", mapper_seed=1,
                     mapper_strict=True):
            c = CoreState()
            object.__setattr__(self, "_c", c)
            object.__setattr__(self, "_ctc", None)
            object.__setattr__(self, "_exc", None)
            object.__setattr__(self, "_views", [])
            for n in range(256):
                c.one_t[n] = one_t.get(n, 4)
                c.ed_t[n] = ed_t.get(n, 4)
                c.dd_t[n] = dd_t.get(n, 4)
                c.ed_block[n] = 1 if n in ed_block else 0
            c.interrupt_tstates = interrupt_tstates
            c.stop_out_port = -1

            def io_in(port):
                try:
                    return self.io_in(port) & 0xFF
                except BaseException as exc:  # re-raised by step()
                    object.__setattr__(self, "_exc", exc)
                    return -1

            def io_out(port, value):
                try:
                    self.io_out(port, value)
                    return 0
                except BaseException as exc:
                    object.__setattr__(self, "_exc", exc)
                    return -1

            def clock(tstates):
                try:
                    self.vdp_peer.advance(tstates, self)
                    return 0
                except BaseException as exc:
                    object.__setattr__(self, "_exc", exc)
                    return -1

            def accept():
                try:
                    self._accept_interrupt()
                    return 0
                except BaseException as exc:
                    object.__setattr__(self, "_exc", exc)
                    return -1

            callbacks = (IO_IN(io_in), IO_OUT(io_out), CLOCK(clock),
                         ACCEPT(accept))
            object.__setattr__(self, "_callbacks", callbacks)
            c.io_in, c.io_out, c.clock, c.accept = callbacks
            super().__init__(page0, page1, board, mapper_seed, mapper_strict)
            self._bind_memory()

        def _make_mapper(self, seed, strict):
            return MapperView(self, seed, strict)

        def rd(self, addr):
            value = lib.core_rd(ctypes.byref(self._c), int(addr) & 0xFFFF)
            if self._c.err:
                self._raise(self._c.err)
            return value

        def wr(self, addr, v):
            lib.core_wr(ctypes.byref(self._c), int(addr) & 0xFFFF,
                        int(v) & 0xFF)
            if self._c.err:
                self._raise(self._c.err)

        def _bind_memory(self):
            c = self._c
            view = (ctypes.c_char * len(self.phys)).from_buffer(self.phys)
            c.phys = ctypes.addressof(view)
            c.phys_len = len(self.phys)
            object.__setattr__(self, "_views", [view])

        # -- attached models ------------------------------------------
        @property
        def ctc(self):
            return self._ctc

        @ctc.setter
        def ctc(self, value):
            object.__setattr__(self, "_ctc", value)
            if value is None:
                self._c.ctc = None
                return
            if not isinstance(value, CtcBound):
                state = CtcState()
                state.vector_base = value.vector_base
                for index in range(4):
                    state.delivered[index] = value.delivered[index]
                    state.expiries[index] = value.expiries[index]
                object.__setattr__(value, "_cs", state)
                value.__class__ = CtcBound
                value.channels = [_ChannelView(state.ch[index], channel)
                                  for index, channel in
                                  enumerate(value.channels)]
                value.delivered = _CounterView(state.delivered)
                value.expiries = _CounterView(state.expiries)
            self._c.ctc = ctypes.pointer(value._cs)

        # -- execution ------------------------------------------------
        def _sync(self):
            vdp = self.vdp_peer
            self._c.py_clock = 1 if (vdp is not None and
                                     vdp.frame_period) else 0
            # An instance that wraps _accept_interrupt sees every
            # acceptance (test_timer counts them).
            self._c.py_accept = 1 if "_accept_interrupt" in \
                self.__dict__ else 0

        def _accept_interrupt(self):
            err = lib.core_accept(ctypes.byref(self._c))
            if err:
                self._raise(err)

        def _raise(self, err):
            c = self._c
            if err == CORE_PYERR:
                exc = self._exc
                object.__setattr__(self, "_exc", None)
                raise exc
            if err == CORE_EXIT:
                raise SystemExit(c.msg.decode("ascii"))
            raise IndexError("bytearray index out of range")

        def step(self):
            self._sync()
            err = lib.core_step(ctypes.byref(self._c))
            if err:
                self._raise(err)

        def _clock(self, tstates):
            self._sync()
            self._c.err = CORE_OK
            lib.core_clock(ctypes.byref(self._c), tstates)
            if self._c.err:
                self._raise(self._c.err)

        def run(self, limit, stops=None, check_first=True,
                out_port=None, halt=False):
            """Up to `limit` iterations of: a stop check (PC in the
            StopSet `stops`; not on the first iteration unless
            `check_first`), then one step.  After the step the run also
            ends when it wrote `out_port`, or when `halt` is set and the CPU
            is halted.  Returns (reason, iterations done): "limit", "stop"
            (before that iteration), "out" or "halt" (after it)."""
            self._sync()
            c = self._c
            done = ctypes.c_int64(0)
            c.stop_out_port = -1 if out_port is None else out_port
            reason = lib.core_run(ctypes.byref(c), limit,
                                  stops.bits if stops is not None else None,
                                  1 if check_first else 0, 1 if halt else 0,
                                  ctypes.byref(done))
            c.stop_out_port = -1
            if reason < 0:
                self._raise(c.err)
            return RUN_REASONS[reason], done.value

    for name in REGISTERS + COUNTERS:
        setattr(CZ80, name, _register(name))
    for name in FLAGS:
        setattr(CZ80, name, _flag(name))
    for name in ("cycles", "tstates", "nmi_pending", "rt_hz", "rt_acc",
                 "rt_ticks", "nmi_count"):
        setattr(CZ80, name, _register(name))
    return CZ80
