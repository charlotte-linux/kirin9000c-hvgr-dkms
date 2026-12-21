# kirin9000c-hvgr-dkms

面向海思麒麟 9000C（Maleoon 910 / `hvgr_v200` / `p0000301`）的独立 GPU 内核模块（`hvgr_kmd.ko`），已适配 Linux 6.18 LTS。

将 GPU 驱动独立出内核主仓后，内核升级与 GPU 驱动迭代可以解耦维护，同时便于通过 DKMS 或直接编译安装。

> 本项目基于华为公开的 GPL-2.0 GPU 内核驱动源码适配移植，与华为及海思无官方关联。**仓库不包含固件二进制 `jmcp_riscv_cf.bin` 及任何闭源用户态图形库**，需从本机原厂系统分区自行提取。

## 主要适配内容

- 适配 Linux 6.18 内核 API（VM/MMU、DMA-BUF、workqueue、timer、platform/regulator 接口等），通过 `/dev/hvgr0` 暴露与原厂 `libGFX_hisi.so` 兼容的 ioctl 接口。
- 零拷贝 PRIME DMA-BUF 共享，直接对接 `linux-kirin9000c-lts` 中的 `hisi-dpu` DRM/KMS 与 [maleoon910-wayland-compat](https://github.com/charlotte-linux/maleoon910-wayland-compat)。
- **B250 Vulkan 队列 ABI 对齐**：补齐 `wq_opt_para_jit_memory` 中的第二组写回指针数组，使 `sizeof(wq_work_entry)` 从 B236 的 `360` 字节对齐到 B250 的 `552` 字节，修复 Vulkan 队列分配失败（如 GTK4 / Flatseal）。
- **GPU CQ 异步 `dma_fence` / `dma_resv` 导出（`HVGR_IOCTL_EXPORT_CQ_SYNC_FD`）**：跟踪每条 CQ 队列的提交序号与环形缓冲完成进度，在硬件 `STOP` 中断确认流水线排空后释放 `dma_fence`，支持导出标准 Linux `sync_file` 并可选直接附加到指定 DMA-BUF 的 `dma_resv`（读写围栏），为 KWin 6、Chromium/Electron 与 `charlotte_dpu_drm` 提供零阻塞异步同步。
- **Maleoon 910 动态调频（`hvgr_charlotte_devfreq.c`）**：接入标准 Linux `devfreq`（`/sys/class/devfreq/e9fc0000.hvgr`），通过 `hw_vote1`（`0xe9f40000`）在原厂 13 档 OPP（`279–750 MHz`）间动态调频，针对桌面交互启用了 `10 ms` 轮询、`20%` 升频阈值、`300 ms` 升频保持与阶梯缓降。

## 前置依赖

1. 已编译好的内核构建目录（如 `../linux-kirin9000c-lts/build/obj-6.18`）或对应内核 headers。
2. 从原厂麒麟/UOS 分区提取 GPU 固件并放到 `/lib/firmware/jmcp_riscv_cf.bin`。
3. 用户态图形栈请配合 [maleoon910-wayland-compat](https://github.com/charlotte-linux/maleoon910-wayland-compat)。

## 编译与安装

```bash
# 在当前运行内核下直接编译（默认使用 /lib/modules/$(uname -r)/build）
make

# 或指定自定义内核构建目录编译
make KDIR=../linux-kirin9000c-lts/build/obj-6.18

# 如果当前系统已有 /vendor/firmware/jmcp_riscv_cf.bin，可顺手安装固件
make install-firmware

# 安装到 /lib/modules/<krel>/extra/hvgr_kmd.ko 并自动运行 depmod
make install
```

> 若目标内核开启了 `CONFIG_DEBUG_INFO_BTF_MODULES=y`，每次重新链接 `vmlinux` 后请执行 `make clean && make install` 重新生成匹配的模块 BTF。

## 运行期调频参数

```bash
# 查看当前频率、可用档位与频点切换统计
cat /sys/class/devfreq/e9fc0000.hvgr/cur_freq
cat /sys/class/devfreq/e9fc0000.hvgr/trans_stat

# 调整最低频率（默认 430 MHz，可降至 279 MHz 省电或设为 750 MHz 锁满频）
echo 279000000 | sudo tee /sys/class/devfreq/e9fc0000.hvgr/min_freq

# 调整升频后高位保持时间（毫秒，默认 300）
echo 200 | sudo tee /sys/module/hvgr_kmd/parameters/gpu_hold_ms
```

## 许可证

[GPL-2.0-only](LICENSE)
