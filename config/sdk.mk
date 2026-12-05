# The standalone SDK release version.
#
# `make sdk` names its tree and tarball build-mk2/sys/kos-sdk-$(KOS_SDK_VERSION)-mk2.
# The ABI number written into the SDK's VERSION file is read from
# formats/include/exe.h (EXE_MK2_ABI_VERSION), never copied here: the two
# drift apart silently if it is.
KOS_SDK_VERSION := 0.2.0
