## Pixel Neko OS v26A415b — Snow Neko

本版在 `v26A415a` 256 MiB PXE 流式加载与 256 MB 最低内存基线的基础上，统一早期内存不足拒启界面的蓝屏风格，并同步完善 SDK/PXE 文档与版本标识（beta 分支预发布版，构建后将直接覆盖同标签预发布 ISO）。

### 变更与优化内容

- **256 MB 最低内存启动拦截统一为蓝屏警告（BSOD）**
  - 更新 `kernel/core/main.c` 中的 `enforce_minimum_ram_or_halt()`：当系统已安装内存或可用内存低于 256 MB 基线时，改为与 `process_kill` 终止 System Idle Process (PID 0) 一致的全屏深蓝背景（`RGB(0, 0, 128)`）白色等宽停机警告（`*** STOP: 0x0000007E (INSUFFICIENT_SYSTEM_MEMORY)`），清晰展示实测安装/可用内存与最低硬件要求并安全停机。
- **PXE 工具链与开发文档同步升级**
  - 更新 `docs/executable_develop.md` 与 `docs/BROWSER.md`：明确 `*.pxe` 单文件体积上限已扩大至 **`256 MiB`**（`PXE_MAX_FILE_BYTES`），内核采用临时 `64 KiB` 流式分段加载（CRC32、`PT_LOAD` 装填与 `SHT_RELA` 重定位），不再受原 8 MiB 整文件内存缓冲限制。
- **版本号更新至 `v26A415b`**
  - 同步更新 `include/version.h` 与 `README.md` 版本号至 `26A415b`。
