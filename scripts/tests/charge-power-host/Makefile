# SPDX-License-Identifier: BSD-2-Clause-Patent
# The charge screen's ChargePower.c against made-up hardware, and ChargeLog.h.
# `make run`.  The EDK2 headers come from ../fwcheck (EDK2_DIR to use a tree
# you have).
TOP   = ../../..
DRV   = $(TOP)/Platform/Anbernic/VitaPro/Drivers/ChargeScreenDxe
EDK2 := $(shell python3 -B ../fwcheck/acpi.py headers)
ARCH := $(if $(filter aarch64 arm64,$(shell uname -m)),AArch64,X64)
CFLAGS = -std=gnu11 -O1 -g -w -DMDEPKG_NDEBUG -fshort-wchar -fno-builtin \
	-fsanitize=address,undefined \
	-include Uefi.h -I. -I$(DRV) -I$(TOP)/Silicon/Rockchip/Include \
	-I$(TOP)/Silicon/Rockchip/RK3576/Include \
	-I$(EDK2)/MdePkg/Include -I$(EDK2)/MdePkg/Include/$(ARCH) \
	-I$(EDK2)/MdeModulePkg/Include -I$(EDK2)/ArmPkg/Include

run: charge-power-host
	./charge-power-host

charge-power-host: test.c $(DRV)/ChargePower.c $(DRV)/ChargePower.h $(DRV)/ChargeLog.h
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f charge-power-host
