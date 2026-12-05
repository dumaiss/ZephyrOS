# Audio, streaming and real-time output

## Choosing an audio path

libsnd combines manual SN76489 voice programs, ZVG register streams, ZTR tracker playback and PCM DAC streaming. [snd.h](../user/sdk/include/kos/snd.h) owns APIs/state records; [SOUND ABI](../abi/kos/ksound.h), [reader](../user/sdk/include/kos/reader.h) and [RT ABI](../abi/kos/rt.h) own their contracts. This explains implementation boundaries and actual limitations.

Sound in KonaOS follows the same division of responsibilities as graphics. The resident driver owns access to the hardware and provides a register-level interface. It does not need to understand notes, tracker orders, instrument envelopes or audio file formats. Those are application policies implemented by the optional sound SDK.

The choice of playback representation determines what work the target must do and when it must do it. A manual note is a small program describing how a voice should evolve. A tracker song represents music as patterns, instruments and effects, allowing the target to interpret that information in musical time. A pre-rendered register stream has already performed much of that interpretation on the host and contains output instructions and waits. PCM instead represents the waveform itself and has to deliver successive samples to the DAC at a much higher, regular rate.

| Playback path | Source representation | Time-critical target work | Foreground responsibility |
|---|---|---|---|
| Manual PSG | Note/voice program | Advance voice programs and emit register changes | Compile and install voice programs |
| ZTR | Orders, patterns, instruments, macros | Decode events, advance effects and render voices | Load resident tables and prepare orders |
| ZVG | Pre-rendered register writes and waits | Consume commands at their scheduled ticks | Refill the command ring |
| PCM | Encoded sample stream | Output one decoded sample per NMI | Read, decode and publish sample pages |

These paths are useful for different applications. A tracker needs the musical structure of a ZTR song. A game with a fixed soundtrack can trade larger pre-rendered streams for less musical interpretation on the CPU. A sound effect that lasts only a few notes can use manual voice programs. PCM can reproduce arbitrary sampled sound but consumes sustained storage bandwidth and real-time CPU time. Choosing among them is an engineering decision about source size, memory, deadlines and musical behavior, not simply a choice of file extension.

## SOUND sessions

A session owns an exclusive SOUND handle and chooses DIRECT port output or BATCH provider output. Foreground code opens/reads/decodes/refills backing resources; resident tick code consumes published in-memory state. PCM instead installs a common NMI image and uses IOC RT-clock ownership. There is no fixed physical driver-bank dependency.

### Hardware state and musical state

The sound card's PSG registers describe the sound the chips are generating now. They do not describe why the chip has that period or attenuation, when the next note begins, or whether the note is in the release portion of an instrument. The library translates its musical state into changes to the hardware's registers.

The four SN76489 chips provide three tone channels and one noise channel each, forming sixteen logical voice positions. A tone update can require a pair of latch/data writes. Noise control is also coupled to the chip's third tone channel when noise uses that tone's clock. Consequently, voice ownership is not merely a count of free notes: a program must respect the physical association of tone and noise within a chip.

The manual and tracker engines maintain desired hardware state and a shadow of what the output path believes has been sent. Repeated output of an unchanged value is normally unnecessary, while a noise phase reset can require an intentional repeated write. A newly acquired card or failed batch must not be assumed to retain the shadow's values. DIRECT emits through the reported hardware ports. BATCH groups target/value operations into service calls. Both are ways to render the same ordered hardware updates, but their crossing costs and failure boundaries differ.

```text
 manual programs -----+
                      +--> musical state --> register output/shadow --> SOUND
 ZTR decoder ---------+                                      |         ownership
                                                             v
 ZVG stream ------------------> prepared register commands   PSGs

 PCM source --> foreground decoder --> common sample ring --> NMI --> DAC
```

SOUND ownership belongs to the session, while individual musical engines may claim subsets of voices. Those are separate layers of ownership. The application also owns the lifecycle of its timer or RT clock, its backing readers and the memory that must remain visible while those callbacks execute.

## Manual, stream and PCM engines

Manual code compiles fixed-size voice programs; assembly advances sixteen descriptors and desired/shadow state. ZVG owns a byte ring and decoder. ZTR owns resident song tables plus whole-order buffers and a resident event/effect/macro engine. PCM owns compressed staging, decoded sample pages, patch state and NMI/foreground producer-consumer indices. Provider code retains hardware release/reset policy.

### Manual note programs

A manual voice program is a bounded executable description of a voice's progression through time. Foreground code converts the requested note, envelope and timing into that representation. The resident voice engine advances it on ticks and translates the resulting period, attenuation and noise state into chip output. Compiling once outside the tick path prevents the deadline-critical engine from repeatedly interpreting application-level notation.

This path is appropriate for a simple melody, notification or manually scheduled sound effect. It is not a full tracker or a CSM interpreter. The fixed-size per-voice program is a real capacity constraint: a complex envelope may require more representation than fits even if its musical duration appears short. Replacing a voice also changes its state before all compilation can necessarily succeed, so applications must account for the refusal behavior described below.

### Tracker music

A ZTR song contains reusable channel patterns selected by orders. Patterns describe sparse musical events rather than one complete set of register bytes for every tick. Instrument definitions and macros supply time-dependent changes. Effects can alter the progression of a voice, and an embedded note-divisor table supplies the pitches the song expects. These layers are interpreted by the player; a source authored in CSM or another host music tool is no longer dependent on that authoring language once converted to ZTR.

The player keeps the information that is repeatedly consulted resident: the order selections, compact pattern directory, instruments, macros and pitch/loudness data. The potentially larger raw pattern streams are loaded by order. For a song with many orders, this avoids keeping all of its event bytes in ordinary process memory. The pattern directory establishes which ranges must be read; the current order's per-channel cursor table lets the tick engine interpret those streams without filesystem access.

At a row boundary the resident decoder consumes the events due for the row, applies their effects and advances instrument/macro state on the relevant ticks. Its result is desired PSG state rather than an application's high-level note expression. This retains the musical semantics of the tracker format while keeping the host composition, allocation and authoring logic out of the target runtime. The [ZTR format](ZTR-Format.md) describes the file and effect vocabulary precisely.

### Pre-rendered register playback

A ZVG stream is a different abstraction. Instead of asking the target to interpret a row, instrument or macro, the producer has converted music to register commands and elapsed waits. The decoder consumes those commands from a small resident ring and knows when the next write is due.

A ring is suitable because the stream is sequential. The foreground can append bytes as they arrive; the tick side advances a separate consumption index. A multi-byte command must be fully available before it is consumed. A refill cannot publish its new tail while the data is still being written, and an incomplete command is not a legitimate end marker.

Pre-rendering shifts musical computation to the host, but does not eliminate timing work on the target. A tick may have several register writes due at once, and the foreground must supply the ring quickly enough. The player also has to retain the distinction between an explicit end of stream, an underrun and a backing I/O error.

### Sampled audio

PCM uses the DAC instead of interpreting music into PSG registers. The next sample must reach the device on the sample clock, regardless of how long an ordinary file or graphics operation takes. Deferred application events are appropriate for tracker-scale musical ticks, but do not provide the precise independent deadline required for this path.

The implementation uses the IOC real-time clock to produce NMIs and installs its handler and decoded sample state in common SRAM. This gives the sample consumer access to the same instructions and data while the CPU executes a process, a kernel gate or a driver. It does not create a background audio process: foreground code is still responsible for keeping the ring fed and dealing with stream state.

## Playback contracts

[Public declarations](../user/sdk/include/kos/snd.h) define session, instrument, voice, stream, PCM, status and service operations. `snd_get_info` still queries the provider after open; open is not the only SOUND IPC. DIRECT uses reported ports; BATCH flush uses bounded register/value pairs and can partially reach hardware before failure.

Reader descriptors are copied but callbacks/context/backing storage are borrowed, without close/dup. Positive reader counts must be bounded by the request. [ZTR format](ZTR-Format.md) owns song bytes; player admission is not the full structural validator. `snd_set_rate` accepts 1–180 even without open and updates manual/active rates; it does not protect an already open song from caller changes.

### A shared source abstraction

The playback engines should not need a separate implementation for each way an application stores music. A reader provides read, seek and size callbacks plus context. The engine can retain that descriptor and later request another part of the stream. A ZTR inside a KRES container is logically the same byte sequence as a ZTR in its own file. The reader maps the logical offsets to the appropriate backing source.

A borrowed reader is not a second file handle or an independent cursor. The application must keep its context and backing object alive until the player no longer needs it. The foreground can seek to a pattern stream or refill a register ring, but the tick path cannot wait for a file or KRES operation. Permanent residency includes the data and code reached by the tick, not merely the entry routine that receives the event.

## Resident state and buffers

Manual programs reserve 86 bytes each. Compilation detects overflow, but repeated envelope level transitions mean that this is not a universal-fit proof for every multi-phase envelope. Voice start/off clears the prior voice before compilation, so refusal can leave it idle with partial program bytes. Registry/table/C-flag state is not comprehensively reset by assembly voice initialization.

ZVG uses a 256-byte aligned byte-index ring with one slot empty. Foreground reads at most 64 contiguous bytes per refill and publishes tail after the bytes. ZTR retains orders, a six-byte compact pattern directory, instruments/macros, divisor/loudness and aligned core/companion/five macro pages. Each of two 1024-byte order buffers contains a 64-byte sixteen-channel start/end cursor table followed by selected raw streams; it is not a queue of prepared rows.

### Why the streaming units differ

ZVG and ZTR are both streamed, but they have different consumption patterns. ZVG's unit is the next complete register command, so a small byte ring can feed a sequential decoder. ZTR needs each channel's events for the current order. A ring of arbitrary fragments would complicate the decoder's ability to find those streams at the appropriate row. Double buffering complete orders gives the resident engine a stable, directly addressable set of cursors for the duration of an order.

```text
 ZVG:     foreground -> [ head ... complete commands ... tail | free ]
                          tick consumes        publish tail last

 ZTR:     foreground -> [ next order: cursor table + raw streams ]
                                 | publish when complete
          resident tick reads [ current order: cursor table + raw streams ]
                                 | order boundary: exchange roles
```

The two ZTR order buffers are not a queue of expanded note rows. This is important for memory and CPU budgeting. Prefetch fills raw pattern data; decoding row events, effects and macros remains part of the time-critical resident engine. Keeping the whole order directly visible also avoids carrying a pointer into a transient DATA view across timer delivery.

PCM has a third streaming unit: a fully decoded sample page. It benefits from reading encoded data into a staging area in larger chunks, then publishing decoded pages independently. The consumer's cost and cadence should not depend on the source codec or storage access latency.

### PCM common region

Default compressed staging is 1 KiB at `F800h`; the decoded ring is eight pages at `F000h–F7FFh`. External writable staging allows a twelve-page decoded ring through `FBFFh`. Producer keeps one page empty. State is in the `FC00h` page and the installed NMI image begins at `FC10h`, below the IM2 table. Borrowed external staging/reader contexts remain live through DONE until close, because information queries can reread metadata.

The real-time region is shared by system and working contexts. That makes it possible to keep the sample bytes and handler available throughout DAT transitions, unlike a normal process-owned DATA zone. The design must still preserve the stack and registers of whichever computation is interrupted.

```text
 F000h  +---------------------------+
        | decoded pages             | <- foreground publishes complete pages
        | 256 samples per page      | -> NMI reads one sample at a time
        | ...                       |
 F800h  +---------------------------+
        | default compressed staging|
 FC00h  +---------------------------+
        | state / installed handler |
 FD00h  +---------------------------+ IM2 table starts here
```

With external staging, the decoded ring can occupy the additional four pages instead. The region belongs to the active real-time owner; an application must not use it as ordinary shared scratch. A query reporting availability is not itself the acquisition of that ownership.

## Preparing, servicing and ticking

Open acquires/negotiates ownership; foreground prepare/refill publishes complete data before tick-visible indices. Manual tick caps elapsed at 16 and adds excess to a wrapping overrun count under the caller-maintained single-stream rule. Resident engine/decoder/output closure and shared mutations must be serialized. Voice install/clear use DI followed by unconditional EI/RET rather than restoring entry IFF; NMI is not masked.

ZVG tick consumes only complete commands, retains incomplete head and counts underrun. END sets DONE without mute writes. Its underrun/error mute emits `9F/BF/DF` (three tone attenuators), not an explicit independent-noise mute. Stop invalidates/flushes whole-card shadow and can affect other desired manual output. Foreground service discards ZVG refill return and ultimately returns the ZTR service result; errors remain latched.

ZTR open reads resident sections forward in bounded windows, optionally checks resident-section CRC and claims voices only on success. Raw patterns are read later, not CRC-covered. Prepare accepts PREPARING/PLAYING/UNDERRUN, publishes order 0 only from PREPARING, and rejects an already READY call. Service attempts one successor order and latches read failure while returning zero. Complete refill publishes one byte last; later service can restore a due order after underrun. Resident tick decodes raw events and fuses effects, notation and five macro slots before rendering, tone 2 before noise. Pause retains song claims; stop forgets source and releases them.

PCM open parses into staging and checks available RT ownership, but this query is not acquisition. Prepare copies/patches the NMI image and prefills with at most 255 reads; play acquires route/hold/clock through `rt_open`. Service makes at most one reader request then produces available pages. NMI pushes AF, reads/OUTs one sample, advances its patched pointer, selects/wraps pages or replays the finished page at producer boundary, then restores AF/RETN. It makes no CALL, DAT switch or SP selection. Foreground publishes write-page only after a page is complete.

PCM pause rate-zero retains route/hold and glides DAC after stopped clock; resume glides before restarting and glides back on refusal. Stop/close ignore secondary RT/card release failures while clearing local ownership.

### The producer and consumer contract

In all three streamed paths, the foreground is the producer. It performs operations whose duration is not tightly bounded by the next output deadline: reading from a file, seeking to a resource offset, preparing pattern data or decoding samples. The consumer executes against already available resident data. Publishing a new index or order identity is the commitment that the producer has finished writing the data covered by that publication.

A tracker tick can advance row state and swap to an already prepared order. If the successor has not been published, it cannot make a blocking read and still preserve the timing model. The foreground service is responsible for recovering the due order when the backing source becomes available. Likewise the ZVG decoder must leave an incomplete command unconsumed until its remaining bytes arrive.

The PCM NMI follows an even stricter contract. The CPU's NMI entry has already pushed an interrupted PC. The installed handler saves AF, reads a decoded byte, writes it to the DAC, advances its read position and restores AF before RETN. At a page boundary it must decide whether the producer has published another complete page. If not, replaying a finished page is possible without reading unfinished data. That is an underrun response, not a guarantee of artifact-free audio.

```text
 foreground                                NMI (sample clock)
 read encoded source
 decode into free page
     [write sample 0 ... sample 255]
 publish producer boundary  -------------> completed page is now consumable
                                          output sample
                                          advance pointer
                                          page boundary?
                                          next published page / replay
```

The NMI makes no service call, performs no DAT change and does not select another stack. It must remain valid during the system's masked sections, including foreground mapper transitions and IOC operations. This is why the real-time clock and transport have a coordinated lane-timing contract. A conventional event callback with an arbitrary amount of C code would not be an equivalent replacement.

The RT route and the IOC clock are separate resources. Preparing common memory does not start sampling, and owning the route does not prove the controller clock has stopped. Session shutdown must respect both lifetimes. The actual release limitations are retained in the failure section.

### Service intervals are derived from buffered time

A buffer's capacity has meaning only relative to its consumer. For a tracker with R rows per order, S ticks per row and F ticks per second, one ordinary order represents approximately `R × S / F` seconds of musical time, before effects or other changes to that progression. That is the useful scale for planning successor refill, not the size of the 1024-byte buffer by itself.

For PCM, each decoded page contains 256 samples. At a sample rate f, one page represents `256 / f` seconds. A ring with N pages and one slot reserved to distinguish producer and consumer positions can hold at most `(N - 1) × 256 / f` seconds of decoded sample data. For example, at 16,000 samples/s, the eight-page ring has at most 112 ms of decoded data and the twelve-page ring has at most 176 ms. These are arithmetic capacity ceilings, not recommended service intervals. The currently available fill, longest storage read, codec cost and scheduling margin reduce the time actually available.

A foreground application should measure its worst uninterrupted activity, not only its average frame time. A single long image upload or filesystem operation can exhaust the buffer even when average throughput is adequate. Scheduling regular service calls between bounded chunks of work makes the producer's deadline visible in application design.

### Keeping a tracker song playing during a redraw

1. Acquire SOUND and open the source reader. `snd_ztr_open` retains resident tables and the reader context for later pattern fetches. Keep its backing FILE or resource open.
2. Prepare the initial order, then start playback. Have a permanent timer handler advance the ZTR tick engine using elapsed counts. The handler needs its complete code and data closure while application segments change.
3. Between drawing operations, run `snd_ztr_service` in the foreground to prepare a successor order. The publication byte becomes visible only after its contents are ready. Monitor the player status and latched error even when service returns zero.
4. When playback ends or source I/O fails, disable tick delivery before stopping playback and releasing the session. Release the reader backing last. A pause retains voice claims.

A ZVG player refills a command ring instead of preparing tracker orders. A DAC player publishes decoded sample pages for NMI. A large screen redraw can starve any of these producers. Choose the maximum uninterrupted drawing interval using actual refill cost and the time represented by the prepared data.

### Stopping playback is an ownership transition

A player can finish interpreting its source before the application has stopped delivering timer callbacks. A backing reader may still be needed for metadata or a final service operation. A paused tracker retains its voice claims rather than becoming indistinguishable from a closed player. PCM pause retains its route and clock hold while stopping the sample pulses. These are distinct states and should be handled as such.

On normal shutdown, stop the delivery mechanism before retiring its code or data, stop/close the stream, and release the backing source and sound session in the order required by their contracts. For PCM, ensure the RT clock and installed route are dealt with before freeing storage that the real-time path depends on. A normal close operation attempts recovery of hardware ownership, but callers must not infer that ignored secondary failures can never leave a peripheral active.

## Serialization and ownership

Only one of ZVG/ZTR may be tick-active under `snd_tick`. Opens can admit disjoint voice masks in both formats; they do not enforce this exclusion. Manual/stream claims and active manual voices are different checks. Keep tables, tick closure and backing reader lifetime valid until stop/close; foreground file I/O never belongs in the resident decoder/NMI.

PCM query-before-install does not prevent a competing RT user or same-process handler conflict; caller serialization is required before common-memory writes. Observe wrapping page/replay counters often enough; a live two-byte read pointer is not an atomic snapshot. Ring capacity alone does not specify milliseconds without sample rate.

## Underruns, mute and cleanup

Two concrete tick defects remain in source. If both streams are playing, ZVG clobbers HL and `snd_tick` reloads the ZTR count from L: with ZVG wait 200 and elapsed 1, ZVG leaves HL 199 and ZTR receives 199 ticks. Keep formats mutually exclusive. Separately, ZTR mute saves BC but derives its channel-cache address before restoring BC; emitted attenuation output overwrites B with the latch byte. The intended cache write can target another nibble-indexed channel. An unchanged-shadow early return can avoid that overwrite.

Song open/refill failure can leave tables/masks/staging/output changed while state/error latches reset. ZVG DONE and its three-tone mute do not guarantee all voices silent. BATCH failure can discard a failed/short batch after partial OUTs and invalidate shadow without hardware rollback.

PCM early EOF marks no unread source and drains rather than synthesizing `EIO`; codec block validity is trusted beyond admission. Header scalar output can precede a failed name read. Published samples remain after errors; a midpoint drain page can repeat until foreground service notices. Void/zero stop/close does not certify physical shutdown. These limitations are documented without executable repair.

## Timing and capacity

Source capacities include sixteen voices, 86-byte manual programs, 60-pair batch output, 256-byte ZVG ring and two 1024-byte ZTR order buffers. ZTR has separate fixed order/pattern/instrument/macro capacities in [snd_private.h](../user/sdk/snd/src/snd_private.h); the file-format maximum is not a promise every song fits the player.

Ticks must complete within the application's chosen service/timer budget. ZVG may issue repeated resident WRITE commands within one tick with no independent per-tick instruction/write bound. Measure the longest tick with the chosen stream and leave foreground time to refill. Analog output quality requires a board measurement.

## Implementation locator

| Source | Responsibility |
|---|---|
| [Session](../user/sdk/snd/src/snd.c), [card](../user/sdk/snd/src/snd_card.c) | Exclusive SOUND/direct/batch setup |
| [Manual compiler](../user/sdk/snd/src/snd_manual.c), [voice engine](../user/sdk/snd/src/snd_voice.asm), [output](../user/sdk/snd/src/snd_out.asm) | Programs, desired/shadow state and ports |
| [Tick dispatcher](../user/sdk/snd/src/snd_tick.asm), [ZTR-only entry](../user/sdk/snd/src/snd_tick_ztr.asm) | Elapsed accounting and output closure |
| [ZVG producer](../user/sdk/snd/src/snd_zvg.c), [decoder](../user/sdk/snd/src/snd_zvg_dec.asm) | Ring, command consumption and mute |
| [ZTR producer](../user/sdk/snd/src/snd_ztr.c), [decoder](../user/sdk/snd/src/snd_ztr_dec.asm) | Whole-order publication and event/effect/macro playback |
| [PCM foreground](../user/sdk/snd/src/snd_pcm.c), [NMI image](../user/sdk/snd/src/snd_pcm_rt.asm), [codec](../user/sdk/snd/src/snd_pcm_dec.asm) | Staging, ring and real-time sample output |
| [RT wrapper](../user/sdk/src/rt.c), [kernel RT](../kernel/syscall/rt.c), [PCM tool](../tools/pcmconv.py) | Route/clock ownership and host encoding |

## Further reading

[Devices](devices.md) · [Memory/RT](memory.md) · [Readers](filesystem.md) · [ZTR format](ZTR-Format.md) · [CSM language](csm-language.md) · [SN-Track UI](sntrack-ui.md)
