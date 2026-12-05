# RTBench for KonaOS

Measures file read cost while the IO controller's RT clock runs, as the
music player runs it. It reads one file front to back in 512, 2048 and
4096-byte `read()` requests. Its own NMI handler counts the clock's ticks,
and every request is timed with those ticks, so masked sections cannot
slow the clock. `/dev/timer` also times each pass, for comparison.

From the 512 and 2048-byte rows it splits a read into the part paid once
per request and the part paid per 512-byte block:

```text
t512  = request + block
t2048 = request + 4 * block
```

## Build

```sh
make BOARD=mk1        # or make (Mk2)
```

The program is `build/user/rtbench.exe`.

## Run

```text
rtbench FILE [RATE [GAP]]
```

- `FILE`: a file of at least 4 KiB. At most 4 MiB is read. Use 1 MiB or
  more, so the controller's caches do not dominate.
- `RATE`: the RT clock in Hz (default 11025; `0` leaves the clock off).
- `GAP`: the lane gap in microseconds (default 28).

The calibration set:

```text
rtbench /fs/BENCH.BIN 0
rtbench /fs/BENCH.BIN 11025 28
rtbench /fs/BENCH.BIN 16000 28
rtbench /fs/BENCH.BIN 11025 20
```

The output lists the requests, the total, the mean per request and per
512 B, the worst request (all in ms) and the `/dev/timer` pass time for
each size. Then it prints the request/block split.

`make test` launches it from the shell of the board's production image
(`../../tests/test_app_launch.py`), with the clock on and off.
