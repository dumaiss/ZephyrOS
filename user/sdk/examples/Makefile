# KonaOS SDK examples.
#
# Build with `make` where this directory sits next to the unpacked SDK
# (KOS_SDK_ROOT names the SDK): every example is one exe_program line
# from the SDK's mk/kos.mk, and the packed programs land in
# build/user/<name>.exe.  The same sources are built into the OS tree's
# helloworld demo image (user/helloworld/Makefile), so an example that
# breaks fails the normal `make check` run too.

KOS_SDK_ROOT ?= ..
include $(KOS_SDK_ROOT)/mk/kos.mk

$(eval $(call exe_program,hello,.,hello.c,STACK=256))

# The far-code example: fardemo_far.c is the CODE segment `far` in the
# CODE zone `exec`, linked at 8000h. Its `__banked` entry is called as
# plain C through the SDK's trampoline.
$(eval $(call exe_program,fardemo,.,fardemo.c fardemo_far.c,STACK=256,\
	ZONES=exec=4+2/code,OVERLAYS=far@exec,PLACE=fardemo_far.c=far))

$(eval $(call exe_program,files,.,files.c,STACK=256))

# TUI SDK examples: core screen/window/style/key use, the symbolic key
# report, the optional widget form, and the form driven by the mouse.
$(eval $(call exe_program,tui_demo,.,tui_demo.c,STACK=512,LIBS=tui))
$(eval $(call exe_program,tui_keys,.,tui_keys.c,STACK=512,LIBS=tui))
$(eval $(call exe_program,tui_dialog,.,tui_dialog.c,STACK=512,\
	LIBS=tui_widgets:tui))
$(eval $(call exe_program,tui_mouse,.,tui_mouse.c,STACK=512,\
	LIBS=tui_widgets:tui))

# The graphics example: libgfx's pointer following the mouse.
$(eval $(call exe_program,gfx_mouse,.,gfx_mouse.c,STACK=256,LIBS=gfx))

# The far-data example: levels.c is the bound DATA segment in the data
# zone `lv`, shown by a view. fardata_far.c is a separate CODE segment
# in the CODE zone `exec`.
$(eval $(call exe_program,fardata,.,fardata.c levels.c fardata_far.c,\
	ZONES=exec=4+2/code:lv=2+1,OVERLAYS=far@exec,DATASEGS=levels@lv,\
	PLACE=levels.c=levels:fardata_far.c=far,STACK=256))

# `make` packs every program listed here; each declaration is a target of
# its own name too (`make fardemo`).
.DEFAULT_GOAL := all
all: hello fardemo files fardata tui_demo tui_keys tui_dialog tui_mouse \
	gfx_mouse
