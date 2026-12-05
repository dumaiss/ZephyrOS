# KonaOS helloworld demo image.
#
# The top-level Makefile includes this fragment, so the demos are
# declared here with one exe_program line from the SDK rules.  Their
# sources live with the SDK's examples (user/sdk/examples): the demo
# image boots the very programs the standalone SDK ships, so a broken
# example fails this image too.
#
#   make build-mk2/sys/user/hello.exe     build the demo in the production tree
#   make helloworld-image         boot it as /system/hello.exe
#
# STAGE=1 copies the packed program into $(MODULES) so the selected
# recovery manifest can name it.  Add a demo by dropping a .c file into
# user/sdk/examples and adding its own exe_program line (docs/sdk.md).

$(eval $(call exe_program,hello,user/sdk/examples,hello.c,STACK=256,STAGE=1))

# Far-code demo: fardemo_far.c is linked at 8000h as segment 1,
# the CODE segment `far` of the CODE zone `exec`.
$(eval $(call exe_program,fardemo,user/sdk/examples,\
	fardemo.c fardemo_far.c,STACK=256,STAGE=1,\
	ZONES=exec=4+2/code,OVERLAYS=far@exec,PLACE=fardemo_far.c=far))
