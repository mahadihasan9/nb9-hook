# SPDX-License-Identifier: MIT
#
# Out-of-tree build against the prepared earth kernel tree:
#
#   make -C ../earth-kernel-fix-apatch/android_kernel_xiaomi_earth \
#        O=../earth-kernel-fix-apatch/out M=$PWD ARCH=arm64 \
#        CROSS_COMPILE=aarch64-linux-gnu- modules
#
# scripts/build.sh does this inside the toolchain container and produces
# both nb9.ko (RT/NB9 601..630) and qx.ko (QX 0x800..0x812).

obj-m += nb9.o
obj-m += qx.o

# RT / NB9 ABI (Telegram kernel.h): ioctl 601..630 through sys_ioctl.
nb9-objs := \
	src/nb9_main.o \
	src/nb9_entry.o \
	src/nb9_bp.o \
	src/nb9_mem.o \
	src/nb9_proc.o \
	src/nb9_hook.o \
	src/nb9_touch.o \
	src/nb9_gyro.o \
	src/nb9_tracking.o

# QX ABI (qx-对接.h): char device, ioctl 0x800..0x812.  Reuses the common
# breakpoint/memory/hide/gyro engine; MODULE_BASE has its own 24-byte code.
qx-objs := \
	src/qx_main.o \
	src/nb9_bp.o \
	src/nb9_mem.o \
	src/nb9_proc.o \
	src/nb9_gyro.o \
	src/nb9_tracking.o

ccflags-y += -I$(src)/src

KBUILD_MODPOST_WARN := 1

.PHONY: clean
clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
