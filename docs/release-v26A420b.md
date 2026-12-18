## Pixel Neko OS v26A420b — Snow Neko

本版聚焦 **全系统 TrueType ClearType 平滑字体实装生效** 以及 **Neko Browse 浏览器内存膨胀、泄漏与多核卡死根治**（beta 分支预发布版，CI 构建并通过全部单测与 QEMU 烟雾测试后自动发布至 `v26A420b` 预发布）。

### 变更与修复内容

- **全系统 TrueType ClearType 平滑字体正式生效（桌面、窗口管理器与系统内置应用）**
  - **激活内核与 `libpxe` TrueType 渲染路由**：默认开启 `wm/font_ttf.c` 的 `g_ttf_legacy_override = 1`，并在 `sdk/libpxe/gfx.c` 中将 `RGB32` 表面上的 `pxe_draw_text()` / `pxe_draw_text_small()` 与 `pxe_text_width()` / `pxe_text_width_small()` 统一路由至 FreeType 2 ClearType 子像素抗锯齿管线。
  - **修复 `gfx_ttf.c` 蓝色通道误判与多线程竞争**：移除 `rgb32_fg <= 255u` 调色板误判逻辑（修复深蓝 `0x000080` / 纯蓝 `0x0000FF` 被错误映射的问题）；在 Ring 0 (`wm/font_ttf.c`) 与 Ring 3 (`sdk/libpxe/gfx_ttf.c`) 为 FreeType 实例与字形缓存补齐自旋锁同步，并优化 `NotoSans` 升部基线偏移以避免标题栏、按钮与小号行距文字裁切。
  - **系统内置 GUI 应用升级至 32 位 `PXE_CANVAS_RGB32`**：升级「关于本机」「系统信息」「任务管理器」「控制面板」「文件管理」「记事本」「计算器」「时钟」「CPU 检测」「拼图」至 `RGB32` 表面以启用平滑抗锯齿字体（命令行 `cmd` 保留 `PAL8` 以维持 8px 等宽字符网格）；同步改进任务管理器内存列单位显示（支持 `K` / `M` / `G` 动态缩放）及浏览器 UI 栏比例字体裁切。
- **根治内核 SMP 虚拟内存 TLB Shootdown 死锁与 VMA 碎片**
  - **批量 Unmap / Protect 与锁外 TLB Shootdown**：在 `include/vmm.h` / `kernel/mm/vmm.c` 新增 `vmm_unmap_page_nosync()`，重构 `kernel/mm/vm.c` 的 `process_vm_unmap()`（按 1 MiB / 256 页分批收集物理帧，释放 `proc->lock` 后执行单次 `vmm_tlb_shootdown()` 再归还 PMM 物理页）与 `process_vm_protect()`，彻底消除多核线程在 `mimalloc` purge/decommit 期间持锁关中断发 IPI 引发的 AB-BA 假死。
  - **相邻 VMA 自动合并与 decommit 重试封顶**：`process_vm_map()` 自动合并相邻且权限一致的虚拟内存区域，防止高频 `unmap+remap` 导致 VMA 链表膨胀；`mimalloc` PXE 后端 `_mi_prim_decommit()` 的重映射循环增设 64 次上限避免无限自旋。
- **大幅降低 Neko Browse 浏览器内存占用与重页卡顿**
  - **消除启动冗余堆与系统字体重复拷贝**：将 `apps/browser/browser.pxi` 的 `heap_init_size` 从 `16M` 调整为 `64K`（避免 `sbrk` 预分配未使用的 8 MiB 物理页）；`renderer_platform.c` 与 `font_service.c` 直接零拷贝借用内核只读 TTF 共享池（`NEKO_TTF_FONT_R3_VA`）的 4 套系统字体，并对 `NotoSansSC-Bold.ttf` 进行跨标签页进程级单份缓存。
  - **修复跨页资源泄漏与峰值内存翻倍**：页面导航时自动释放上一页的远程 `@font-face` 字体并收缩超大 display list 缓冲；`image_cache.c` 改为单缓冲原地像素格式转换 / `WebPDecodeBGRAInto` 直接解码，限制单图尺寸（最大 4096×4096 / 8M 像素），并引入 24 MiB/标签页解码像素 LRU 预算。
  - **限流渲染帧队列、抑制脚本阶段重绘抖动与及时内存回收**：限制每标签页在途帧数上限为 2 帧（防止 32×3 MiB 帧队列堆积）；页面 `<script>` 批量执行期间将 DOM 变更合并为 150 ms 渐进重绘，脚本执行完毕后立即触发 QuickJS GC 与 `pxe_mimalloc_trim()`；在浏览器启动时将 HTTP 内存缓存上限收紧至 16 MiB（避免 Live CD 只读模式下常驻 64 MiB）并调优 `mimalloc` purge 延迟（250 ms / 2×）配合定期与切页回收。
- **版本号更新至 `v26A420b`**
  - 同步更新 `Makefile`、`include/version.h` 与 `README.md` 至 `26A420b`。
