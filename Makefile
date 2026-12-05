# KonaOS build for the Zephyr-80 Mk2.
# Native nucleus: build-mk2/. Drivers, programs, recovery store and SDK:
# build-mk2/sys/. KOS_JOBS=1 selects deterministic serialized builds.

SDCC      ?= sdcc
SDASZ80   ?= sdasz80
SDLDZ80   ?= sdldz80
PYTHON    ?= python3

# Parallel by default.  The dependency graph is complete (the
# exe-fixtures stamp declares its loader-fixture prerequisite), so a
# parallel build is race-free; `make KOS_JOBS=1` reproduces the serial
# build byte for byte.  MAKEFLAGS is exported to recursive image targets.
KOS_JOBS  ?= $(shell nproc 2>/dev/null || echo 1)
MAKEFLAGS += -j$(KOS_JOBS)

BUILD := build-mk2/sys
.DEFAULT_GOAL := all
BOARD ?= mk2
ifneq ($(BOARD),mk2)
$(error BOARD must be mk2, not "$(BOARD)")
endif

# --- system selection -------------------------------------
# One systems/<name>.json describes the image this makefile builds: its
# drivers in load order, the program the launcher starts, the store's files
# and the image's C flags.  tools/systemgen.py turns that description into
# the generated inputs under $(BUILD) - system.mk, the ROMFS store manifest,
# the boot manifest drivers.man and one resolved driver manifest per
# selected driver - and validates the schemas, the drivers, the symbolic
# dependencies and the boot setting.
#
# `include` builds the generated file first and restarts make, so every rule
# below sees KOS_DRIVERS, KOS_BOOT_PROGRAM and the object lists it carries.
# Every image is a system file, so `make SYSTEM=fs` builds the filesystem
# image in place and the image targets at the bottom are one line each.
SYSTEM       ?= production
SYSTEM_JSON  := systems/$(SYSTEM).json
SYSTEM_MK    := $(BUILD)/system.mk
SYSTEM_STAMP := $(BUILD)/system.stamp

# Every driver manifest is an input: the resolved copies, the boot manifest
# and the store manifest all derive from them.
DRIVER_MANIFESTS := $(wildcard drivers/*/*.json) \
	$(wildcard tests/*/manifests/*.json) \
	$(wildcard tests/target/*/manifests/*.json)

$(SYSTEM_STAMP): $(SYSTEM_JSON) tools/systemgen.py $(DRIVER_MANIFESTS) \
		| $(BUILD)
	$(PYTHON) tools/systemgen.py $(SYSTEM_JSON) $(BUILD) $(SYSTEM_GEN_FLAGS)
	touch $@

# The generated file the build includes: the empty recipe makes make restart
# after the generator ran, which is what brings KOS_DRIVERS into this make.
$(SYSTEM_MK): $(SYSTEM_STAMP) ;

include $(SYSTEM_MK)

# Audience-specific native platform roots.
include platform/zephyr80mk2/config.mk
KOS_BOARD_ASFLAGS.mk2 := $(KOS_MK2_PLATFORM_ASFLAGS) -Ikernel/memory/mk2
ASFLAGS := $(KOS_BOARD_ASFLAGS.mk2) -Itests/target/include
KOS_PHASE_FLAGS ?=

# The standalone SDK release version (`make sdk`).
include config/sdk.mk

# The image-name suffix of each system: the image targets keep their names
# and build into their own directory, build-<image>/konaos<PK_SUFFIX>.bin.
SYSTEM_SUFFIX.console-serial := -console-serial-selftest
SYSTEM_SUFFIX.console-serial-missing := -console-serial-fail-selftest
SYSTEM_SUFFIX.console-init-fail := -driver-init-fail-selftest
SYSTEM_SUFFIX.fs := -fs-selftest
SYSTEM_SUFFIX.ipc := -ipc-selftest
SYSTEM_SUFFIX.ns := -ns-selftest
SYSTEM_SUFFIX.xmem := -xmem-selftest
SYSTEM_SUFFIX.helloworld := -helloworld
SYSTEM_SUFFIX.boot-missing := -boot-missing-selftest
SYSTEM_SUFFIX.boot-corrupt := -boot-corrupt-selftest
# The image-name suffix, after the table above: an immediate assignment
# cannot see the rows that follow it.
PK_SUFFIX := $(SYSTEM_SUFFIX.$(SYSTEM))

# The required-console failure store: the serial
# variant's set and boot manifest, with the console image left out of the
# store.  The name stays in drivers.man, so the loader's lookup fails and
# the boot must stop explicitly on the early console (5.3) instead of
# falling back.
SYSTEM_OMIT.console-serial-missing := --omit-image console-serial
# The missing-boot-program store: the boot setting names shell.exe and the
# packed store does not carry it, so the launcher's failure path falls back
# to the monitor.
SYSTEM_OMIT.boot-missing := --omit-store shell.exe
# The generator's own flags, after the table above.
SYSTEM_GEN_FLAGS := $(SYSTEM_OMIT.$(SYSTEM))

.PHONY: all test check check-fast clean sim-core mod-test romfs-test exe-test \
 monitor-test ioc-test hid-test v9958-test sdk acceptance-images \
 console-serial-selftest fs-selftest ns-selftest ipc-selftest xmem-selftest \
 helloworld-image phase-image boot-fallback-selftest mk2 mk2boot mk2trans mk2proc

all: mk2

$(BUILD):
	mkdir -p $@

# --- MOD modules (host-built, packed, embedded per-image catalogs) ----------
# Every image packs its own module directory ($(BUILD)/modules): the packed
# bytes are deterministic, so the same bytes reappear in any placement
# build, and an image that boots a *different* resident-driver set or
# carries its own fixtures cannot disturb another image's store.  The
# production modules live under build-mk2/sys/modules/.  Each image embeds the boot module plus (in self-test builds) the
# fixtures through a generated assembly blob emitted by tools/modpack.py.

MODULES   := $(BUILD)/modules
# Every module sees the shared driver-facing roots and its own driver
# directory context; no sibling driver's private path and no `.` (package
# 46 T3).  A driver's local headers resolve through same-directory quote
# includes.
MOD_CFLAGS := -mz80 -c --nostdinc --Werror $(KOS_SDCC_OPT) \
              -I abi -I drivers/include -I platform/zephyr80mk2/public \
              -I $(BUILD) -I drivers/sio

$(MODULES):
	mkdir -p $@

# --- bank-6 resident drivers ------------------------------
# The SIO, IOC, HID, V9958 and console driver stacks are bank-6 drivers:
# each is packed as a driver image (MOD module_type 2) into the recovery
# store, listed by the boot manifest `drivers.man` (KOS_DRIVERS, in load
# order) and installed in the native DAT driver domain by the loader
# (kernel/driver/driver_loader.c). The hot tier is _CODE with
# its BSS in the _DRIVER_IO address range 8000h-BFFFh; the boot
# tier is _BOOT/_BOOT_DATA, and the V9958 font is a bulk segment the
# run-time display reset re-reads through the nucleus bulk copy.
#
# The driver cores (sio.c, ioc.c, hid.c, v9958.c) hold the device logic;
# the *_proto.c halves own the protocol dispatch and
# init, the *_boot.c halves the boot tier.  Every image is a separate
# object set, so each packed byte is identical across placement builds.
DRV_CFLAGS := -mz80 -c --nostdinc --Werror $(KOS_SDCC_OPT) \
              -I abi -I drivers/include -I platform/zephyr80mk2/public \
              -I $(BUILD)
# The phase instrument's C half: the same switch the kernel build gets
# (KOS_PHASE_FLAGS is empty unless the phase-image sub-make sets it).
DRV_CFLAGS += $(KOS_PHASE_FLAGS)
DRV_HOT    := $(DRV_CFLAGS) --codeseg CODE --dataseg DRIVER_IO
DRV_BOOT   := $(DRV_CFLAGS) --codeseg BOOT --dataseg BOOT_DATA

$(MODULES)/sio.rel: drivers/sio/sio.c drivers/sio/sio.h \
		drivers/include/driver.h kernel/include/platform.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/sio_io.rel: drivers/sio/sio_io.asm \
		platform/zephyr80mk2/public/hardware.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

$(MODULES)/sio_driver.rel: drivers/sio/sio_proto.c drivers/sio/sio.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) \
		platform/zephyr80mk2/public/hardware.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/sio_boot.rel: drivers/sio/sio_boot.c drivers/sio/sio.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) | $(MODULES)
	$(SDCC) $(DRV_BOOT) $< -o $@

$(MODULES)/ioc.rel: drivers/ioc/ioc.c drivers/ioc/ioc_driver.h \
		drivers/include/ioc_phases.h \
		drivers/include/ioc_phases_clock.h \
		drivers/ioc/ioc_proto.h drivers/include/ioc.h \
		drivers/include/ioc_protocol.h \
 kernel/include/platform.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

# The read-path instrument's assembly switch.  sdasz80 is given no way to
# define a symbol, so the build materializes KOS_PHASE_FLAGS as an
# assignment the bulk loop's source includes (`.if ioc_phase_build`): 0
# for every shipped build, 1 only in the sub-make `phase-image` runs.  The
# value is derived from the same variable the C half consumes, so the two
# halves of the instrument cannot be switched on separately.
$(BUILD)/ioc_phase_build.inc:
	@mkdir -p $(dir $@)
	@printf 'ioc_phase_build = %s\n' $(if $(KOS_PHASE_FLAGS),1,0) > $@

$(MODULES)/ioc_io.rel: drivers/ioc/ioc_io.asm \
		platform/zephyr80mk2/public/hardware.inc \
		$(BUILD)/ioc_phase_build.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -I$(BUILD) -o $@ $<

$(MODULES)/ioc_driver.rel: drivers/ioc/ioc_proto.c \
		drivers/ioc/ioc_driver.h drivers/ioc/ioc_proto.h \
		drivers/include/ioc.h drivers/include/ioc_protocol.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/ioc_boot.rel: drivers/ioc/ioc_boot.c drivers/ioc/ioc_driver.h \
		drivers/include/ioc_phases_clock.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) | $(MODULES)
	$(SDCC) $(DRV_BOOT) $< -o $@

$(MODULES)/timer.rel: drivers/timer/timer.c \
		drivers/include/driver.h \
		platform/zephyr80mk2/public/hardware.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/timer_io.rel: drivers/timer/timer_io.asm \
		platform/zephyr80mk2/public/hardware.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

$(MODULES)/timer_driver.rel: drivers/timer/timer_proto.c \
		drivers/include/driver.h abi/kos/protocol.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/timer_boot.rel: drivers/timer/timer_boot.c \
		platform/zephyr80mk2/public/hardware.h | $(MODULES)
	$(SDCC) $(DRV_BOOT) $< -o $@

# The sound card's hot image: protocol and lifecycle in C, every E0h-E4h
# access (the reset and the write loop) in one assembly file.  Its 64-byte
# DRIVER_IO batch is the copy_in target, so one write call carries up to
# 32 pairs.
$(MODULES)/sound_io.rel: drivers/sound/sound_io.asm \
		platform/zephyr80mk2/public/hardware.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

$(MODULES)/sound_driver.rel: drivers/sound/sound_proto.c \
		drivers/include/driver.h abi/kos/protocol.h abi/kos/ksound.h \
		abi/kos/ipc.h abi/kos/errno.h \
		platform/zephyr80mk2/public/hardware.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

# The controller latches' image: the dispatch and its two latch reads,
# all in one assembly file and all hot.
$(MODULES)/joy_io.rel: drivers/joy/joy_io.asm \
		platform/zephyr80mk2/public/hardware.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

$(MODULES)/hid.rel: drivers/hid/hid.c drivers/hid/hid_driver.h \
		drivers/include/ioc_protocol.h \
		drivers/include/ioc.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) \
		kernel/include/platform.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/v9958.rel: drivers/v9958/v9958.c drivers/v9958/v9958_driver.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) \
		abi/kos/console_render.h kernel/include/platform.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/v9958_io.rel: drivers/v9958/v9958_io.asm \
		platform/zephyr80mk2/public/hardware.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

$(MODULES)/v9958_driver.rel: drivers/v9958/v9958_proto.c \
		drivers/v9958/v9958_driver.h \
		drivers/include/driver.h $(DRV_PROTOCOL_H) \
		abi/kos/console_render.h abi/kos/kvideo.h \
		platform/zephyr80mk2/public/hardware.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/v9958_boot.rel: drivers/v9958/v9958_boot.c \
		drivers/v9958/v9958_driver.h drivers/include/driver.h \
		$(DRV_PROTOCOL_H) | $(MODULES)
	$(SDCC) $(DRV_BOOT) $< -o $@

# The V9958 mapped segment: the pinned CP850 6x8 font in the renderer's
# scanline-major page layout (tools/fontpack.py paged, from the same
# reviewable .inc asset as the ROMFS DATA copy) and the expansion pages.
$(MODULES)/v9958_font_pages.inc: drivers/v9958/assets/font_cp850_6x8.inc \
		tools/fontpack.py | $(MODULES)
	$(PYTHON) tools/fontpack.py paged $< $@

$(MODULES)/v9958_font.rel: drivers/v9958/v9958_font.asm \
		$(MODULES)/v9958_font_pages.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -I$(MODULES) -o $@ $<

# The two build-selected CONSOLE drivers are one source compiled twice
#: the production HID-input/VIDEO-output image and the
# SERIAL image.  Each packed container names its own object.
$(MODULES)/console-v9958-hid.rel: drivers/console/console_proto.c \
		drivers/include/driver.h abi/kos/protocol.h \
		abi/kos/errno.h abi/kos/console_render.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

$(MODULES)/console-serial.rel: drivers/console/console_proto.c \
		drivers/include/driver.h abi/kos/protocol.h \
		abi/kos/errno.h abi/kos/console_render.h | $(MODULES)
	$(SDCC) $(DRV_HOT) -DKOS_CONSOLE_SERIAL=1 $< -o $@

# The filesystem driver's hot image, bank-6 driver code.  Its read-ahead
# ring, the cache bookkeeping and the handle pools are `_DRIVER_IO`; the IOC
# dependency is host-resolved at pack time (`depends`).
$(MODULES)/iocfat.rel: drivers/iocfat/iocfat.c \
		drivers/include/ioc_phases.h \
		drivers/include/ioc_phases_clock.h \
		drivers/include/driver.h drivers/include/ioc.h \
		abi/kos/fs.h abi/kos/object.h abi/kos/protocol.h \
		abi/kos/errno.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@

# The block cache's storage: BSS in the driver's boot/bulk segment, reached only through the nucleus's bulk_read/bulk_write.
$(MODULES)/iocfat_cache.rel: drivers/iocfat/iocfat_cache.asm | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

# The listing memo: its table, filling and lookup.
$(MODULES)/iocfat_memo.rel: drivers/iocfat/iocfat_memo.asm | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

# The block cache's file records: finding or making one per open.
$(MODULES)/iocfat_cfile.rel: drivers/iocfat/iocfat_cfile.asm | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

# The truncate operation and the extending-write size note: hand-written
# so their 32-bit compares stay inside the driver hot budget.
$(MODULES)/iocfat_trunc.rel: drivers/iocfat/iocfat_trunc.asm | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

# The read path: the command exchange, the transfers, the read-ahead
# rings and the file read (the phase instrument's switch included).
$(MODULES)/iocfat_read.rel: drivers/iocfat/iocfat_read.asm \
		$(BUILD)/ioc_phase_build.inc | $(MODULES)
	$(SDASZ80) $(ASFLAGS) -I$(BUILD) -o $@ $<

$(MODULES)/sdcc_indirect_calls.rel: drivers/runtime/sdcc_indirect_calls.asm \
		| $(MODULES)
	$(SDASZ80) $(ASFLAGS) -o $@ $<

# The image's driver set: the load order the system file declares.  Every
# driver's image is <id>.mod in this build's module directory, packed from
# the resolved manifest tools/systemgen.py wrote for it.  The packer links
# each image at its final bank-6 address against the whole set it is loaded
# with (--set, in load order): the tier plan, the endpoint numbers and the
# inter-driver dependencies are all host-computed, so every image of one
# build must see the same set, and every pack reads the whole set's objects
# ($(KOS_DRIVER_OBJECTS), from the system file).
DRV_SET_MODS := $(addprefix $(MODULES)/,$(addsuffix .mod,$(KOS_DRIVERS)))
DRV_PACK_SET := $(addprefix $(BUILD)/drivers/,$(addsuffix .json,$(KOS_DRIVERS)))

# One image per selected driver; the report carries the symbol offsets the
# replays read the boot markers and the placements through.
define drv_pack_rule
$(MODULES)/$(1).mod: $(BUILD)/drivers/$(1).json $(KOS_DRIVER_OBJECTS) \
		$(DRV_PACK_SET) tools/modpack.py | $(MODULES)
	$(PYTHON) tools/modpack.py pack $(BUILD)/drivers/$(1).json $$@ \
		--objdir $(MODULES) --set $(DRV_PACK_SET) \
		--report $(MODULES)/$(1).report.json

endef
$(foreach drv,$(KOS_DRIVERS),$(eval $(call drv_pack_rule,$(drv))))

# ROMFS font asset (DATA): the reviewable .inc source is the pinned
# reference font; fontpack.py verifies the exact 2048 bytes and the
# pinned SHA-256 before emitting the deterministic binary.
$(MODULES)/v9958-6x8.font: drivers/v9958/assets/font_cp850_6x8.inc \
		tools/fontpack.py | $(MODULES)
	$(PYTHON) tools/fontpack.py $< $@

# libgfx's built-in font: the same pinned asset as a C byte list the
# const table (user/sdk/gfx/src/gfx_font.c) includes.  The path is
# spelled out: this rule sits before exe.mk defines EXE_SDK_BUILD.
$(BUILD)/user/sdk/gfx/font_builtin.inc: \
		drivers/v9958/assets/font_cp850_6x8.inc tools/fontpack.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/fontpack.py table $< $@

# libgfx's built-in 4x6 font: the pinned 4x6 asset as a C byte list the
# const table (user/sdk/gfx/src/gfx_font4.c) includes.
$(BUILD)/user/sdk/gfx/font4_builtin.inc: \
		drivers/v9958/assets/font_cp850_4x6.inc tools/fontpack.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/fontpack.py table4x6 $< $@

# --- native user programs (SDK) ------------------------
# Every EXE is built by one exe_program line from user/sdk/exe.mk.  The
# sources compile with exactly -I abi -I user/sdk/include plus their own
# directory (extended only by explicit test-owned INCLUDES), crt0 and libkos
# are linked, the manifest is generated from the link map, and exepack packs
# and validates build-mk2/sys/user/<name>.exe.  STAGE=1 additionally copies the
# result to build-mk2/sys/modules, which the recovery manifests consume.

include user/sdk/exe.mk

# Explicit simulator probe; omitted from production targets and stores.
# On Zephyr-80 Mk2 the probe's object rows use views in the zone `view`.
$(eval $(call exe_program,perf_probe,tests/perf,probe.c,STACK=512,\
	ZONES=view=4+2))
$(eval $(call exe_program,perf_printf,tests/perf,printf.c,STACK=512))
.PHONY: perf-probe
perf-probe: $(EXE_USER_ROOT)/perf_probe.exe $(EXE_USER_ROOT)/perf_printf.exe

# The helloworld sub-project declares its own demos (one exe_program line
# per program) next to their sources.
include user/helloworld/Makefile

# The monitor calls the SDK's diag wrappers (`diag_mem_read`, ...) and the
# SDK's diag header is the only place they are declared: `kos.h` does not
# include it, so the monitor names the SDK's diag
# directory, which `"diag.h"` resolves to.
$(eval $(call exe_program,monitor,user/monitor,\
	monitor.c monitor_exec.c monitor_mem.c monitor_io.c hexfmt.c \
	hexdump.c status.c,\
	STACK=512,STAGE=1,INCLUDES=user/sdk/include/kos))

# The native shell: `/system/shell.exe`, the production boot program and
# an ordinary SDK program with no far code.  STAGE=1 puts the packed
# program where a system file's store consumes it, beside its monitor.
$(eval $(call exe_program,shell,user/shell,\
	main.c parse.c path.c lookup.c builtin.c fscmd.c banner.c logo.c,\
	STACK=512,STAGE=1,INCLUDES=user/sdk/include/kos))

# The device-release outcome program: tests/test_device_release.py starts
# it from the monitor or the shell with one mode tail.  It holds the card
# copy, so it is named on the default target beside the shell.
$(eval $(call exe_program,devtest,tests/device,\
	devtest.c,STACK=256,INCLUDES=user/sdk/include/kos))

all: $(EXE_USER_ROOT)/devtest.exe

$(eval $(call exe_program,exetest,tests/target/process,\
	exetest.c exetest_sp.asm,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include))

# EXE v2 loader-outcome programs (test only): the
# exe2 image's process selftest runs them to prove the 4.8 zero-only rule
# (BSS zeroed, bank not cleared), the DATA-segment wiring and the
# container-over-64-KiB path.  exe2seg and exe2big attach DATA segment
# payloads through SEGMENTS=; the payload files are generated next to the
# program's manifest so the packer resolves them against --objdir.
EXE2_SEG_DIR := $(EXE_USER_ROOT)/exe2seg
EXE2_BIG_DIR := $(EXE_USER_ROOT)/exe2big

$(EXE2_SEG_DIR)/exe2seg.segments.json: tests/subsys/gen_exe2_segments.py
	$(PYTHON) tests/subsys/gen_exe2_segments.py seg $(EXE2_SEG_DIR)

$(EXE2_BIG_DIR)/exe2big.segments.json: tests/subsys/gen_exe2_segments.py
	$(PYTHON) tests/subsys/gen_exe2_segments.py big $(EXE2_BIG_DIR)

$(eval $(call exe_program,exe2probe,tests/target/process,\
	exe2probe.c,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include))

$(eval $(call exe_program,persona,tests/target/process,\
	persona.c,STACK=256))

$(eval $(call exe_program,xobject,tests/target/process,\
	xobject.c,STACK=384))

$(eval $(call exe_program,xzone,tests/target/process,\
	xzone.c,STACK=384))

# The placed data-zone probe: ZONES= is a Zephyr-80 Mk2 option.  Its
# helpers run in a CODE segment at 8000h, beside the data zone.
$(eval $(call exe_program,zview,tests/target/process,\
	zview.c zview_home.c zview_bulk.asm,STACK=384,\
	ZONES=buf=2+1:exec=4+2/code,OVERLAYS=home@exec,\
	PLACE=zview_home.c=home))
$(eval $(call exe_program,zaccept,tests/target/process,\
	zaccept.c,STACK=384,ZONES=wide=2+2:narrow=5+1))
# The executable-zone acceptance programs (tests/test_exec_zones.py): a
# data zone and two CODE zones with three segments; and the low-stack
# 16/40/8 layout.
$(eval $(call exe_program,ezaccept,tests/target/process,\
	ezaccept.c ezaccept_ev.c ezaccept_a.c ezaccept_b.c ezaccept_c.c,\
	STACK=512,PERMANENT=ezaccept_ev.c,\
	ZONES=dat=1+2:exb=3+1/code:exa=4+2/code,\
	OVERLAYS=ova@exa:ovb@exa:ovc@exb,\
	PLACE=ezaccept_a.c=ova:ezaccept_b.c=ovb:ezaccept_c.c=ovc))
$(eval $(call exe_program,ezlow,tests/target/process,\
	ezlow.c,STACK=512,STACK_TOP=0x4000,ZONES=story=2+5))
# A data-only CODE segment ENTERed by permanent code.
$(eval $(call exe_program,ezdyn,tests/target/process,\
	ezdyn.c ezdyn_d.c,STACK=512,ZONES=dz=4+2/code,\
	DATASEGS=zdyn@dz,PLACE=ezdyn_d.c=zdyn))

$(eval $(call exe_program,exe2seg,tests/target/process,\
	exe2seg.c,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include,\
	SEGMENTS=$(EXE2_SEG_DIR)/exe2seg.segments.json))

$(eval $(call exe_program,exe2big,tests/target/process,\
	exe2big.c,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include,\
	SEGMENTS=$(EXE2_BIG_DIR)/exe2big.segments.json))

# Filesystem outcome programs: the checks
# the image boots (`KOS_BOOT_PROGRAM=/system/fs_selftest.exe`) and the child
# it SYS_EXECs.  Both are ordinary SDK programs.
$(eval $(call exe_program,fs_selftest,tests/fs,\
	fs_selftest.c,STACK=384,STAGE=1))

$(eval $(call exe_program,fs_child,tests/fs,\
	fs_child.c,STACK=192,STAGE=1))

# Device-event outcome program: the `fs` image's `/system/events.exe`,
# run from the monitor's X.  It is the event mechanism's replay window
# (watch / loop / run / exit modes), so it lives in the filesystem image,
# which has the console, the card and now the timer driver.
$(eval $(call exe_program,events,tests/events,\
	events.c,STACK=384,STAGE=1))

# The I/O bench: the filesystem image's `/system/iobench.exe`, run from
# the monitor's X (`make fs-selftest` replays it), and a copy on the card
# for the bench runs the owner reads, so the default target builds it
# beside the other card programs.  It measures one row per I/O pattern
# with the TIMER clock and prints min/mean/max T-states per call.
$(eval $(call exe_program,iobench,tests/bench,\
	iobench.c,STACK=384,STAGE=1))

# The direct-text spike: the same mixed text through the console and
# through four direct-write renderers (font in CPU RAM, glyph bytes OUT
# to the data port).  Like READPH below it is not part of the default
# store; the owner carries TEXTBENCH.EXE on a card next to the image.
$(eval $(call exe_program,textbench,tests/bench,\
	textbench.c textbench_render.asm,STACK=384,STAGE=1))
# The renderers' assembly includes the pinned font asset (one source for
# the font).
textbench_INCFLAGS := -Idrivers/v9958/assets
$(EXE_USER_ROOT)/textbench/textbench_render.rel: \
		drivers/v9958/assets/font_cp850_6x8.inc

all: $(EXE_USER_ROOT)/iobench.exe

# The read-path measurement program (`make phase-image` builds it beside
# the instrumented image; the owner carries it on a card as READPH.EXE -
# the FAT 8.3 namespace cannot hold the source's name - and runs
# `readph BIG.BIN`).  It fetches the phase table the instrumented
# provider keeps and prints min/mean/max per phase; see its own header.
$(eval $(call exe_program,readphase,tests/perf,\
	readphase.c,STACK=384))

all: $(EXE_USER_ROOT)/readphase.exe

# The vertical-blank event outcome program: a card program the production
# replay runs from the shell (tests/test_vblank.py), in no store.
$(eval $(call exe_program,vblank,tests/vblank,\
	vblank.c,STACK=256,STAGE=1))

all: $(EXE_USER_ROOT)/vblank.exe

# The sound-driver outcome program: a card program the production replay
# runs from the shell (tests/test_sound.py), in no store.
$(eval $(call exe_program,sound,tests/sound,\
	sound.c,STACK=384,STAGE=1))

all: $(EXE_USER_ROOT)/sound.exe

# The real-time interrupt outcome program: a card program the production
# replay runs from the shell (tests/test_rt.py), in no store.
$(eval $(call exe_program,rt,tests/rt,\
	rt.c rt_handler.asm,STACK=384,STAGE=1))

all: $(EXE_USER_ROOT)/rt.exe

# The serial-hold outcome program: a card program the production replay
# runs from the shell (tests/test_serial.py), in no store.
$(eval $(call exe_program,serial,tests/serial,\
	serial.c,STACK=384,STAGE=1))

all: $(EXE_USER_ROOT)/serial.exe

# The sound-series harness self-test (tests/snd): writes marker ticks
# through sound_out that tests/snd_harness.py splits and times.
$(eval $(call exe_program,sndprobe,tests/snd,\
	sndprobe.c sndprobe_delay.asm,STACK=384))

all: $(EXE_USER_ROOT)/sndprobe.exe

# The libsnd outcome program: a card program the sound-series replays
# run from the shell (tests/test_snd.py).  `LIBS=snd` links libsnd
# after the program objects, before libkos; the private header names the
# engine counters the catchup mode reports.
$(eval $(call exe_program,sndtest,tests/snd,\
	sndtest.c sndtest_put.asm,STACK=384,LIBS=snd,INCLUDES=user/sdk/snd/src))

all: $(EXE_USER_ROOT)/sndtest.exe

# The libsnd PCM outcome program (tests/test_snd_pcm.py).
$(eval $(call exe_program,sndpcm,tests/snd,sndpcm.c,STACK=384,LIBS=snd))

all: $(EXE_USER_ROOT)/sndpcm.exe

$(eval $(call exe_program,ztrkres,tests/snd,\
	ztrloadkres.c,STACK=384,LIBS=snd:kres,INCLUDES=user/sdk/snd/src))

all: $(EXE_USER_ROOT)/ztrkres.exe

# The reader outcome programs (tests/reader): readertest runs the four
# adapters over a card fixture, readermap links the memory adapter
# alone (tests/test_reader.py checks both maps).
$(eval $(call exe_program,readertest,tests/reader,\
	readertest.c,STACK=384,LIBS=kres))

all: $(EXE_USER_ROOT)/readertest.exe

$(eval $(call exe_program,readermap,tests/reader,\
	readermap.c,STACK=384))

all: $(EXE_USER_ROOT)/readermap.exe

# The graphics foundation outcome program: a card program the graphics
# replays run from the shell (tests/test_gfx.py), in no store.
# `LIBS=gfx` links libgfx after the program objects, before libkos.
$(eval $(call exe_program,gfxtest,tests/gfx,\
	gfxtest.c,STACK=384,LIBS=gfx))

# The placement probe (tests/test_exeplace.py): sources pinned to every
# zone, so each kind of crossing goes through a veneer.  Zephyr-80 only:
# the Mk2 placement probes are the ezaccept programs.

all: $(EXE_USER_ROOT)/gfxtest.exe

# The KRES KonaOS edition outcome programs: card programs the KRES
# native replays run from the shell (tests/test_kres_native.py), in no
# store.  `LIBS=kres` links libkres after the program objects, before
# libkos.  krestest installs the full adapter; kresread installs the
# read side only, and its map proves a reader links no mutation
# member.
$(eval $(call exe_program,krestest,tests/kres,\
	krestest.c,STACK=384,LIBS=kres))
$(eval $(call exe_program,kresread,tests/kres,\
	kresread.c,STACK=384,LIBS=kres))
# kresload: the catalog cache and the stepwise loader, a reader; on
# Zephyr-80 Mk2 its XMEM loader views an object in the zone `view`.
$(eval $(call exe_program,kresload,tests/kres,\
	kresload.c,STACK=384,LIBS=kres,ZONES=view=4+1))

all: $(EXE_USER_ROOT)/krestest.exe $(EXE_USER_ROOT)/kresread.exe \
	$(EXE_USER_ROOT)/kresload.exe

# The TUI SDK outcome program: a card program the TUI replays run from the
# shell, in no store.  `LIBS=tui_widgets:tui` links the widget archive
# before its core dependency and both after the program objects, before
# libkos.  The core probe uses only `libtui`, so its map proves the key,
# region and widget members stay out of a screen-only program.  The
# 85-column fast-path modes live in tui_modes.c; the wide-capacity build
# links a stub instead, so its larger cell map stays inside the outcome
# program's data window.
$(eval $(call exe_program,tui_test,tests/tui,\
	tui_test.c tui_modes.c tui_puttext.c,STACK=256,LIBS=tui_widgets:tui))
# The same outcome program built for the wide capacity (TUI_GRID=128x35):
# its `gridsize` and `shift` modes prove the archive the option selects.
$(eval $(call exe_program,tui_wide,tests/tui,\
	tui_test.c tui_modes_stub.c,STACK=256,LIBS=tui_widgets:tui,TUI_GRID=128x35))
# The puttext equivalence mode on the wide capacity: its own program,
# since tui_wide has no room left for it.
$(eval $(call exe_program,tui_putwide,tests/tui,\
	tui_putwide.c tui_puttext.c,STACK=256,LIBS=tui,TUI_GRID=128x35))

$(eval $(call exe_program,tui_core_probe,tests/tui,\
	tui_core_probe.c,STACK=256,LIBS=tui))

$(eval $(call exe_program,tui_widget_probe,tests/tui,\
	tui_widget_probe.c,STACK=256,LIBS=tui_widgets:tui))

# The mouse outcome program: tui_mouse_enable, the events through the key
# loop and the clickable runners, driven by the scripted controller.
$(eval $(call exe_program,tui_mprobe,tests/tui,\
	tui_mprobe.c,STACK=256,LIBS=tui_widgets:tui))

# The mouse probe placed (tests/test_exeplace.py): tui_mplaced pins the
# libtui mouse member resident with the parentheses written as they are;
# tui_mdeclared pins only its own source, so the SDK's declaration of the
# member is what keeps it resident.
$(eval $(call exe_program,tui_mplaced,tests/tui,\
	tui_mprobe.c,STACK=256,LIBS=tui_widgets:tui,\
	PLACE=libtui.lib(tui_mouse.rel)=permanent))
$(eval $(call exe_program,tui_mdeclared,tests/tui,\
	tui_mprobe.c,STACK=256,LIBS=tui_widgets:tui,\
	ZONES=exec=4+2/code,OVERLAYS=probe@exec,PLACE=tui_mprobe.c=probe))

all: $(EXE_USER_ROOT)/tui_test.exe $(EXE_USER_ROOT)/tui_core_probe.exe \
	$(EXE_USER_ROOT)/tui_widget_probe.exe $(EXE_USER_ROOT)/tui_wide.exe \
	$(EXE_USER_ROOT)/tui_putwide.exe $(EXE_USER_ROOT)/tui_mprobe.exe \
	$(EXE_USER_ROOT)/tui_mplaced.exe $(EXE_USER_ROOT)/tui_mdeclared.exe

# Standalone SDK TUI and graphics examples, built in-tree for the
# simulator acceptance only.  They are not added to any store.
$(eval $(call exe_program,tui_demo,user/sdk/examples,\
	tui_demo.c,STACK=512,LIBS=tui))
$(eval $(call exe_program,tui_keys,user/sdk/examples,\
	tui_keys.c,STACK=512,LIBS=tui))
$(eval $(call exe_program,tui_dialog,user/sdk/examples,\
	tui_dialog.c,STACK=512,LIBS=tui_widgets:tui))
$(eval $(call exe_program,tui_mouse,user/sdk/examples,\
	tui_mouse.c,STACK=512,LIBS=tui_widgets:tui))
$(eval $(call exe_program,gfx_mouse,user/sdk/examples,\
	gfx_mouse.c,STACK=256,LIBS=gfx))

all: $(EXE_USER_ROOT)/tui_demo.exe $(EXE_USER_ROOT)/tui_keys.exe \
	$(EXE_USER_ROOT)/tui_dialog.exe $(EXE_USER_ROOT)/tui_mouse.exe \
	$(EXE_USER_ROOT)/gfx_mouse.exe

# SDK outcome programs for the console-order and stream replays
# (tests/test_io_sim.py): the `fs` image's `/system/iomix.exe` with its
# nested-exec child, and `/system/iostream.exe`, one card-file session
# through the stdio layer.
$(eval $(call exe_program,iomix,tests/io,\
	iomix.c,STACK=384,STAGE=1))

$(eval $(call exe_program,iomix_child,tests/io,\
	iomix_child.c,STACK=192,STAGE=1))

$(eval $(call exe_program,iostream,tests/io,\
	iostream.c,STACK=384,STAGE=1))

# The hardware exerciser: the production store's
# `/system/hwtest.exe` runner, started from the monitor's X command.  It
# drives the programs above and the xmem family below from the store, so
# it carries no checks of its own beyond the namespace stage.
$(eval $(call exe_program,hwtest,tests/hwtest,\
	hwtest.c,STACK=256,STAGE=1))

# The monotonic-clock outcome program: the production store's
# `/system/timer.exe`.  Run bare it is the owner's stopwatch check (one
# elapsed-second line per second); the `stage` tail runs the acceptance
# replay's checks.
$(eval $(call exe_program,timer,tests/timer,\
	timer.c,STACK=256,STAGE=1))

# The mouse outcome program: the production store's
# `/system/mouse.exe`.  Run bare it is the owner's check with a dongle
# (the pointer follows the mouse and each press prints its text cell,
# until a key); the `stage` tail runs the acceptance replay's scripted
# reads and pointer checks.
$(eval $(call exe_program,mouse,tests/mouse,\
	mouse.c,STACK=256,STAGE=1))

# The game-controller outcome program: the production store's
# `/system/joy.exe`.  Run bare it is the owner's check with the pads (each
# pad's latch byte and its bits whenever it changes, until a key); the
# `stage` tail runs the acceptance replay's checks.
$(eval $(call exe_program,joy,tests/joy,\
	joy.c,STACK=256,STAGE=1))

# The device-event board check: the production store's
# `/system/beat.exe`.  Run bare it subscribes to the timer's event source
# at 500 ms, toggles a 440 Hz PSG0 tone at every delivery for ten seconds
# and prints `count/missed` per second - the ear-and-stopwatch check of
# the event mechanism's deadlines on a board.
$(eval $(call exe_program,beat,tests/beat,\
	beat.c,STACK=384,STAGE=1,\
	INCLUDES=user/sdk/include/kos))

# Extended-memory outcome programs: the checks the image boots
# (`KOS_BOOT_PROGRAM=/system/xmem_selftest.exe`), the child it SYS_EXECs
# while its aperture is open, and the far-code program it SYS_EXECs last.
# All are ordinary SDK programs; xmem_far links two far halves into the
# _FAR1/_FAR2 areas at 8000h (FAR1=/FAR2=: one far segment per bank,
# ids 1 and 2) and its container declares the two FAR_CODE
# segments (SEGMENTS=).
# On Zephyr-80 Mk2 the window rows are views in the data zone `win`.
$(eval $(call exe_program,xmem_selftest,tests/xmem,\
	xmem_selftest.c,STACK=512,STAGE=1,ZONES=win=4+2))

$(eval $(call exe_program,xmem_child,tests/xmem,\
	xmem_child.c,STACK=256,STAGE=1))

# On Zephyr-80 Mk2 the two far halves are CODE segments 1 and 2 of one
# CODE zone at 8000h.
$(eval $(call exe_program,xmem_far,tests/xmem,\
	xmem_far.c xmem_far_code.c xmem_far_code2.c,STACK=384,STAGE=1,\
	ZONES=exec=4+2/code,OVERLAYS=far1@exec:far2@exec,\
	PLACE=xmem_far_code.c=far1:xmem_far_code2.c=far2))

# Far-data outcome program: the filesystem image's
# `/system/far_data.exe` runner, an ordinary SDK program that maps its own
# DATA1 segment, fills a mappable object straight through the window,
# reads the blob row and the store's `known.bin`, loads files whole with
# `xload` and proves the bank-exhaustion refusal.  Its DATA1 pair (a
# `const` table in `_DATA1`, a zeroed array in `_DATA1B`) and its FAR1
# half are the rule's own three rows; `banks.exe` is the hand-written
# six-row container that cannot fit in a bank budget, and both the program
# and the `known.bin` DATA file it reads are store files.  Both are
# Zephyr-80 programs: the window and the bank budget are its own.
$(eval $(call exe_program,far_data,tests/fardata,\
    far_data.c far_data_levels.c far_data_far.c,STACK=512,STAGE=1,\
    ZONES=exec=4+2/code:lv=2+1:io=3+1,OVERLAYS=far@exec,DATASEGS=levels@lv,\
    PLACE=far_data_levels.c=levels:far_data_far.c=far,\
    BLOBS=far_data_blob.bin))

$(MODULES)/known.bin: tests/fardata/known.bin | $(MODULES)
	cp $< $@

$(eval $(call exe_program,ipc,tests/target/ipc,\
	ipc.c,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include:user/sdk/src))

# IPC caller-buffer probe: the boot
# program of the IPC acceptance image.  NO_CRT0 with a custom entry and
# LOWBASE=0x0300 and CODEBASE=0x0360 put the SDK's 93-byte low-data area
# immediately above 0100h-02FFh, which is left as
# a plain 512-byte buffer: the only way a EXE image can name the caller
# window itself as a copy destination.
$(eval $(call exe_program,ipccopy,tests/target/ipc,\
	ipccopy.c ipccopy_entry.asm,NO_CRT0=1,ENTRY=ipc_copy_entry,\
	LOWBASE=0x0300,CODEBASE=0x0360,STAGE=1,\
	INCLUDES=tests/target/include))

$(EXE_USER_ROOT)/ipc/ipc.rel $(EXE_USER_ROOT)/ipccopy/ipccopy.rel: tests/target/include/ipc_test.h

# Namespace acceptance programs: the client the image
# boots (KOS_BOOT_PROGRAM=/system/ns.exe) and the child it SYS_EXECs.  Both
# are ordinary SDK programs.
$(eval $(call exe_program,ns,tests/ns,\
	ns.c,STACK=256,STAGE=1,\
	INCLUDES=tests/target/include))

$(eval $(call exe_program,nschild,tests/ns,\
	nschild.c,STACK=192,STAGE=1,\
	INCLUDES=tests/target/include))

# Deterministic malformed EXE containers (see
# tests/subsys/gen_exe_fixtures.py) of the process acceptance
# manifest; the stamp makes `make clean && make exe-test` self-contained.
$(MODULES)/exe-fixtures.stamp: tests/subsys/gen_exe_fixtures.py \
		tools/exepack.py | $(MODULES)
	$(PYTHON) tests/subsys/gen_exe_fixtures.py $(MODULES)
	touch $@

# --- standalone SDK package --------------------------------
# `make sdk` assembles build/kos-sdk-<version>/ and its tarball: the SDK
# headers (with the ABI closure they include), the prebuilt libkos.lib and
# crt0.rel, the standalone tools (exepack, exemanifest, ihx, exerun), the
# program rules, the template, the examples and the docs.  A developer unpacks the
# tarball and builds a program with no OS source (docs/sdk.md, "Using the
# standalone SDK"); tests/test_sdk_package.py builds the tarball
# out-of-tree and runs the result.  The SDK is built for BOARD: `make sdk
# BOARD=mk2` assembles build-mk2/sys/kos-sdk-<version>-mk2/, whose
# libraries carry the Mk2 mapping members and whose mk/board.mk makes
# every program it builds a Mk2 EXE.

KOS_SDK_NAME := kos-sdk-$(KOS_SDK_VERSION)-mk2
KOS_SDK_DIR     := $(BUILD)/$(KOS_SDK_NAME)
KOS_SDK_TARBALL := $(BUILD)/$(KOS_SDK_NAME).tar.gz

SDK_INPUTS := $(wildcard abi/kos/*.h) \
	$(wildcard user/sdk/include/*.h) $(wildcard user/sdk/include/kos/*.h) \
	$(wildcard user/sdk/include/klibc/*.h) \
	$(wildcard user/sdk/tui/src/*) \
	$(wildcard user/sdk/widgets/src/*) \
	$(wildcard user/sdk/gfx/src/*) \
	$(wildcard user/sdk/gfx/src/backends/v9958/*) \
	$(wildcard user/sdk/template/*) $(wildcard user/sdk/examples/*) \
	docs/sdk.md docs/tui.md docs/exe-format.md mk/kos.mk \
	formats/include/exe.h \
	tools/exepack.py tools/exemanifest.py tools/exeplace.py tools/ihx.py tools/kimg.py tools/kimglz.py \
	tools/exerun.py tools/pcmconv.py tools/sdkpack.py

sdk: $(KOS_SDK_TARBALL)
	@echo "sdk: $(KOS_SDK_DIR)"
	@echo "sdk: $(KOS_SDK_TARBALL)"

$(KOS_SDK_TARBALL): $(EXE_SDK_RELEASE_LIB) $(EXE_LIBTUI) $(EXE_LIBTUI_WIDE) \
		$(EXE_LIBTUI_WIDGETS) $(EXE_LIBGFX) $(EXE_LIBKRES) \
		$(EXE_LIBSND) \
		$(EXE_CRT0) $(BUILD)/host/kres $(SDK_INPUTS)
	$(PYTHON) tools/sdkpack.py --version $(KOS_SDK_VERSION) --board $(BOARD) \
		--libkos $(EXE_SDK_RELEASE_LIB) --libtui $(EXE_LIBTUI) \
		--libtui-wide $(EXE_LIBTUI_WIDE) \
		--libtui-widgets $(EXE_LIBTUI_WIDGETS) \
		--libgfx $(EXE_LIBGFX) \
		--libkres $(EXE_LIBKRES) \
		--libsnd $(EXE_LIBSND) \
		--crt0 $(EXE_CRT0) \
		--kres $(BUILD)/host/kres \
		--out $(KOS_SDK_DIR) --tar $@

# --- ROMFS recovery store (ROM pages 08h-2Bh) ------------------------------------
# Every image packs the store tools/systemgen.py wrote for its system file:
# the driver images in load order, drivers.man, then the image's own files.
# The subsystem, process and exe2 acceptance images carry the loader,
# ROMFS and EXE fixtures, and tests/test_romfs_sim.py patches the packed subsystem image in
# place to exercise the kernel's validation (the corrupt-store outcome).
#
# The store's programs arrive through their own rules (one exe_program line
# each); the malformed EXE containers arrive together from one generator run,
# so a store that lists one of them waits for that run's stamp.
EXE_FIXTURES := $(filter $(MODULES)/exe-%,$(KOS_STORE_FILES))
ifneq ($(EXE_FIXTURES),)
$(EXE_FIXTURES): $(MODULES)/exe-fixtures.stamp
endif

$(BUILD)/recovery.romfs: $(BUILD)/store.json $(DRV_SET_MODS) \
		$(MODULES)/drivers.man $(MODULES)/drivers.plan.json \
		$(KOS_STORE_FILES) $(EXE_FIXTURES) tools/romfspack.py \
		platform/zephyr80mk2/private/memory.inc platform/zephyr80mk2/public/hardware.inc | $(BUILD)
	$(PYTHON) tools/romfspack.py --memory-inc platform/zephyr80mk2/private/memory.inc pack \
		$(BUILD)/store.json $@ --objdir $(MODULES)

# --- acceptance-only driver objects (tests/) --------------------------------
# The test-only drivers are ordinary driver images: their objects build like
# a production driver's (hot code with its DRIVER_IO data, a boot segment
# that records its single run, a bulk asset where the manifest names one) and
# their packs use the same rule as every other selected driver.  They build
# only when a system file selects them.  Their object names carry a prefix so
# they can never collide with a production driver's objects in one module
# directory.

# The six synthetic IPC drivers: hot and boot objects,
# and `con`'s hot-segment slow buffer (area _HOT), the deliberate driver-side
# buffer outside 8000h-BFFFh the path-C copy case needs.  --dataseg DRIVER_IO
# names the data area after the rule it has to satisfy: the loader places it
# inside the native driver domain's 8000h-BFFFh. These
# test drivers also get the platform-private IRQ constants
# (platform/zephyr80mk2/private/irq.h) that the `irqx` driver programs CTC0
# with; the production driver roots stay public-only.
$(MODULES)/ipc_%.rel: tests/target/ipc/%.c tests/target/include/ipc_test.h \
		drivers/include/driver.h | $(MODULES)
	$(SDCC) $(MOD_CFLAGS) --dataseg DRIVER_IO -Itests/target/include \
		-Iplatform/zephyr80mk2/private $< -o $@

$(MODULES)/ipc_%_boot.rel: tests/target/ipc/%_boot.c \
		tests/target/include/ipc_test.h drivers/include/driver.h | $(MODULES)
	$(SDCC) $(MOD_CFLAGS) --codeseg BOOT --dataseg BOOT_DATA \
		-Itests/target/include $< -o $@

# The `echo` and `irqx` mapped segments (architecture 5.2): the const
# pattern is the segment image, echo's scratch area its BSS.
$(MODULES)/ipc_echo_map.rel $(MODULES)/ipc_irqx_map.rel: \
		$(MODULES)/ipc_%_map.rel: tests/target/ipc/%_map.c \
		tests/target/include/ipc_test.h | $(MODULES)
	$(SDCC) $(MOD_CFLAGS) --constseg MAPPED --dataseg MAPPED_BSS \
		-Itests/target/include $< -o $@

# The `fat` bulk segment (architecture 5.2): the pattern bulk_copy_out
# delivers, the segment's image.
$(MODULES)/ipc_fat_bulk.rel: tests/target/ipc/fat_bulk.c \
		tests/target/include/ipc_test.h | $(MODULES)
	$(SDCC) $(MOD_CFLAGS) --constseg FAT_BULK -Itests/target/include \
		$< -o $@

$(MODULES)/ipc_con_slow.rel: tests/target/ipc/con_slow.c \
		tests/target/include/ipc_test.h drivers/include/driver.h | $(MODULES)
	$(SDCC) $(MOD_CFLAGS) --dataseg HOT -Itests/target/include $< -o $@

# The namespace acceptance synthetic publisher: one real
# driver image whose /dev publications travel in the container the loader
# reads.
$(MODULES)/nsdev.rel: tests/target/ns/nsdev.c \
		tests/target/include/ns_test.h drivers/include/driver.h | $(MODULES)
	$(SDCC) $(DRV_HOT) -Itests/target/include $< -o $@

$(MODULES)/nsdev_boot.rel: tests/target/ns/nsdev_boot.c \
		tests/target/include/ns_test.h drivers/include/driver.h | $(MODULES)
	$(SDCC) $(DRV_BOOT) -Itests/target/include $< -o $@

# The required-driver init-failure acceptance driver: the
# test-only image whose init returns non-zero, so the loader's status branch
# refuses it and the boot stops on the early console (5.3).
$(MODULES)/init_fail.rel: tests/target/console/init_fail.c \
		drivers/include/driver.h | $(MODULES)
	$(SDCC) $(DRV_HOT) $< -o $@
# The boot manifest `drivers.man` is generated by tools/systemgen.py: the
# flat ROMFS names in load order, one 24-byte record each, and the packer's
# `plan` command validates the packed set the manifest lists (unique
# endpoints, resolvable dependencies, a tier allocation that fits) and
# writes the two driver ledgers.

# --- boot-program setting --------------------------------------
# tools/systemgen.py validated KOS_BOOT_PROGRAM against the store it wrote -
# an absolute path to one file directly under /system, at most
# KOS_PATH_MAX - 1 bytes, naming an EXE the store carries - and the setting
# travels as a header, never as a -D value: SDCC 4.5.0's driver aborts when
# any argument contains ".exe" (SDCCutil.c's setPrefixSuffix asserts the
# preprocessor command line free of the extension) and every boot program is
# an EXE.  The header depends on the generated system file, so a parallel
# build cannot link a kernel whose boot path was never validated.
BOOT_PROGRAM_H := $(BUILD)/boot_program.h

$(BOOT_PROGRAM_H): $(SYSTEM_STAMP)
	printf '%s\n' \
	    '#define KOS_BOOT_PROGRAM "$(KOS_BOOT_PROGRAM)"' \
	    '#define KOS_BOOT_AFTER_MONITOR $(if $(filter monitor,$(KOS_BOOT_AFTER_EXIT)),1,0)' \
	    > $@


# The plan report: the packed set's tier bases and the two bank-6 ledgers,
# which tools/pack_image.py reads for its driver ledger lines.
$(MODULES)/drivers.plan.json: $(DRV_SET_MODS) tools/modpack.py | $(MODULES)
	$(PYTHON) tools/modpack.py plan $@ $(DRV_SET_MODS)

# --- simulator core ----------------------------------------------------------
# The simulator's Z80 core in C (tests/simcore), which every replay runs
# on; tests/z80sim.py loads it and tests/test_sim_trace.py pins its
# behaviour.  `all` builds the library, so the application suites find it
# after `make`.

SIM_CORE_LIB := build/sim/libz80core.so

all: $(SIM_CORE_LIB)

sim-core: $(SIM_CORE_LIB)

$(SIM_CORE_LIB): tests/simcore/z80core.c tests/simcore/z80core.h
	@mkdir -p $(dir $@)
	cc -O2 -Wall -Wextra -shared -fPIC -o $@ tests/simcore/z80core.c

# --- KRES host tool ----------------------------------------------------------
# The portable core plus the stdio tool, for development and export.

KRES_CORE_SRC := $(wildcard user/sdk/kres/src/*.c)

kres-host: $(BUILD)/host/kres

$(BUILD)/host/kres: $(KRES_CORE_SRC) tools/kres/main.c \
		    user/sdk/include/kos/kres.h \
		    user/sdk/kres/host/kos/types.h
	@mkdir -p $(dir $@)
	cc -std=c99 -Wall -Wextra -Werror -Iuser/sdk/kres/host -Iabi \
	   -Iuser/sdk/include -Iuser/sdk/kres/src \
	   -o $@ $(KRES_CORE_SRC) tools/kres/main.c

# Supported application fixtures use their standalone SDK build roots.
SUPPORTED_APPS := ColecoGo DonkeyKong GfxDemo KonaCommander KonaEdit PadStat \
	PCMPlay PView RTBench SC2 SDBench SNTracker VGMPlayer ZTRCheck
WOH_APP ?= ../WestOfHouse/app
.PHONY: native-apps native-woh
native-apps: sdk
	@for app in $(SUPPORTED_APPS); do \
	 $(MAKE) -C UserSoftware/$$app BOARD=mk2 || exit $$?; done

native-woh: sdk
	$(MAKE) -C $(WOH_APP) KOS_BOARD=mk2 KOS_SDK_ROOT=$(abspath $(KOS_SDK_DIR))

# Discovery starts only after every retained fixture is built.
test: check-fast

check:
	@$(MAKE) all >/dev/null
	@before=$$(sha256sum $(MK2_IMAGE) | cut -d' ' -f1); \
	 $(MAKE) clean >/dev/null && $(MAKE) all >/dev/null || exit $$?; \
	 after=$$(sha256sum $(MK2_IMAGE) | cut -d' ' -f1); \
	 test "$$before" = "$$after" || { echo "check: rebuild differs"; exit 1; }; \
	 echo "check: reproducible rebuild $$after"
	@$(MAKE) check-fast

.PHONY: native-test-fixtures
native-test-fixtures: all kres-host \
		$(addprefix $(EXE_USER_ROOT)/,$(addsuffix .exe,$(KOS_PROGRAMS))) \
		$(MODULES)/v9958-6x8.font

check-fast: native-test-fixtures sdk mk2boot mk2trans mk2proc acceptance-images native-apps native-woh
	$(PYTHON) -m unittest discover -s tests -v
	$(PYTHON) tools/mapcheck.py mk2 $(MK2_DIR)/$(MK2_LINK_NAME).map \
		$(MK2_RESIDENCY) platform/zephyr80mk2/private/memory.inc \
		--objdir $(MK2_DIR) --drivers $(MODULES)/drivers.plan.json
	$(PYTHON) tools/pack_image.py --board mk2 $(MK2_DIR)/$(MK2_LINK_NAME).ihx \
		$(MK2_DIR)/$(MK2_LINK_NAME).map $(BUILD)/recovery.romfs $(MK2_IMAGE) \
		platform/zephyr80mk2/private/memory.inc
	sha256sum $(MK2_IMAGE)
	@echo "make check: OK"

clean:
	rm -rf $(BUILD) build build-*

# --- host-side MOD tooling tests -------------------------------------------
# Builds the driver containers with the real toolchain, validates them,
# then runs the host container suite (the packed driver images).

mod-test: $(DRV_SET_MODS)
	$(PYTHON) tools/modpack.py validate $(DRV_SET_MODS)
	$(PYTHON) tools/modpack.py dump $(MODULES)/sio.mod
	$(PYTHON) -m unittest discover -s tests -p 'test_mod.py' -v
	@echo "mod-test: OK"


romfs-test: mk2
	$(PYTHON) tools/romfspack.py --memory-inc platform/zephyr80mk2/private/memory.inc \
		validate $(BUILD)/recovery.romfs
	$(PYTHON) tools/romfspack.py --memory-inc platform/zephyr80mk2/private/memory.inc \
		dump $(BUILD)/recovery.romfs
	$(PYTHON) -m unittest discover -s tests -p 'test_romfs.py' -v
	@echo "romfs-test: OK"

exe-test: mk2 fs-image boot-corrupt-image $(MODULES)/exetest.exe $(MODULES)/exe-fixtures.stamp
	$(PYTHON) tools/exepack.py validate $(MODULES)/exetest.exe
	$(PYTHON) tools/exepack.py dump $(MODULES)/exetest.exe
	$(PYTHON) -m unittest discover -s tests -p 'test_exe.py' -v
	@echo "exe-test: OK"

monitor-test: mk2 $(MODULES)/monitor.exe
	$(PYTHON) tools/exepack.py validate $(MODULES)/monitor.exe
	$(PYTHON) tools/exepack.py dump $(MODULES)/monitor.exe
	$(PYTHON) -m unittest discover -s tests -p 'test_monitor.py' -v
	@echo "monitor-test: OK"

ioc-test: $(MODULES)/ioc.mod
	$(PYTHON) tools/modpack.py validate $(MODULES)/ioc.mod
	$(PYTHON) tools/modpack.py dump $(MODULES)/ioc.mod
	$(PYTHON) -m unittest discover -s tests -p 'test_ioc.py' -v
	@echo "ioc-test: OK"

# --- HID tooling ----------------------------------------------------------

hid-test: $(MODULES)/hid.mod
	$(PYTHON) tools/modpack.py validate $(MODULES)/hid.mod
	$(PYTHON) tools/modpack.py dump $(MODULES)/hid.mod
	$(PYTHON) -m unittest discover -s tests -p 'test_hid.py' -v
	@echo "hid-test: OK"

# --- video tooling --------------------------------------------------------

v9958-test: $(MODULES)/v9958.mod $(MODULES)/v9958-6x8.font
	$(PYTHON) tools/modpack.py validate $(MODULES)/v9958.mod
	$(PYTHON) tools/modpack.py dump $(MODULES)/v9958.mod
	$(PYTHON) tools/fontpack.py verify drivers/v9958/assets/font_cp850_6x8.inc
	$(PYTHON) tools/fontpack.py verify4x6 drivers/v9958/assets/font_cp850_4x6.inc
	$(PYTHON) -m unittest discover -s tests -p 'test_v9958.py' -v
	@echo "v9958-test: OK"

# Each acceptance image uses the native nucleus and its own assets.
define ACCEPTANCE_IMAGE
.PHONY: $(1)-image
$(1)-image:
	$$(MAKE) BUILD=$(2)/sys MK2_DIR=$(2) SYSTEM=$(3) $(4) $(2)/konaos$(5).bin
endef
$(eval $(call ACCEPTANCE_IMAGE,console-serial,build-console-serial-selftest,console-serial,,-console-serial-selftest))
$(eval $(call ACCEPTANCE_IMAGE,console-missing,build-console-serial-fail-selftest,console-serial-missing,,-console-serial-fail-selftest))
$(eval $(call ACCEPTANCE_IMAGE,driver-init-fail,build-driver-init-fail-selftest,console-init-fail,,-driver-init-fail-selftest))
$(eval $(call ACCEPTANCE_IMAGE,fs,build-fs-selftest,fs,,-fs-selftest))
$(eval $(call ACCEPTANCE_IMAGE,ipc,build-ipc-selftest,ipc,,-ipc-selftest))
$(eval $(call ACCEPTANCE_IMAGE,xmem,build-xmem-selftest,xmem,,-xmem-selftest))
$(eval $(call ACCEPTANCE_IMAGE,ns,build-ns-selftest,ns,,-ns-selftest))
$(eval $(call ACCEPTANCE_IMAGE,boot-missing,build-boot-missing-selftest,boot-missing,,-boot-missing-selftest))
$(eval $(call ACCEPTANCE_IMAGE,boot-corrupt,build-boot-corrupt-selftest,boot-corrupt,,-boot-corrupt-selftest))
$(eval $(call ACCEPTANCE_IMAGE,hello,build-helloworld,helloworld,,-helloworld))
$(eval $(call ACCEPTANCE_IMAGE,phase,build-phase,production,KOS_PHASE_FLAGS=-DKOS_IOC_PHASES=1,-mk2))

acceptance-images: console-serial-image console-missing-image driver-init-fail-image \
	fs-image ipc-image xmem-image ns-image boot-missing-image boot-corrupt-image \
	hello-image phase-image-build

phase-image-build: phase-image

console-serial-selftest: console-serial-image console-missing-image driver-init-fail-image
	$(PYTHON) -m unittest tests.test_console_serial -v
fs-selftest: all fs-image
	$(PYTHON) -m unittest tests.test_fs_selftest_sim tests.test_events tests.test_far_data tests.test_io_sim -v
ipc-selftest: ipc-image
	$(PYTHON) -m unittest tests.test_ipc_selftest_sim -v
xmem-selftest: xmem-image
	$(PYTHON) -m unittest tests.test_xmem_selftest_sim -v
ns-selftest: ns-image
	$(PYTHON) -m unittest tests.test_ns_selftest_sim -v
boot-fallback-selftest: boot-missing-image boot-corrupt-image
	$(PYTHON) -m unittest tests.test_boot_policy -v
helloworld-image: hello-image
	$(PYTHON) -m unittest tests.test_sdk -v
# The phase builder is separate from its replay, so discovery runs it once.
phase-test: phase-image
	$(PYTHON) -m unittest tests.test_readpath -v

# Zephyr-80 Mk2 boot proof image (test-only, no nucleus): pass-mode start,
# DAT programming, the common page, the ROM-to-RAM copy, the mapped handoff
# and the IOC reset back to the ROM boot view (tests/test_mk2_boot.py).
# The image is the whole 512 KiB flash (sim and MAME `-flash`).

MK2BOOT_DIR := build-mk2boot

mk2boot: $(MK2BOOT_DIR)/mk2boot.bin $(SIM_CORE_LIB)
	@echo "mk2boot image: $(MK2BOOT_DIR)/mk2boot.bin"

$(MK2BOOT_DIR)/mk2boot.bin: tests/target/mk2boot/mk2boot.asm \
		platform/zephyr80mk2/public/hardware.inc
	@mkdir -p $(MK2BOOT_DIR)
	$(SDASZ80) -plosgff -Iplatform/zephyr80mk2/public \
		-o $(MK2BOOT_DIR)/mk2boot.rel $<
	$(SDLDZ80) -m -w -i $(MK2BOOT_DIR)/mk2boot.ihx $(MK2BOOT_DIR)/mk2boot.rel
	makebin -s 524288 $(MK2BOOT_DIR)/mk2boot.ihx $@

# Zephyr-80 Mk2 transitions image (test-only, BOARD=mk2): the kernel's
# transition sources assembled for Mk2 - the syscall gate, page zero, the
# IRQ executive, its vectors, init and code end, the event core, the
# Mk2 mapping state and the view operations - around a bootstrap, stub
# dispatchers and a process in the working bank
# (tests/test_mk2_transitions.py).  The image is the whole 512 KiB
# flash, including the native gate cost fixture.

MK2TRANS_DIR := build-mk2trans
MK2TRANS_ASFLAGS := $(KOS_BOARD_ASFLAGS.mk2)
MK2TRANS_INC := $(wildcard platform/zephyr80mk2/*/*.inc) \
	kernel/memory/mk2/map_ops.inc platform/zephyr80mk2/public/hardware.inc
MK2TRANS_KERNEL := kernel/syscall/page_zero.asm kernel/syscall/entry.asm \
	kernel/irq/entry.asm kernel/irq/vectors.asm kernel/irq/init.asm \
	kernel/event/event_common.asm kernel/memory/mk2/banking.asm \
	kernel/memory/mk2/view_ops.asm kernel/irq/code_end.asm
MK2TRANS_RELS := $(MK2TRANS_DIR)/mk2trans.rel \
	$(foreach src,$(MK2TRANS_KERNEL),$(MK2TRANS_DIR)/$(subst /,_,$(basename $(src))).rel)
MK2TRANS_LINK := -b _CODE=0x2000 -b _DATA=0x4000 -b _PROC=0x6000 \
	-b _COMMON=0xE000

mk2trans: $(MK2TRANS_DIR)/mk2trans.bin \
		$(MK2TRANS_DIR)/exec/proof.json $(SIM_CORE_LIB)
	@echo "mk2trans image: $(MK2TRANS_DIR)/mk2trans.bin"

$(MK2TRANS_DIR)/mk2trans.rel: tests/target/mk2trans/mk2trans.asm \
		$(MK2TRANS_INC)
	@mkdir -p $(MK2TRANS_DIR)
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $@ $<

define MK2TRANS_RULE
$(MK2TRANS_DIR)/$(subst /,_,$(basename $(1))).rel: $(1) $(MK2TRANS_INC)
	@mkdir -p $(MK2TRANS_DIR)
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $$@ $$<
endef
$(foreach src,$(MK2TRANS_KERNEL),$(eval $(call MK2TRANS_RULE,$(src))))

$(MK2TRANS_DIR)/mk2trans.bin: $(MK2TRANS_RELS)
	$(SDLDZ80) -m -w -i $(MK2TRANS_DIR)/mk2trans.ihx $(MK2TRANS_LINK) \
		$(MK2TRANS_RELS)
	makebin -s 524288 $(MK2TRANS_DIR)/mk2trans.ihx $@

# Zephyr-80 Mk2 processes image (test-only, BOARD=mk2): the nucleus's
# page allocator, page copy, view operations, launch gate, process lifecycle,
# page loader and extended-memory family built for Mk2 (C with
# -DKOS_BOARD_MK2 over the Mk2 platform roots), with the transitions
# image's kernel sources, around a bootstrap, a C syscall dispatcher and
# one program (tests/test_mk2_processes.py).  The image is the whole
# 512 KiB flash.

MK2PROC_DIR := build-mk2proc
MK2PROC_CFLAGS := -mz80 -c --nostdinc --Werror $(KOS_SDCC_OPT) \
	-DKOS_TARGET_TEST_BUILD=1 -DKOS_BOARD_MK2=1 -I . $(KOS_MK2_PLATFORM_CFLAGS)
MK2PROC_ASM := tests/target/mk2proc/mk2proc.asm \
	$(filter-out kernel/irq/code_end.asm,$(MK2TRANS_KERNEL)) \
	kernel/process/launch.asm \
	kernel/memory/mk2/page_copy.asm kernel/runtime/sdcc_helpers.asm
MK2PROC_C := tests/target/mk2proc/mk2proc_kernel.c \
	kernel/memory/mk2/pages.c kernel/memory/mk2/view.c \
	kernel/process/process.c kernel/process/exec.c kernel/syscall/xmem.c \
	kernel/event/event_syscall.c
MK2PROC_H := $(wildcard abi/kos/*.h kernel/include/*.h kernel/event/*.h \
	kernel/memory/mk2/*.h kernel/syscall/*.h formats/include/*.h \
	platform/zephyr80mk2/*/*.h)
MK2PROC_REL = $(MK2PROC_DIR)/$(subst /,_,$(basename $(1))).rel
MK2PROC_RELS := $(foreach src,$(MK2PROC_ASM) $(MK2PROC_C) \
	kernel/irq/code_end.asm,$(call MK2PROC_REL,$(src)))
MK2PROC_LINK := -b _CODE=0x2000 -b _DATA=0x6000 -b _PROG=0x0100 \
	-b _BOOT=0x1000 -b _COMMON=0xE000

mk2proc: $(MK2PROC_DIR)/mk2proc.bin $(SIM_CORE_LIB)
	@echo "mk2proc image: $(MK2PROC_DIR)/mk2proc.bin"

define MK2PROC_ASM_RULE
$(call MK2PROC_REL,$(1)): $(1) $(MK2TRANS_INC) kernel/runtime/fastcopy.inc
	@mkdir -p $(MK2PROC_DIR)
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $$@ $$<
endef
$(foreach src,$(MK2PROC_ASM) kernel/irq/code_end.asm,$(eval $(call MK2PROC_ASM_RULE,$(src))))

define MK2PROC_C_RULE
$(call MK2PROC_REL,$(1)): $(1) $(MK2PROC_H)
	@mkdir -p $(MK2PROC_DIR)
	$(SDCC) $(MK2PROC_CFLAGS) -o $$@ $$<
endef
$(foreach src,$(MK2PROC_C),$(eval $(call MK2PROC_C_RULE,$(src))))

$(MK2PROC_DIR)/mk2proc.bin: $(MK2PROC_RELS)
	$(SDLDZ80) -m -w -i $(MK2PROC_DIR)/mk2proc.ihx $(MK2PROC_LINK) \
		$(MK2PROC_RELS)
	makebin -s 524288 $(MK2PROC_DIR)/mk2proc.ihx $@

# The transitions image's executable-zone pair (test-only, BOARD=mk2,
# built by `make mk2trans`): the transitions image's kernel sources, the
# event core and the production view and activation operations
# (kernel/memory/mk2/view_ops.asm) included, and zone state
# (kernel/memory/mk2/view.c), around a bootstrap and a stub dispatcher
# (tests/target/mk2trans/exec/xp_kernel.asm), and a separately linked program
# with the SDK's Mk2 veneer engine and banked-call adapter
# (user/sdk/src/mk2/vcall.asm, bcall.asm): its permanent code at 0100h, its
# data at 1800h, and three CODE overlays linked at their zone bases in
# their own record streams (tagged 1xxxxh-3xxxxh; tests/test_mk2_transitions.py
# places them in SRAM).  SDCC takes a __banked definition's bank (b_<fn>)
# from the trailing digits of its code segment's name, so segment n's area
# is _XSEG<n>.  proof.py writes build-mk2trans/exec/proof.json: the
# measurements, the byte ledger and the source hashes.

MK2EXEC_DIR := $(MK2TRANS_DIR)/exec
MK2EXEC_SRC := tests/target/mk2trans/exec
MK2EXEC_KASM := $(MK2EXEC_SRC)/xp_kernel.asm \
	$(MK2TRANS_KERNEL) \
	kernel/runtime/sdcc_helpers.asm
MK2EXEC_KC := kernel/memory/mk2/view.c
MK2EXEC_PASM := $(MK2EXEC_SRC)/xp_prog.asm $(MK2EXEC_SRC)/xp_veneers.asm \
	user/sdk/src/mk2/vcall.asm user/sdk/src/mk2/bcall.asm
MK2EXEC_PC := $(MK2EXEC_SRC)/xp_main.c $(MK2EXEC_SRC)/xp_ova.c \
	$(MK2EXEC_SRC)/xp_ovb.c $(MK2EXEC_SRC)/xp_ovc.c
MK2EXEC_CFLAGS := -mz80 -c --nostdinc --Werror -I $(MK2EXEC_SRC)
MK2EXEC_SEG.xp_ova := --codeseg XSEG1
MK2EXEC_SEG.xp_ovb := --codeseg XSEG2
MK2EXEC_SEG.xp_ovc := --codeseg XSEG3
MK2EXEC_REL = $(MK2EXEC_DIR)/$(1)/$(subst /,_,$(basename $(2))).rel
MK2EXEC_KRELS := $(foreach src,$(filter-out kernel/irq/code_end.asm,$(MK2EXEC_KASM)) \
	$(MK2EXEC_KC) kernel/irq/code_end.asm,$(call MK2EXEC_REL,kernel,$(src)))
MK2EXEC_PRELS := $(foreach src,$(MK2EXEC_PASM) $(MK2EXEC_PC),$(call MK2EXEC_REL,prog,$(src)))
MK2EXEC_KLINK := -b _CODE=0x2000 -b _DATA=0x4000 -b _COMMON=0xE000
MK2EXEC_PLINK := -b _CODE=0x0100 -b _DATA=0x1800 -b _XSEG1=0x18000 \
	-b _XSEG2=0x28000 -b _XSEG3=0x36000

$(MK2EXEC_DIR)/proof.json: $(MK2EXEC_DIR)/xp_kernel.bin \
		$(MK2EXEC_DIR)/xp_prog.ihx $(MK2EXEC_SRC)/proof.py \
		$(MK2EXEC_SRC)/xpsim.py $(SIM_CORE_LIB)
	$(PYTHON) $(MK2EXEC_SRC)/proof.py $(MK2EXEC_DIR)

define MK2EXEC_KASM_RULE
$(call MK2EXEC_REL,kernel,$(1)): $(1) $(MK2TRANS_INC) kernel/runtime/fastcopy.inc
	@mkdir -p $(MK2EXEC_DIR)/kernel
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $$@ $$<
endef
$(foreach src,$(MK2EXEC_KASM),$(eval $(call MK2EXEC_KASM_RULE,$(src))))

define MK2EXEC_KC_RULE
$(call MK2EXEC_REL,kernel,$(1)): $(1) $(MK2PROC_H)
	@mkdir -p $(MK2EXEC_DIR)/kernel
	$(SDCC) $(filter-out -DKOS_TARGET_TEST_BUILD=1,$(MK2PROC_CFLAGS)) -o $$@ $$<
endef
$(foreach src,$(MK2EXEC_KC),$(eval $(call MK2EXEC_KC_RULE,$(src))))

define MK2EXEC_PASM_RULE
$(call MK2EXEC_REL,prog,$(1)): $(1)
	@mkdir -p $(MK2EXEC_DIR)/prog
	$(SDASZ80) -plosgff -Iabi -o $$@ $$<
endef
$(foreach src,$(MK2EXEC_PASM),$(eval $(call MK2EXEC_PASM_RULE,$(src))))

define MK2EXEC_PC_RULE
$(call MK2EXEC_REL,prog,$(1)): $(1) $(MK2EXEC_SRC)/xp.h
	@mkdir -p $(MK2EXEC_DIR)/prog
	$(SDCC) $(MK2EXEC_CFLAGS) $(MK2EXEC_SEG.$(notdir $(basename $(1)))) -o $$@ $$<
endef
$(foreach src,$(MK2EXEC_PC),$(eval $(call MK2EXEC_PC_RULE,$(src))))

$(MK2EXEC_DIR)/xp_kernel.bin: $(MK2EXEC_KRELS)
	$(SDLDZ80) -m -w -u -i $(MK2EXEC_DIR)/xp_kernel.ihx $(MK2EXEC_KLINK) \
		$(MK2EXEC_KRELS)
	makebin -s 524288 $(MK2EXEC_DIR)/xp_kernel.ihx $@

$(MK2EXEC_DIR)/xp_prog.ihx: $(MK2EXEC_PRELS)
	$(SDLDZ80) -m -w -u -i $@ $(MK2EXEC_PLINK) $(MK2EXEC_PRELS)

# Zephyr-80 Mk2 production image (BOARD=mk2): the whole nucleus built for
# Mk2 and laid out in the pages the system DAT maps (architecture 2.7.6,
# config/residency-mk2.json): the fixed objects at 2000h-5CFFh (system
# entries 1-2), each cold set at 6000h-9FFFh (entries 3-4; set n >= 1
# linked at n * 10000h + 6000h), the copy windows A000h-DFFFh empty,
# common at E000h.  The board's source list
# below builds the native nucleus and production recovery store, with
# drivers/programs/SDK under $(BUILD). tools/pack_image.py lays out ROM.

MK2_DIR ?= build-mk2
MK2_IMAGE := $(MK2_DIR)/konaos$(if $(PK_SUFFIX),$(PK_SUFFIX),-mk2).bin
MK2_LINK_NAME := $(if $(PK_SUFFIX),konaos,konaos-mk2)
MK2_RESIDENCY := config/residency-mk2.json
MK2_CFLAGS := -mz80 -c --nostdinc --Werror $(KOS_SDCC_OPT) \
	-DKOS_BOARD_MK2=1 -I . $(KOS_MK2_PLATFORM_CFLAGS) -I $(MK2_DIR) \
	$(KOS_SYSTEM_CFLAGS) $(KOS_PHASE_FLAGS)
# stem:source; residency declarations use these object stems.
MK2_ASM_SRCS := start_mk2:boot/mk2/start.asm \
	page_zero:kernel/syscall/page_zero.asm \
	syscall_entry:kernel/syscall/entry.asm \
	irq_entry:kernel/irq/entry.asm irq_vectors:kernel/irq/vectors.asm \
	platform_irq:kernel/irq/init.asm \
	event_common:kernel/event/event_common.asm \
	banking_mk2:kernel/memory/mk2/banking.asm \
	view_ops_mk2:kernel/memory/mk2/view_ops.asm \
	page_copy_mk2:kernel/memory/mk2/page_copy.asm \
	dat_map_mk2:kernel/memory/mk2/dat_map.asm \
	cold_call_mk2:kernel/memory/mk2/cold_call.asm \
	process_launch:kernel/process/launch.asm \
	sdcc_helpers:kernel/runtime/sdcc_helpers.asm \
	diag_io:kernel/syscall/diag_io.asm ipc_asm:kernel/ipc/ipc_asm.asm
MK2_C_SRCS := main:kernel/main.c syscall:kernel/syscall.c \
	diag:kernel/syscall/diag.c event:kernel/event/event.c \
	event_syscall:kernel/event/event_syscall.c xmem:kernel/syscall/xmem.c \
	rt:kernel/syscall/rt.c irq:kernel/irq/irq.c irq_sources:kernel/irq/ctc.c \
	romfs:kernel/romfs/romfs.c process:kernel/process/process.c \
	process_exec:kernel/process/exec.c name:kernel/lib/name.c \
	vfs_path:kernel/vfs/path.c vfs_handles:kernel/vfs/handles.c \
	vfs_workspace:kernel/vfs/workspace.c ipc:kernel/ipc/ipc.c \
	driver_loader:kernel/driver/driver_loader.c \
	vfs_router:kernel/vfs/router.c vfs_dev:kernel/vfs/dev.c \
	vfs_fs:kernel/vfs/fs.c vfs_system:kernel/vfs/system.c \
	object:kernel/syscall/object.c pages_mk2:kernel/memory/mk2/pages.c \
	view_mk2:kernel/memory/mk2/view.c \
	personality:kernel/syscall/personality.c
# Compiled into the common page.
MK2_COMMON_C_SRCS := early_console:kernel/early_console.c \
	panic:kernel/panic.c
MK2_STEM = $(word 1,$(subst :, ,$(1)))
MK2_SRC = $(word 2,$(subst :, ,$(1)))
MK2_COLD := $(shell $(PYTHON) tools/mapcheck.py mk2 --cold-stems \
	$(MK2_RESIDENCY))
MK2_H := $(wildcard abi/kos/*.h kernel/include/*.h kernel/*/*.h \
	kernel/memory/mk2/*.h formats/include/*.h drivers/include/*.h \
	platform/zephyr80mk2/*/*.h platform/zephyr80mk2/public/hardware.h)
MK2_INC := $(MK2TRANS_INC) platform/zephyr80mk2/private/irq.inc
# The compiled objects, and the link's: tools/mapcheck.py mk2 --link
# copies them to $(MK2_LINK_DIR) with each cold set's areas named and every
# reference into a set from outside it renamed to its veneer, and writes
# the veneers (config/residency-mk2.json).  The link order: the bootstrap
# first, the veneers and irq_code_end last in _CODE.
MK2_OBJS := $(foreach s,$(MK2_ASM_SRCS) $(MK2_C_SRCS) $(MK2_COMMON_C_SRCS),\
	$(MK2_DIR)/$(call MK2_STEM,$(s)).rel) $(MK2_DIR)/irq_code_end.rel
MK2_LINK_DIR := $(MK2_DIR)/link
MK2_RELS := $(foreach s,$(MK2_ASM_SRCS) $(MK2_C_SRCS) $(MK2_COMMON_C_SRCS),\
	$(MK2_LINK_DIR)/$(call MK2_STEM,$(s)).rel) \
	$(MK2_LINK_DIR)/cold_veneers.rel $(MK2_LINK_DIR)/irq_code_end.rel
MK2_LINK := -b _CODE=0x2000 -b _WINDOW=0x6000 -b _COLD1=0x16000 \
	-b _COMMON=0xE000

# The image and the Mk2 builds of the programs tests/test_mk2_programs.py
# and tests/test_mk2_personality.py run from the card (the SDK demo, the
# process and EXE v2 outcome programs, the placement probe, the
# personality probe, the large-object probe and the data-zone probes).
# The target always builds for Mk2: `make mk2` is `make BOARD=mk2`.
MK2_PROGRAMS := $(addprefix $(EXE_USER_ROOT)/,hello.exe exetest.exe \
	exe2probe.exe exe2seg.exe exe2big.exe persona.exe \
	xobject.exe xzone.exe zview.exe zaccept.exe ezaccept.exe ezlow.exe \
	ezdyn.exe kresload.exe)

mk2: $(MK2_IMAGE) $(MK2_PROGRAMS) $(SIM_CORE_LIB)
	@echo "mk2 image: $(MK2_IMAGE)"

define MK2_ASM_RULE
$(MK2_DIR)/$(call MK2_STEM,$(1)).rel: $(call MK2_SRC,$(1)) $(MK2_INC) kernel/runtime/fastcopy.inc
	@mkdir -p $(MK2_DIR)
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $$@ $$<
endef
$(foreach s,$(MK2_ASM_SRCS) irq_code_end:kernel/irq/code_end.asm,\
	$(eval $(call MK2_ASM_RULE,$(s))))

define MK2_C_RULE
$(MK2_DIR)/$(call MK2_STEM,$(1)).rel: $(call MK2_SRC,$(1)) $(MK2_H) \
		$(MK2_DIR)/boot_program.h $(MK2_RESIDENCY)
	@mkdir -p $(MK2_DIR)
	$(SDCC) $(MK2_CFLAGS) $(2) \
		$(if $(filter $(call MK2_STEM,$(1)),$(MK2_COLD)),--codeseg WINDOW --dataseg WINDOW_DATA) \
		$$< -o $$@
endef
$(foreach s,$(MK2_C_SRCS),$(eval $(call MK2_C_RULE,$(s),)))
$(foreach s,$(MK2_COMMON_C_SRCS),$(eval $(call MK2_C_RULE,$(s),--codeseg COMMON)))

# The production system's boot setting (tools/systemgen.py).
$(MK2_DIR)/boot_program.h: $(BOOT_PROGRAM_H)
	@mkdir -p $(MK2_DIR)
	cp $< $@

$(MK2_LINK_DIR)/cold_veneers.asm: $(MK2_OBJS) $(MK2_RESIDENCY) \
		tools/mapcheck.py platform/zephyr80mk2/private/memory.inc
	rm -rf $(MK2_LINK_DIR)
	$(PYTHON) tools/mapcheck.py mk2 --link $(MK2_RESIDENCY) \
		platform/zephyr80mk2/private/memory.inc $(MK2_DIR) \
		$(MK2_LINK_DIR) $@.tmp
	mv $@.tmp $@

$(MK2_LINK_DIR)/cold_veneers.rel: $(MK2_LINK_DIR)/cold_veneers.asm
	$(SDASZ80) -plosgff $(MK2TRANS_ASFLAGS) -o $@ $<

$(MK2_DIR)/$(MK2_LINK_NAME).ihx $(MK2_DIR)/$(MK2_LINK_NAME).map &: \
		$(MK2_LINK_DIR)/cold_veneers.rel
	$(SDLDZ80) -n -m -w -i $(MK2_DIR)/$(MK2_LINK_NAME).ihx $(MK2_LINK) \
		$(MK2_RELS)

$(MK2_IMAGE): $(MK2_DIR)/$(MK2_LINK_NAME).ihx $(MK2_DIR)/$(MK2_LINK_NAME).map \
		$(BUILD)/recovery.romfs $(MK2_RESIDENCY) \
		$(MODULES)/drivers.plan.json \
		tools/mapcheck.py tools/pack_image.py \
		platform/zephyr80mk2/private/memory.inc
	$(PYTHON) tools/mapcheck.py mk2 $(MK2_DIR)/$(MK2_LINK_NAME).map \
		$(MK2_RESIDENCY) platform/zephyr80mk2/private/memory.inc \
		--objdir $(MK2_DIR) \
		--drivers $(MODULES)/drivers.plan.json
	$(PYTHON) tools/pack_image.py --board mk2 $(MK2_DIR)/$(MK2_LINK_NAME).ihx \
		$(MK2_DIR)/$(MK2_LINK_NAME).map $(BUILD)/recovery.romfs $@ \
		platform/zephyr80mk2/private/memory.inc

# --- physical-hardware serial smoke checks ----------------------------------
# Requires the board connected at 115200 8N1 on SIO0/B and the matching image
# programmed.  Pass SERIAL_PORT=/dev/ttyUSB0 (or export KOS_SERIAL_PORT).
#
# Each smoke mode checks ONE specific image, and the production image and the
# acceptance images have different serial transcripts.  Build the image for
# the mode, flash it, then run the mode:
#
#   mode                          image to flash                              build with
#   smoke-hardware                build-mk2/konaos-mk2.bin                          make
#   smoke-hardware-hwtest         build-mk2/konaos-mk2.bin                          make
#   smoke-hardware-subsystem      build-subsys-selftest/konaos-subsys-selftest.bin
#                                                                             make subsystem-selftest
#   smoke-hardware-process        build-process-selftest/konaos-process-selftest.bin
#                                                                             make process-selftest
#   smoke-hardware-exe2           build-exe2-selftest/konaos-exe2-selftest.bin
#                                                                             make exe2-selftest
#   smoke-hardware-console-serial      build-console-serial-selftest/konaos-console-serial-selftest.bin  make console-serial-selftest
#   smoke-hardware-fs             build-fs-selftest/konaos-fs-selftest.bin  make fs-selftest
#   smoke-hardware-shell          build-console-serial-selftest/konaos-console-serial-selftest.bin  make console-serial-selftest
#
# `smoke-hardware-hwtest` drives the production image's feature exerciser:
# the tool types `hwtest` at the shell over this lane (the typed bytes reach
# the console through the MCU) and reads the stage lines and the verdict,
# run once with a card and once without.
#
# `smoke-hardware-shell` drives the whole session on the serial production
# image: the prompt, `pwd`, `ls /system`, `hwtest` and `exit` with the
# launcher's relaunch line and the prompt that follows it.
#
# `make hardware-images` builds every image the smoke modes need.  The
# images wait for the tool's host-sync sequence, so start the smoke tool and
# press RESET (the tool re-sends the sequence while the banner is pending).
# Each target below prints the exact image and sha256 to flash and fails with
# the build command when that image is missing.

# $(1) = image path, $(2) = target that builds it.
define smoke_preflight
if [ ! -f "$(1)" ]; then echo "smoke: $(1) is missing - build it first: make $(2)"; exit 1; fi; printf 'smoke: image to flash: %s\n       sha256: %s\n' "$(1)" "$$(sha256sum '$(1)' | cut -d' ' -f1)"
endef

hardware-images: all \
		console-serial-selftest \
		fs-selftest xmem-selftest
	@echo "hardware-images: every smoke image is built under build*/"

smoke-hardware:
	@$(call smoke_preflight,build-mk2/konaos-mk2.bin,all)
	$(PYTHON) tools/serial_smoke.py --mode normal --port $(or $(SERIAL_PORT),$(KOS_SERIAL_PORT))

smoke-hardware-hwtest:
	@$(call smoke_preflight,build-mk2/konaos-mk2.bin,all)
	$(PYTHON) tools/serial_smoke.py --mode hwtest --port $(or $(SERIAL_PORT),$(KOS_SERIAL_PORT))

# Console mode: the console-serial variant, whose whole dynamic console
# is this serial lane.  The host sync is sent while the banner is
# pending, as for the other console smoke modes.

smoke-hardware-console-serial:
	@$(call smoke_preflight,build-console-serial-selftest/konaos-console-serial-selftest.bin,console-serial-selftest)
	$(PYTHON) tools/serial_smoke.py --mode console-serial --port $(or $(SERIAL_PORT),$(KOS_SERIAL_PORT))

smoke-hardware-fs:
	@$(call smoke_preflight,build-fs-selftest/konaos-fs-selftest.bin,fs-selftest)
	$(PYTHON) tools/serial_smoke.py --mode fs --port $(or $(SERIAL_PORT),$(KOS_SERIAL_PORT))

smoke-hardware-shell:
	@$(call smoke_preflight,build-console-serial-selftest/konaos-console-serial-selftest.bin,console-serial-selftest)
	$(PYTHON) tools/serial_smoke.py --mode shell --port $(or $(SERIAL_PORT),$(KOS_SERIAL_PORT))
