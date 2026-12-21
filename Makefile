SHELL := /bin/bash

KDIR ?= /lib/modules/$(shell uname -r)/build
JOBS ?= $(shell nproc)
INSTALL_MOD_DIR ?= extra

.PHONY: all clean install install-firmware

all:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 -j"$(JOBS)" modules

clean:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 clean

install: all
	sudo $(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 INSTALL_MOD_DIR="$(INSTALL_MOD_DIR)" modules_install
	@KREL=$$(cat "$(KDIR)/include/config/kernel.release" 2>/dev/null || uname -r); \
	echo "[hvgr] Running depmod -a $${KREL}"; \
	sudo depmod -a "$${KREL}"

install-firmware:
	@if [[ -f /vendor/firmware/jmcp_riscv_cf.bin ]]; then \
		sudo install -Dm644 /vendor/firmware/jmcp_riscv_cf.bin /lib/firmware/jmcp_riscv_cf.bin; \
		echo "[hvgr] Installed /lib/firmware/jmcp_riscv_cf.bin"; \
	else \
		echo "[hvgr] WARNING: /vendor/firmware/jmcp_riscv_cf.bin not found"; \
	fi
