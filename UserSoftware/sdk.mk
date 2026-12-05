# The native SDK. Applications may override either path for an SDK kept elsewhere.
BOARD ?= mk2
export BOARD
ifneq ($(BOARD),mk2)
$(error BOARD must be mk2, not "$(BOARD)")
endif
KOS_SDK_ARCHIVE ?= ../../build-mk2/sys/kos-sdk-0.2.0-mk2.tar.gz
KOS_SDK_ROOT ?= build/kos-sdk-0.2.0-mk2
