# kirin9000c-hvgr-dkms

Standalone out-of-tree / DKMS kernel module repository for the **HiSilicon Maleoon 910 GPU** (`hvgr_v200` / `p0000301`) on **HUAWEI QingYun W515x-B016** (Kirin 9000C), ported to Linux 6.18+ LTS.

## Features
- Keeps `linux-kirin9000c-lts` cleanly decoupled from vendor GPU KMD code.
- Exposes `/dev/hvgr0` with full ABI compatibility for `libGFX_hisi.so` and [maleoon910-wayland-compat](https://github.com/meanlint/maleoon910-wayland-compat).
- Shares zero-copy PRIME `dma-buf` buffers with the native `hisi-dpu` Atomic DRM/KMS driver.
- Uses standard Linux regulator (`gpu-supply = <&reg_g3d>`), CRG reset (`crg-reset`), and `/lib/firmware/jmcp_riscv_cf.bin`.

## Build & Install

```bash
make KDIR=../linux-kirin9000c-lts/build/obj-6.18
make install-firmware
make install KDIR=../linux-kirin9000c-lts/build/obj-6.18
```
