## Pixel Neko OS v26A415b — Snow Neko

本版聚焦底层可执行文件加载器与内存准入基线升级，彻底突破原 8 MiB `.pxe` 文件体积上限，为大型现代浏览器、游戏及后续 Aero / TrueType 基础设施打通底层加载链路，并将早期内存不足拒启界面统一为蓝屏警告（beta 分支预发布版，构建后将直接覆盖同标签预发布 ISO）。

### 变更与优化内容

- **PXE 可执行文件体积上限扩大至 256 MiB，并重构为 64 KiB 流式分段加载**
  - 将 `kernel/process/pxe.c` 与 `sdk/tools/mkpxe.py` 中的 `PXE_MAX_FILE_BYTES` 从 `8 MiB` 提升至 **`256 MiB`**（Ring 0 PXE 槽位仍保持 16 MiB 安全隔离上限）。
  - 重构 `pxe_spawn_file()`、Ring 3 / Ring 0 ELF64 加载器与重定位器：移除整文件 `kmalloc(file_sz)` + `vfs_read_file()`，全面改用 `vfs_stream_open` / `vfs_stream_seek` / `vfs_stream_read` 配合临时 `64 KiB`（16 页 PMM，加载完即释放）流式分块完成 CRC32 校验、`PT_LOAD` 分段装填与 `SHT_RELA` 批量重定位，彻底杜绝大程序加载时的内核堆内存永久滞留与大块连续物理内存依赖。
  - 优化 `pxe_write_va_via_pml4()` 与 `pxe_write_r0_seg()`：由逐字节查页表写入升级为按页分块 `memcpy`，大幅加速大体积 `.pxe` 应用冷启动速度。
  - 同步更新 `docs/executable_develop.md` 与 `docs/BROWSER.md` 工具链说明，明确 `256 MiB` 上限与 `64 KiB` 流式分段加载机制。
- **256 MB 最低系统内存启动硬拦截与蓝屏警告（BSOD）**
  - 在 `kernel/core/main.c` 早期帧缓冲就绪后新增 `enforce_minimum_ram_or_halt()`：针对 Core 2 / DDR2+ 最低硬件基线，小于 256 MB 规格的内存配置（扣除 BIOS/ACPI/MMIO 预留容差后，`total_memory_bytes < 240 MiB` 或 `total_usable_bytes < 224 MiB`）将显示与 `process_kill` 终止 System Idle Process (PID 0) 一致的全屏深蓝背景（`RGB(0, 0, 128)`）白色等宽停机警告（`*** STOP: 0x0000007E (INSUFFICIENT_SYSTEM_MEMORY)`），清晰展示实测安装/可用内存与最低硬件要求并安全停机。
- **版本号更新至 `v26A415b`**
  - 同步更新 `include/version.h` 与 `README.md` 版本号至 `26A415b`。
