SHELL := /bin/bash

KDIR ?= $(abspath ../linux-kirin9000c-lts/build/obj-6.18)
JOBS ?= $(shell nproc)
INSTALL_MOD_DIR ?= extra

.PHONY: all clean install install-firmware

all:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 -j"$(JOBS)" modules

clean:
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 clean

install: all
	sudo $(MAKE) -C "$(KDIR)" M="$(CURDIR)" ARCH=arm64 INSTALL_MOD_DIR="$(INSTALL_MOD_DIR)" modules_install
	@KREL=$$($(MAKE) -s -C "$(KDIR)" kernelrelease); \
	echo "[hvgr] Running depmod for $$KREL ..."; \
	sudo depmod -a "$$KREL"

install-firmware:
	@if [[ -f /vendor/firmware/jmcp_riscv_cf.bin ]]; then \
		sudo install -Dm644 /vendor/firmware/jmcp_riscv_cf.bin /lib/firmware/jmcp_riscv_cf.bin; \
		echo "[hvgr] Installed /lib/firmware/jmcp_riscv_cf.bin"; \
	else \
		echo "[hvgr] WARNING: /vendor/firmware/jmcp_riscv_cf.bin not found"; \
	fi
