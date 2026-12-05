# Documentation forms

Policy lives in [STYLE](STYLE.md), taxonomy and the exact architecture outline in
[STRUCTURE](STRUCTURE.md), verification in [TRACEABILITY](TRACEABILITY.md).
These forms illustrate applicable fields, not existing API guarantees. Omit
inapplicable fields. Actual-code specimens are reviewed separately; applying a
form requires semantic examination against the current implementation.

## Public C declaration

```c
/**
 * @brief Prepare a mapped view of an extended-memory object.
 *
 * Establishes a view over the specified object range.
 * The view must be released by the caller when no longer needed.
 *
 * @param[in]  handle  Extended-memory object handle.
 * @param[in]  offset  Byte offset within the object.
 * @param[out] view    Receives the prepared view descriptor.
 *
 * @return Zero on success, or a negative KonaOS error code.
 *
 * @retval -KOS_EINVAL Invalid arguments.
 * @retval -KOS_ENOSPC Insufficient mapping resources.
 *
 * @pre The object handle is valid and owned by the caller.
 * @post On success, the caller owns a prepared view.
 *
 * @note The view's lifetime is independent of the temporary
 *       mapping activation used to access its contents.
 */
```

## Private C definition contract

```c
/**
 * @brief Release the pages owned by an abandoned child.
 *
 * Used during failed executable preparation and process teardown.
 *
 * The caller must already have invalidated any views referring to
 * these pages. Releasing the pages first would leave dangling
 * mappings in the view table.
 */
```

## Assembly

```asm
; ----------------------------------------------------------------------
; Routine: routine_name
;
; Purpose:
;   What the routine accomplishes and why it exists.
;
; Entry:
;   Register and memory inputs.
;
; Exit:
;   Register outputs, flags and observable results.
;
; Preserves:
;   Registers guaranteed unchanged.
;
; Clobbers:
;   Registers and flags that may be modified.
;
; Stack:
;   Required stack on entry.
;   Stack switching or SP modifications.
;   Stack usage bounds, if established.
;
; Mapping:
;   Required system/working mapping.
;   Pages that must remain mapped.
;   Mapping changes and return guarantees.
;
; Interrupts:
;   IFF/IM assumptions and behavior.
;   DI/EI sequencing.
;   IRQ/NMI constraints.
;
; Errors:
;   Failure, refusal and return conventions.
;
; Timing:
;   Cycle-sensitive paths and established limits.
;
; Invariants:
;   Conditions that must remain true.
;
; Callers:
;   Main callers or entry mechanism.
; ----------------------------------------------------------------------
```

## Complex C overview

```c
/**
 * @brief Prepare and launch a child executable.
 *
 * Implementation walkthrough:
 *
 * 1. Validate the executable metadata and requested resources.
 * 2. Reserve the required physical pages and mapping objects.
 * 3. Load and initialize the executable segments.
 * 4. Construct the child execution context.
 * 5. Save the parent continuation.
 * 6. Transfer execution to the child.
 *
 * On failure before transfer, release resources in reverse
 * ownership order and leave the parent context unchanged.
 *
 * The parent continuation must not be overwritten until all
 * operations that may fail have completed.
 */
```

## C phase annotations

```c
/* Phase 1 — Validate the executable before reserving resources. */

/* Phase 2 — Establish ownership of the child pages. */

/* Phase 3 — Load and initialize the child image. */

/* Phase 4 — Commit the transition to the child. */
```

## Complex assembly

The reviewed working-DAT installer illustrates a header and real phase annotations.
Its source is kernel/memory/mk2/banking.asm; macro definitions remain at their
implementation homes.

```asm
; ----------------------------------------------------------------------
; Routine: kos_dat_load_working
;
; Purpose:
;   Install the eight working-context pages and publish their image identity.
; Entry:
;   HL = readable eight-byte image in system mapping; valid pages supplied
;   by the caller. System context selected, maskable interrupts disabled.
; Exit:
;   Entries 8–15 match the image; KOS_DAT_CACHED holds entry HL.
; Preserves:
;   HL, BC, DE, IX, IY; alternate registers are not touched.
; Clobbers:
;   AF.
; Stack:
;   No SP switch. One temporary HL word in addition to the caller's CALL
;   frame. This is local usage, not a whole-path maximum or NMI bound.
; Mapping:
;   Remaps working entries only; system remains selected. Pointer, code and
;   current stack must remain readable/executable throughout the writes.
; Interrupts:
;   Caller masks IRQs and owns subsequent restoration. No DI/EI here.
;   NMI handlers must not remap; mirrors precede each OUT.
; Errors:
;   No validation or recoverable refusal in this primitive.
; Invariants:
;   Cached identity invalid before first write, published after the last.
; Callers:
;   KOS_DAT_LOAD_WORKING, kos_dat_enter, kos_dat_restore.
;
; Implementation walkthrough:
;   1. Save HL and clear the cache high byte to invalidate its pointer.
;   2. Write eight consecutive entries in ascending order. Each macro
;      reads one image byte, stores the software mirror, then writes DAT.
;   3. Restore the original HL and publish it as the installed identity.
; ----------------------------------------------------------------------
kos_dat_load_working::
	; Phase 1 — Save the pointer and invalidate cached identity.
	push	hl
	xor	a
	ld	(KOS_DAT_CACHED + 1),a
	; Phase 2 — Install each working entry, mirror before hardware OUT.
	DAT_LOAD_ENTRY 0
	inc	hl
	DAT_LOAD_ENTRY 1
	inc	hl
	DAT_LOAD_ENTRY 2
	inc	hl
	DAT_LOAD_ENTRY 3
	inc	hl
	DAT_LOAD_ENTRY 4
	inc	hl
	DAT_LOAD_ENTRY 5
	inc	hl
	DAT_LOAD_ENTRY 6
	inc	hl
	DAT_LOAD_ENTRY 7
	; Phase 3 — Publish identity only after entry 15 is installed.
	pop	hl
	ld	(KOS_DAT_CACHED),hl
	ret
```

## Public ABI record

```c
/**
 * @brief Packed little-endian segment row in a format-4 native EXE.
 *
 * Describes a CODE or DATA payload owned by the containing file. The loader
 * validates the row before allocating the corresponding process object.
 * The 16-byte wire layout is ABI-visible; retain the SDCC size/offset
 * assertions below the declaration. This record describes bytes on disk;
 * it does not own an allocated object or a prepared view.
 *
 * @see exe_validate_segments
 */
struct exe_segment {
    uint8_t id;              /**< Ascending container ID, starting at 1. */
    uint8_t kind;            /**< EXE_SEG_KIND_CODE or EXE_SEG_KIND_DATA. */
    uint16_t image_size;     /**< File payload byte count. */
    uint16_t bss_size;       /**< Zero-filled bytes following the payload. */
    uint8_t zone;            /**< Declared zone ID; 0 for an unbound DATA blob. */
    uint8_t flags;           /**< Must be zero. */
    uint32_t payload_offset; /**< Byte offset in the containing file. */
    uint16_t link_base;      /**< Bound zone base, or 0 for a blob. */
    uint16_t reserved;       /**< Must be zero. */
};
```

Keep exact field declarations and assertions from formats/include/exe.h when
applying the template. Do not introduce host packing changes as documentation.
For internal state also explain its owner, permitted writers, lifetime and state
transitions. Use the exact architecture outline in [STRUCTURE](STRUCTURE.md#architecture-form).


## Python definitions

Use first-statement docstrings with applicable Args, Returns or Yields, Raises,
Side effects and Invariants. L3 adds Algorithm and real in-source phase comments.
Classes use purpose, Attributes, ownership/lifetime and Invariants; methods have
separate contracts. The reviewed production examples below preserve executable
ASTs and illustrate short, moderate, complex and class forms. They demonstrate
contracts against actual tool behavior and do not install comments in tools.


### align

```python
def align(value, boundary):
    """Round an integer up to a multiple of a positive boundary.

    Args:
        value: Integer to round, in the caller's units.
        boundary: Positive integer alignment in the same units.
    Returns:
        Aligned integer; neither input is modified.
    Raises:
        ZeroDivisionError: boundary is zero; positivity is a caller precondition.
    """
    return (value + boundary - 1) // boundary * boundary
```

### _z80_length_table

```python
def _z80_length_table():
    """Build the immutable 256-entry primary-opcode length table.

    Returns:
        Fresh bytes indexed by opcode, with lengths 1, 2 or 3.
    Invariants:
        Entries describe primary opcodes only. The native trace handles prefixes
        and indexed displacement separately; this table is not a full decoder.
    """
    lengths = bytearray(1 for _ in range(256))
    for op in (0x01, 0x11, 0x21, 0x31, 0x22, 0x2A, 0x32, 0x3A,
               0xC2, 0xC3, 0xC4, 0xCA, 0xCC, 0xCD, 0xD2, 0xD4, 0xDA,
               0xDC, 0xE2, 0xE4, 0xEA, 0xEC, 0xF2, 0xF4, 0xFA, 0xFC):
        lengths[op] = 3
    for op in (0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E, 0x36, 0x3E,
               0x10, 0x18, 0x20, 0x28, 0x30, 0x38,
               0xC6, 0xCE, 0xD3, 0xD6, 0xDB, 0xDE, 0xE6, 0xEE,
               0xF6, 0xFE):
        lengths[op] = 2
    return bytes(lengths)
```

### pack_mk2

```python
def pack_mk2(ihx_text, map_text, romfs, memory_inc):
    """Construct the Mk2 ROM image and its placement facts in memory.

    Args:
        ihx_text: Linked Intel HEX text, including cold sets at stride addresses.
        map_text: Link map defining vectors and layout symbols.
        romfs: Recovery-container bytes; must contain at least a ROMFS header.
        memory_inc: Path to the layout declaration file read by mk2_layout.
    Returns:
        (bytes, dict): ROM image and linked/recovery byte and page facts.
    Raises:
        LayoutError: Layout, vectors, linked pages or recovery extents are refused.
        OSError: The layout declaration file cannot be read.
    Side effects:
        Reads memory_inc; creates no output files.
    Invariants:
        The image uses FF fill. Linked bytes are placed in ascending address
        order. No output file is written; main_mk2 owns filesystem publication.
    Algorithm:
        Validate layout and vector contracts before placing linked bytes; map
        cold addresses to physical ROM pages; verify copy/recovery boundaries;
        copy recovery bytes only after their containing region is accepted.
        Failures abandon local buffers, with no filesystem rollback involved.
    """
    # Phase 1: Validate layout and fixed vector identities before placement.
    lay = mk2_layout(memory_inc)
    if lay["KOS_ROMFS_WINDOW_SIZE"] != MK2_PAGE:
        raise LayoutError("the Mk2 store window is one 8 KiB page")
    sets = lay["KOS_COLD_SETS"]
    mem = parse_ihx(ihx_text, top=sets * 0x10000)
    symbols = parse_map_symbols(map_text)
    verify_rst30_stub(mem, symbols)
    verify_im2_guard(mem, symbols)
    if mem.get(0) != 0xF3:
        raise LayoutError("reset vector must begin with DI")
    if symbols.get("_kos_rst30_end") != RST30_VECTOR + 3:
        raise LayoutError("RST 30h vector must be exactly 3 bytes")
    # Phase 2: Establish loaded pages and place linked bytes deterministically.
    loaded = {0, lay["KOS_DAT_COPY_DST_ENTRY"] + 1}
    loaded |= set(range(lay["KOS_NUCLEUS_FIRST_ENTRY"],
                        lay["KOS_NUCLEUS_FIRST_ENTRY"] +
                        lay["KOS_NUCLEUS_ENTRIES"]))
    # Cold set n >= 1 links at n * 10000h + its logical address in the
    # cold entries; its ROM pages follow set 0's.
    cold = lay["KOS_COLD_FIRST_ENTRY"]
    image = bytearray(b"\xFF" * lay["KOS_ROM_IMAGE_SIZE"])
    rom_pages = set()
    for addr in sorted(mem):
        index, logical = addr >> 16, addr & 0xFFFF
        page = logical // MK2_PAGE
        if index == 0:
            if page not in loaded:
                raise LayoutError("linked byte at %04Xh in logical page %d, "
                                  "which the image does not load"
                                  % (addr, page))
            rom = addr
        else:
            if page not in (cold, cold + 1):
                raise LayoutError("cold set %d byte at %05Xh outside the "
                                  "cold entries" % (index, addr))
            rom = (lay["KOS_COLD_FIRST_ROM_PAGE"] + 2 * index +
                   page - cold) * MK2_PAGE + (logical % MK2_PAGE)
        rom_pages.add(rom // MK2_PAGE)
        image[rom] = mem[addr]
    if max(rom_pages) >= lay["KOS_ROM_IMAGE_PAGES"]:
        raise LayoutError("the linked image reaches ROM page %02Xh, past "
                          "its %d pages" % (max(rom_pages),
                                            lay["KOS_ROM_IMAGE_PAGES"]))
    # Phase 3: Check cold-page copy-window ownership before recovery storage.
    for index in range(1, sets):
        first = lay["KOS_COLD_FIRST_ROM_PAGE"] + 2 * index
        if first < lay["KOS_DAT_COPY_SRC_ENTRY"] or \
                first + 1 > lay["KOS_DAT_COPY_DST_ENTRY"]:
            raise LayoutError("cold set %d's ROM pages %02Xh-%02Xh are "
                              "not the copy windows' free pages"
                              % (index, first, first + 1))
    # Phase 4: Refuse invalid recovery extents before copying any payload.
    if not romfs:
        raise LayoutError("recovery.romfs is empty")
    if len(romfs) < ROMFS_HEADER_SIZE:
        raise LayoutError("recovery.romfs is %d bytes, shorter than a ROMFS header" % len(romfs))
    capacity = lay["KOS_ROMFS_CAPACITY"]
    if capacity != lay["KOS_ROMFS_PAGE_COUNT"] * MK2_PAGE:
        raise LayoutError("store capacity is not its pages")
    first = lay["KOS_ROMFS_FIRST_PAGE"] * MK2_PAGE
    if lay["KOS_ROMFS_FIRST_PAGE"] < lay["KOS_ROM_IMAGE_PAGES"] or \
            first + capacity > len(image):
        raise LayoutError("store pages overlap the image or leave the ROM")
    if len(romfs) > capacity:
        raise LayoutError("recovery store is %d bytes, capacity %d"
                          % (len(romfs), capacity))
    # Phase 5: Publish an immutable image and facts only after every check.
    image[first:first + len(romfs)] = romfs
    return bytes(image), {
        "image_bytes": len(mem),
        "romfs_bytes": len(romfs),
        "romfs_first_page": lay["KOS_ROMFS_FIRST_PAGE"],
        "romfs_last_page": lay["KOS_ROMFS_FIRST_PAGE"] +
        max(0, len(romfs) - 1) // MK2_PAGE,
        "romfs_capacity": capacity,
    }
```

### Mk2Residency

```python
class Mk2Residency:
    """Hold parsed region, object and stack-remap policy for Mk2 layout checks.

    Attributes:
        regions: Borrowed mapping of region names to address bounds.
        fixed: Borrowed fixed-object membership collection.
        sets: Borrowed sequence of cold-set member collections.
        driver_api: Borrowed collection of driver-callable object names.
        never: New set of system entries that calls must leave mapped.
        remaps: New list of driver-call remap rows; row objects remain shared.
    Ownership and lifetime:
        The caller retains borrowed inputs. These mutable attributes persist for
        this object's lifetime; the constructor does not validate their schema.
    Invariants:
        region_of checks fixed membership before the cold sets; cold flattens
        sets without mutating them. Each method has a separate contract.
    """

    def __init__(self, regions, fixed, sets, driver_api, never=(),
                 remaps=()):
        """Retain policy inputs, copying only never/remaps containers."""
        self.regions = regions
        self.fixed = fixed
        self.sets = sets
        self.driver_api = driver_api
        self.never = set(never)     # system entries never remapped
        self.remaps = list(remaps)  # driver_call_remaps rows

    @property
    def cold(self):
        """Return a fresh cold-object list in set/member iteration order."""
        return [name for members in self.sets for name in members]

    def region_of(self, stem):
        """Return fixed, the first cold-set index, or None for an unplaced stem.

        The lookup leaves policy collections unchanged. Fixed membership wins
        if caller-supplied collections contain the same stem more than once.
        """
        if stem in self.fixed:
            return "fixed"
        for index, members in enumerate(self.sets):
            if stem in members:
                return index
        return None
```


## Architecture outline

This form follows the schema owned by [STRUCTURE](STRUCTURE.md#architecture-form).
Fill applicable sections with subsystem facts, implementation references and
honest validation limits; the source owns individual routine walkthroughs.

```markdown
# Subsystem name

## 1. Purpose and scope
## 2. Architectural context
## 3. Components and responsibilities
## 4. Interfaces and contracts
## 5. Data and memory model
## 6. Operation and lifecycle
## 7. Invariants and constraints
## 8. Errors, cleanup and recovery
## 9. Performance and resource constraints
## 10. Implementation map
## 11. Validation and acceptance evidence
## 12. Related documentation
```
