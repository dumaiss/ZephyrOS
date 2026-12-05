# -----------------------------------------------------------------------------
# KonaOS EXE program rules.
#
# The generic rule for native KonaOS programs, shared by two users:
#
#   - the OS tree: its own rule file (the SDK directory's exe.mk) sets the
#     in-tree roots and builds libkos from the SDK sources, then includes
#     this file;
#   - the standalone SDK: this file is shipped as
#     kos-sdk-<version>/mk/kos.mk, the prebuilt libkos.lib and crt0.rel
#     come from the SDK's lib/, and a program's Makefile sets
#     KOS_SDK_ROOT to the unpacked SDK before including it.
#
# A program is declared with one line:
#
#     $(eval $(call exe_program,NAME,DIR,SOURCES[,OPT=VALUE ...]))
#
# SOURCES are relative to DIR; .c files go through SDCC and .asm files
# through sdasz80.  The rule links crt0 (unless NO_CRT0=1) and libkos,
# generates the EXE manifest from the link map, and packs and validates
# build/user/NAME.exe.
#
# Each declaration also defines a `NAME` target (`make NAME` packs that
# program), so a program Makefile builds with a plain `make` by listing
# its programs in its `all` target.
#
# Options (defaults in parentheses):
#   STACK=N             child stack bytes (256)
#   SCRATCH=SYM:SIZE    manifest scratch pin (kos_scratch:16)
#   ENTRY=SYMBOL        EXE entry symbol (kos_entry)
#   NO_CRT0=1           do not link crt0; ENTRY names the program's own
#                       entry object (used by the raw-return test child)
#   LOWBASE=ADDR        SDK gate-visible data base (0x0100)
#   CODEBASE=ADDR       program code base (0x015D)
#   SEGMENTS=FILE       JSON list of EXE v2 auxiliary segment
#                       declarations (id/kind/input or area/bss_size); FILE
#                       is a prerequisite and its payload `input` names
#                       resolve against the program's object directory.
#   PLACE=MOD=SEG      pin a source or library member to a named segment
#                       or `permanent`; calls across segments use veneers
#   HEADROOM=N          permanent bytes the placer leaves unused (64)
#   BLOBS=a.bin:b.bin   unbound DATA payload files, at most 32 KiB each;
#                       blob(n) returns the n-th handle for xread
#   ZONES=n=F+C:..      zones (Zephyr-80 Mk2 only; KOS_BOARD=mk1 is an
#                       error): at most four `name=FIRST+COUNT[/code|/data]`
#                       items, each COUNT logical pages from page FIRST
#                       (pages 1-6), a DATA zone unless `/code`, ids 1..4 in
#                       the order given.  The rule writes OBJDIR/zones.h,
#                       on the program's include path: ZONE_<NAME> (the id
#                       for xview), ZONE_<NAME>_BASE, ZONE_<NAME>_SIZE,
#                       ZONE_<NAME>_USE and SEG_<NAME> for each segment.
#                       The manifest declares the zones; the packer refuses
#                       any primary area, the scratch or the stack in a zone
#                       page, naming the zone.
# Native layout options (FARn=, DATAn= and RESIDENT= are refused):
#   OVERLAYS=n@z:..     named CODE segments, each in a declared CODE zone,
#                       ids 1..k in order; PLACE=SRC=n puts a source there
#   DATASEGS=n@z:..     named bound DATA segments (const tables and zeroed
#                       objects), each in a declared DATA zone, ids after
#                       the CODE segments; BLOBS= rows follow them.  An
#                       item naming a CODE zone is a data-only CODE
#                       segment (id after the OVERLAYS, before the DATA
#                       segments): its sources' data, constants and zeroed
#                       storage form its image, which the program shows
#                       with ENTER of its view (sdk.md 6.6)
#   PERMANENT=SRC:SRC   sources that stay permanent with their call closure
#                       (event handlers); PLACE=MOD=permanent pins one
#   PRIVATE=SRC:SRC     sources pinned to a CODE segment (PLACE=SRC=n) whose
#                       data and constants link in that segment; a
#                       reference to them from outside it is refused,
#                       naming the symbol and the referrer
#   STACK_TOP=ADDR      the stack's exclusive top (0xE000), in a permanent
#                       page; the image and BSS lie below the stack
#                       Every module is permanent or in a segment
#                       (tools/exeplace.py --board=mk2, sdk.md 3); a plain
#                       program too large for one permanent run gets a
#                       complete plan (OBJDIR/place/placement.txt).
#   STAGE=1             copy the packed program into $(KOS_MODULES)
#                       (default: $(KOS_BUILD)/modules)
#   INCLUDES=a:b        extra include roots (colon separated), for
#                       program-owned headers only
#   LIBS=a:b            optional SDK libraries in link order (colon
#                       separated); each resolves to
#                       $(EXE_LIB_DIR)/lib<name>.lib and is linked after
#                       the program objects and before libkos
#   TUI_GRID=CxR        the libtui capacity: `tui` in LIBS links the
#                       archive built for that grid (KOS_TUI_GRIDS);
#                       without it, 85x26 (libtui.lib)
#
# `make run` builds one program and runs it in the Zephyr-80 Mk2 emulator
# (tools/exerun.py): it stages the program and its assets into a card
# folder under 8.3 names, starts MAME on a KonaOS image with that folder as
# the card, waits for the shell prompt and types `/fs/<NAME>.EXE`.  Nothing
# else needs the emulator: `all`, the program targets and the packing never
# look for it, and a missing emulator is an error of `make run` alone.
# Settings (defaults in parentheses; paths may hold spaces):
#   KOS_RUN=NAME        the program (the Makefile's only one)
#   KOS_RUN_ARGS=TEXT   its command-line arguments
#   KOS_ASSETS=F[=N] .. files staged beside it, as their 8.3 name or as N
#   KOS_MAME=PATH       the zephyr80 MAME binary (mamepbitz on PATH), or the
#                       emulator bundle's directory, which also supplies the
#                       image, the map and the plugin
#   KOS_FLASH=PATH      the KonaOS flash image (required without a bundle)
#   KOS_OSMAP=PATH      its konaos.map (beside the image), for symbols
#   KOS_CARD=DIR        the card folder ($(KOS_BUILD)/card)
#   KOS_MAME_PLUGINS=DIR  the directory holding the konaos plugin (plugins/
#                       beside the MAME binary)
#   KOS_MAME_ARGS=TEXT  extra MAME options (-debug, -window, ...)
#   KOS_BREAK=SYM ..    symbols to break at (with KOS_MAME_ARGS=-debug)
#   KOS_RUN_EXIT=1      end MAME when the program returns, and fail unless
#                       it did
#
# The roots below are the only place the rule file touches a path; both
# users set them to their own tree before including it, so nothing here
# names a source tree.
# -----------------------------------------------------------------------------

KOS_SDK_ROOT ?= ..
kos_empty :=
kos_space := $(kos_empty) $(kos_empty)
# The SDK and in-tree wrapper select Mk2; clients keep KOS_BOARD_MK2.
-include $(KOS_SDK_ROOT)/mk/board.mk
KOS_BOARD ?= mk2
$(if $(filter $(KOS_BOARD),mk2),,$(error KOS_BOARD must be mk2, not "$(KOS_BOARD)"))
# The libtui capacities: 85x26 is lib/libtui.lib (the default), every
# other one lib/libtui_<grid>.lib.
KOS_TUI_GRIDS := 85x26 128x35
KOS_BUILD    ?= build
KOS_PYTHON   ?= python3
KOS_TOOLS    ?= $(KOS_SDK_ROOT)/tools
KOS_INCLUDE  ?= $(KOS_SDK_ROOT)/include
# The public ABI copy the SDK headers reach as "kos/…".  It is the first
# include root, exactly as in the OS tree, so a quoted "kos/fs.h" inside
# an SDK wrapper header resolves to the ABI header and not to itself.
EXE_ABI_ROOT ?= $(KOS_INCLUDE)/abi
KOS_LIB      ?= $(KOS_SDK_ROOT)/lib
KOS_MODULES  ?= $(KOS_BUILD)/modules
# Every file that defines the program rules: editing one must relink (and,
# where the sources are in-tree, re-archive).
KOS_RULES    ?= $(KOS_SDK_ROOT)/mk/kos.mk

# The library members whose code is reached through function pointers, per
# library name (LIBS=): a member holding a table of function pointers, or
# the target of a pointer stored in the library's data, is called from
# wherever the library's callers run.  SDK libraries are compiled without a
# constant area, so their tables sit in their code and the placer cannot
# see them in the relocations: the SDK declares them here, and every
# placed program that links the library gets them resident.  Add a member
# when its code is reached through a pointer (an address stored in data, a
# table of function pointers handed to another member), not for plain
# calls.  libtui's mouse member is read through tui_mouse_hook; libkres's
# adapters, catalog store and spans are the tables handed to kres_install
# and kres_cache_catalog, kres_mut.rel's and kres_catalog.rel's functions
# are installed as the read path's hooks, and kres_xmem.rel's loader
# window is called through the load descriptor.  MEMBER@CALLER+CALLER
# also names the members that call through MEMBER's pointers, and no
# other: a placed Mk2 program may then pin MEMBER to a CODE segment, and
# its callers go with it (sdk.md 3).  kres_catalog.rel's hooks are called
# by kres_util.rel; kres_xmem.rel's span by kres_catalog.rel and its
# window by kres_load.rel.
KOS_POINTER_MEMBERS_tui  := tui_mouse.rel
KOS_POINTER_MEMBERS_kres := kres_reader.rel kres_mut.rel kres_adapter.rel \
	kres_adapter_mut.rel kres_cache_xmem.rel \
	kres_catalog.rel@kres_util.rel kres_xmem.rel@kres_load.rel+kres_catalog.rel

SDCC    ?= sdcc
SDASZ80 ?= sdasz80
SDLDZ80 ?= sdldz80

EXE_USER_ROOT := $(KOS_BUILD)/user
# The SDK library and startup the program rule links.  The standalone SDK
# ships them prebuilt in lib/; the in-tree wrapper points them at the
# objects it builds from the SDK sources (and keeps the runtime object
# separate).
EXE_CRT0   ?= $(KOS_LIB)/crt0.rel
EXE_LIBKOS ?= $(KOS_LIB)/libkos.lib
# Where a program's LIBS= names resolve.  The standalone SDK ships its
# archives in lib/; the in-tree wrapper points this at the SDK build.
EXE_LIB_DIR ?= $(KOS_LIB)
EXE_RUNTIME ?=

EXE_CFLAGS  := -mz80 -c --nostdinc --Werror -I$(EXE_ABI_ROOT) -I$(KOS_INCLUDE) \
	-DKOS_BOARD_MK2=1
# Header prerequisites.  SDCC emits no dependency
# files through this rule, and the SDK's include surface is exactly the
# public ABI plus the SDK include root and its kos/ headers, so every
# program object depends on that whole set (and on its own directory's
# headers): a stale program object can then never mask a real failure.
EXE_HEADERS := $(wildcard $(EXE_ABI_ROOT)/kos/*.h) $(wildcard $(KOS_INCLUDE)/*.h) \
	$(wildcard $(KOS_INCLUDE)/kos/*.h)
EXE_ASFLAGS := -I$(EXE_ABI_ROOT)

# The program code base the ordinary layout uses: the SDK's gate-visible
# data area (93 bytes at LOWBASE) plus the low window base.  A program
# that reserves a caller buffer or links a larger SDK data area passes
# CODEBASE explicitly.
EXE_DEFAULT_CODEBASE := 0x015D

# $(call exe_program,NAME,DIR,SOURCES,[OPT=VALUE ...]): at most ten options
define exe_program
$(1)_SRC    := $$(addprefix $(2)/,$(3))
$(1)_CSRC   := $$(filter %.c,$$($(1)_SRC))
$(1)_ASMSRC := $$(filter %.asm,$$($(1)_SRC))
$(1)_OBJDIR := $$(EXE_USER_ROOT)/$(1)
$(1)_COBJS  := $$(addprefix $$($(1)_OBJDIR)/,$$(patsubst %.c,%.rel,$$(notdir $$($(1)_CSRC))))
$(1)_AOBJS  := $$(addprefix $$($(1)_OBJDIR)/,$$(patsubst %.asm,%.rel,$$(notdir $$($(1)_ASMSRC))))
$(1)_OBJS   := $$($(1)_COBJS) $$($(1)_AOBJS)
$(1)_OPTS   := $(4) $(5) $(6) $(7) $(8) $(9) $(10) $(11) $(12) $(13)
# The data zones (ZONES=): the generated zones.h is a header of every
# program object, and the option reaches the placer and the manifest.
$(1)_ZONES  := $$(patsubst ZONES=%,%,$$(filter ZONES=%,$$($(1)_OPTS)))
# The Zephyr-80 Mk2 layout options: named segments, permanent roots and
# the stack top.  The Zephyr-80 far layout (FARn=, DATAn=, RESIDENT=) is
# refused there, naming its Mk2 spelling.
$(1)_OVERLAYS := $$(patsubst OVERLAYS=%,%,$$(filter OVERLAYS=%,$$($(1)_OPTS)))
$(1)_DATASEGS := $$(patsubst DATASEGS=%,%,$$(filter DATASEGS=%,$$($(1)_OPTS)))
$(1)_STACKTOP := $$(patsubst STACK_TOP=%,%,$$(filter STACK_TOP=%,$$($(1)_OPTS)))
$(1)_PRIVATE := $$(patsubst %,$$($(1)_OBJDIR)/%.rel,$$(basename $$(notdir $$(subst :, ,$$(patsubst PRIVATE=%,%,$$(filter PRIVATE=%,$$($(1)_OPTS)))))))
$$(foreach n,1 2 3 4,$$(if $$(filter FAR$$(n)=%,$$($(1)_OPTS)),$$(error $(1): FAR$$(n)= is the Zephyr-80 far layout; on Zephyr-80 Mk2 declare a CODE zone and a named overlay: ZONES=exec=4+2/code OVERLAYS=far$$(n)@exec PLACE=<source>=far$$(n))))
$$(foreach n,1 2 3 4,$$(if $$(filter DATA$$(n)=%,$$($(1)_OPTS)),$$(error $(1): DATA$$(n)= is the Zephyr-80 far layout; on Zephyr-80 Mk2 declare a DATA zone and a bound DATA segment: ZONES=<zone>=F+C/data DATASEGS=data$$(n)@<zone> PLACE=<source>=data$$(n))))
$$(if $$(filter RESIDENT=%,$$($(1)_OPTS)),$$(error $(1): RESIDENT= is the Zephyr-80 layout; on Zephyr-80 Mk2 write PERMANENT=$$(patsubst RESIDENT=%,%,$$(filter RESIDENT=%,$$($(1)_OPTS)))))
$(1)_ZONESH := $$(if $$($(1)_ZONES),$$($(1)_OBJDIR)/zones.h,)
$(1)_HEADERS:= $$(EXE_HEADERS) $$(wildcard $(2)/*.h) $$($(1)_ZONESH)
$(1)_RESIDENT := $$(foreach s,$$(subst :, ,$$(patsubst PERMANENT=%,%,$$(filter PERMANENT=%,$$($(1)_OPTS)))),$$($(1)_OBJDIR)/$$(patsubst %.c,%.rel,$$(patsubst %.asm,%.rel,$$(notdir $$(s)))))
$(1)_PINS   := $$(foreach p,$$(subst :, ,$$(patsubst PLACE=%,%,$$(filter PLACE=%,$$($(1)_OPTS)))),$$(if $$(findstring .lib,$$(p)),$$(p),$$($(1)_OBJDIR)/$$(basename $$(word 1,$$(subst =, ,$$(p)))).rel=$$(word 2,$$(subst =, ,$$(p)))))
$(1)_HEADROOM := $$(if $$(filter HEADROOM=%,$$($(1)_OPTS)),--headroom=$$(patsubst HEADROOM=%,%,$$(filter HEADROOM=%,$$($(1)_OPTS))),)
$(1)_STACK  := $$(if $$(filter STACK=%,$$($(1)_OPTS)),$$(patsubst STACK=%,%,$$(filter STACK=%,$$($(1)_OPTS))),256)
$(1)_SCRATCH:= $$(if $$(filter SCRATCH=%,$$($(1)_OPTS)),$$(patsubst SCRATCH=%,%,$$(filter SCRATCH=%,$$($(1)_OPTS))),kos_scratch:16)
$(1)_SCRATCHARG := $$(if $$($(1)_SCRATCH), --scratch $$($(1)_SCRATCH),)
$(1)_SEGMENTS := $$(if $$(filter SEGMENTS=%,$$($(1)_OPTS)),$$(patsubst SEGMENTS=%,%,$$(filter SEGMENTS=%,$$($(1)_OPTS))),)
# The BLOBS payload files: copied into the object directory (the packer
# resolves `input` against it) under `blobs/`, so the manifest never names
# a path outside the build and a payload edit rebuilds the program.
$(1)_BLOBSPECS := $$(foreach opt,$$(filter BLOBS=%,$$($(1)_OPTS)),$$(patsubst BLOBS=%,%,$$(opt)))
$(1)_BLOBRELS := $$(subst :, ,$$($(1)_BLOBSPECS))
$(1)_BLOBCOPIES := $$(addprefix $$($(1)_OBJDIR)/blobs/,$$($(1)_BLOBRELS))
$(1)_SEGARGSRC := $$($(1)_SEGMENTS)
$(1)_SEGMENTSARG := $$(if $$($(1)_SEGARGSRC), --segments $$($(1)_SEGARGSRC),)
$(1)_SEGMENTSDEP := $$(if $$($(1)_SEGARGSRC), $$($(1)_SEGARGSRC),)
$(1)_ENTRY  := $$(if $$(filter ENTRY=%,$$($(1)_OPTS)),$$(patsubst ENTRY=%,%,$$(filter ENTRY=%,$$($(1)_OPTS))),kos_entry)
# The fixed SDK area is 93 bytes (_KOS_SDK_DATA in runtime.asm and the
# gate blocks), so the ordinary layout reserves 0100h-015Ch and starts
# code at 015Dh.  A program that reserves a caller buffer supplies both
# bases explicitly.
$(1)_LOWBASE := $$(if $$(filter LOWBASE=%,$$($(1)_OPTS)),$$(patsubst LOWBASE=%,%,$$(filter LOWBASE=%,$$($(1)_OPTS))),0x0100)
$(1)_CODEBASE := $$(if $$(filter CODEBASE=%,$$($(1)_OPTS)),$$(patsubst CODEBASE=%,%,$$(filter CODEBASE=%,$$($(1)_OPTS))),$$(EXE_DEFAULT_CODEBASE))
$(1)_NOCRT0 := $$(if $$(filter NO_CRT0=1,$$($(1)_OPTS)),1,)
$(1)_STAGE  := $$(if $$(filter STAGE=1,$$($(1)_OPTS)),1,)
$(1)_INC    := $$(if $$(filter INCLUDES=%,$$($(1)_OPTS)),$$(patsubst INCLUDES=%,%,$$(filter INCLUDES=%,$$($(1)_OPTS))),)
$(1)_INCFLAGS := $$(patsubst %, -I%,$$(subst :, ,$$($(1)_INC))) \
	$$(if $$($(1)_ZONES), -I$$($(1)_OBJDIR),)
$(1)_GRID   := $$(patsubst TUI_GRID=%,%,$$(filter TUI_GRID=%,$$($(1)_OPTS)))
$$(if $$($(1)_GRID),$$(if $$(filter $$($(1)_GRID),$$(KOS_TUI_GRIDS)),,$$(error $(1): TUI_GRID=$$($(1)_GRID) is not one of $$(KOS_TUI_GRIDS))))
$(1)_LIBS   := $$(if $$(filter LIBS=%,$$($(1)_OPTS)),$$(patsubst LIBS=%,%,$$(filter LIBS=%,$$($(1)_OPTS))),)
$(1)_LIBFILES := $$(foreach name,$$(subst :, ,$$($(1)_LIBS)),$$(EXE_LIB_DIR)/lib$$(if $$(and $$(filter tui,$$(name)),$$(filter-out 85x26,$$($(1)_GRID))),tui_$$($(1)_GRID),$$(name)).lib)
# The members the SDK declares reached through function pointers, named as
# the placer names a library module: lib<name>.lib(<member>.rel).
$(1)_DECLARED := $$(foreach name,$$(subst :, ,$$($(1)_LIBS)),$$(foreach m,$$(KOS_POINTER_MEMBERS_$$(name)),--declared=lib$$(if $$(and $$(filter tui,$$(name)),$$(filter-out 85x26,$$($(1)_GRID))),tui_$$($(1)_GRID),$$(name)).lib($$(m))))
$(1)_LINKOBJS := $$(if $$($(1)_NOCRT0),,$$(EXE_CRT0)) $$(EXE_RUNTIME) $$($(1)_OBJS)
$(1)_EXE    := $$(EXE_USER_ROOT)/$(1).exe
KOS_PROGRAMS += $(1)

# The program itself is a target of its own name (`make NAME`), so a
# program Makefile lists its programs in its `all` target and `make`
# builds them without naming an output path.
.PHONY: $(1)
$(1): $$($(1)_EXE)

$$($(1)_OBJDIR):
	mkdir -p $$@

ifneq ($$($(1)_ZONES),)
# zones.h is rewritten only when the ZONES= text gives another header, so
# it runs every time and rebuilds its users only after a change.
.PHONY: $$($(1)_ZONESH).force
$$($(1)_ZONESH): $$($(1)_ZONESH).force | $$($(1)_OBJDIR)
	$(KOS_PYTHON) $$(KOS_TOOLS)/exepack.py zones '$$($(1)_ZONES)' $$@ \
	    $$(if $$($(1)_OVERLAYS),--overlays '$$($(1)_OVERLAYS)',) \
	    $$(if $$($(1)_DATASEGS),--datasegs '$$($(1)_DATASEGS)',)
endif

$$($(1)_COBJS): $$($(1)_OBJDIR)/%.rel: $(2)/%.c $$($(1)_HEADERS) \
		| $$($(1)_OBJDIR)
	$(SDCC) $(EXE_CFLAGS) --constseg RCONST $$($(1)_INCFLAGS) -I $(2) -c $$< -o $$@

$$($(1)_AOBJS): $$($(1)_OBJDIR)/%.rel: $(2)/%.asm | $$($(1)_OBJDIR)
	$(SDASZ80) $(EXE_ASFLAGS) $$($(1)_INCFLAGS) -I$(2) -o $$@ $$<

# BLOBS payload files: copied into the object directory, so the manifest
# names a file the packer finds next to the link products and `make` sees
# the payload as a prerequisite.
$$($(1)_OBJDIR)/blobs/%: $(2)/% $$(KOS_RULES) | $$($(1)_OBJDIR)
	@mkdir -p $$(dir $$@)
	cp $$< $$@

$$($(1)_OBJDIR)/$(1).lk: $$($(1)_LINKOBJS) $$($(1)_LIBFILES) $$(EXE_LIBKOS) \
		$$(KOS_RULES) | $$($(1)_OBJDIR)
	{ \
	  printf '%s\n' '-n' '-m' '-w'; \
	  printf '%s\n' '-i $$($(1)_OBJDIR)/$(1).ihx'; \
	  printf '%s\n' '-b _KOS_SDK_DATA = $$($(1)_LOWBASE)'; \
	  printf '%s\n' '-b _CODE = $$($(1)_CODEBASE)'; \
	  printf '%s\n' $$($(1)_LINKOBJS); \
	  $$(if $$($(1)_LIBFILES),for lib in $$($(1)_LIBFILES); do printf '%s\n' "-l $$$$lib"; done;,) \
	  printf '%s\n' '-l $$(EXE_LIBKOS)'; \
	  printf '%s\n' '-e'; \
	} > $$@

# The placer turns the link script into the one actually run: the same
# script for a program that fits its bank, else the placed objects, the
# veneers and the zone bases (tools/exeplace.py).
$$($(1)_OBJDIR)/$(1).link: $$($(1)_OBJDIR)/$(1).lk $$(KOS_TOOLS)/exeplace.py \
		$$($(1)_ZONESH)
	$(KOS_PYTHON) $$(KOS_TOOLS)/exeplace.py link $$< $$($(1)_OBJDIR)/place \
	    $$($(1)_STACK) $$($(1)_RESIDENT) $$(foreach p,$$($(1)_PINS),'$$(p)') \
	    $$(foreach d,$$($(1)_DECLARED),'$$(d)') $$($(1)_HEADROOM) \
	    --board=mk2 \
	    $$(if $$($(1)_ZONES),'--zones=$$($(1)_ZONES)',) \
	    $$(if $$($(1)_OVERLAYS),'--overlays=$$($(1)_OVERLAYS)',) \
	    $$(if $$($(1)_DATASEGS),'--datasegs=$$($(1)_DATASEGS)',) \
	    $$(if $$($(1)_STACKTOP),--stack-top=$$($(1)_STACKTOP),) \
	    $$(foreach p,$$($(1)_PRIVATE),'--private=$$(p)')
	$(SDLDZ80) -f $$($(1)_OBJDIR)/place/placed.lk
	touch $$@

$$($(1)_OBJDIR)/$(1).json: $$($(1)_OBJDIR)/$(1).link $$($(1)_SEGMENTSDEP) \
		$$($(1)_ZONESH)
	$(KOS_PYTHON) $$(KOS_TOOLS)/exemanifest.py $$($(1)_OBJDIR)/$(1).map $$@ \
	    --name $(1).exe --entry $$($(1)_ENTRY) --stack $$($(1)_STACK) \
	    $$($(1)_SCRATCHARG) $$($(1)_SEGMENTSARG) \
	    --placement $$($(1)_OBJDIR)/place/placement.json \
	    $$(if $$($(1)_ZONES),--zones '$$($(1)_ZONES)',) \
	    --stack-top $$(or $$($(1)_STACKTOP),0xE000) \
	    $$(if $$($(1)_BLOBRELS),--blobs $$(subst $$(kos_space),:,$$(addprefix blobs/,$$($(1)_BLOBRELS))),)

$$($(1)_EXE): $$($(1)_OBJDIR)/$(1).json $$($(1)_BLOBCOPIES) \
		$$(KOS_TOOLS)/exepack.py
	$(KOS_PYTHON) $$(KOS_TOOLS)/exepack.py pack $$($(1)_OBJDIR)/$(1).json $$@ \
	    --objdir $$($(1)_OBJDIR) --report $$($(1)_OBJDIR)/$(1).report.json \
	    --board $(KOS_BOARD)
	$(KOS_PYTHON) $$(KOS_TOOLS)/exepack.py validate $$@

ifneq ($$($(1)_STAGE),)
# Recovery images consume their programs from $(KOS_MODULES); stage the
# SDK output there without a second build.
$$(KOS_MODULES)/$(1).exe: $$($(1)_EXE)
	@mkdir -p $$(dir $$@)
	cp $$< $$@
endif
endef

# --- make run ------------------------------------------------------------
KOS_MAME         ?= mamepbitz
KOS_FLASH        ?=
KOS_OSMAP        ?=
KOS_CARD         ?= $(KOS_BUILD)/card
KOS_MAME_PLUGINS ?=
KOS_MAME_ARGS    ?=
KOS_RUN          ?=
KOS_RUN_ARGS     ?=
KOS_ASSETS       ?=
KOS_BREAK        ?=
KOS_RUN_EXIT     ?=
# The program `make run` runs, chosen when the recipe runs (every
# exe_program line has been read by then).
KOS_RUN_NAME = $(or $(KOS_RUN),$(if $(filter 1,$(words $(KOS_PROGRAMS))),$(KOS_PROGRAMS)))

# Defined here, the rule must not become a Makefile's default goal.
kos_default_goal := $(.DEFAULT_GOAL)
.PHONY: run
run:
	$(if $(KOS_RUN_NAME),,$(error make run: choose the program with KOS_RUN=<name> (this Makefile declares: $(KOS_PROGRAMS))))
	$(if $(filter $(KOS_RUN_NAME),$(KOS_PROGRAMS)),,$(error make run: $(KOS_RUN_NAME) is not a program of this Makefile ($(KOS_PROGRAMS))))
	@$(MAKE) --no-print-directory $(KOS_RUN_NAME)
	$(KOS_PYTHON) $(KOS_TOOLS)/exerun.py --exe $(EXE_USER_ROOT)/$(KOS_RUN_NAME).exe \
	    --map $(EXE_USER_ROOT)/$(KOS_RUN_NAME)/$(KOS_RUN_NAME).map \
	    --card "$(KOS_CARD)" --rundir $(KOS_BUILD)/run \
	    --mame "$(KOS_MAME)" --flash "$(KOS_FLASH)" --osmap "$(KOS_OSMAP)" \
	    --plugins "$(KOS_MAME_PLUGINS)" --mame-args "$(KOS_MAME_ARGS)" \
	    --args "$(KOS_RUN_ARGS)" $(foreach a,$(KOS_ASSETS),--asset '$(a)') \
	    $(foreach b,$(KOS_BREAK),--break '$(b)') $(if $(KOS_RUN_EXIT),--exit,)
.DEFAULT_GOAL := $(kos_default_goal)
