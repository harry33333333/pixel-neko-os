## Pixel Neko OS v26A451d — Snow Neko（VMware SVGA3D 围栏唤醒、百度跳转崩溃与文件对话框筛选按钮修复）

**版本**：`26A451d`（Darwin 26A451d · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 修复内容

#### 1. VMware SVGA 3D 加速自检 `FIFO fence timeout`（`vmwgfx`）
- **现象**：VMware Workstation 下 `svga3d_backend_init()` 完成后，在 `svga3d_selftest()` 第一阶段 3D 绘制与 `READBACK_GB_IMAGE` 时触发 `[SVGA3D] fault: FIFO fence timeout -> falling back to VMware SVGA II (2D intact)`，导致无法启用 3D 硬件加速。
- **根因**：
  1. `drivers/pdv/vmwgfx/vmwgfx.c` 中 `svga_fifo_emit()` 仅使用编译器屏障 `mmio_barrier()`，在写入 `SVGA_FIFO_NEXT_CMD` 与读取 `SVGA_FIFO_BUSY` 之间缺少硬件 `mfence`；在 x86-64 TSO 下可能发生 store-load 重排，Guest 读到旧的 `BUSY == 1` 而 Host 已清空 `BUSY = 0` 并休眠，遗漏 `SVGA_REG_SYNC` 唤醒。
  2. `drivers/pdv/vmwgfx/svga3d.inc` 中 `svga3d_emit_fence_wait()` 仅固定自旋 `200000` 次 `pause`（在高频 CPU 上仅约 10–25 ms），既未在等待期间主动触发 `SVGA_REG_SYNC` 唤醒宿主机 FIFO 线程，也不足以覆盖 VMware 首次 3D 着色器编译与回读的冷启动耗时。
  3. `svga3d_selftest()` 创建渲染目标表面时未附带 `SVGA3D_SURFACE_HINT_RT_LOCKABLE` 标志。
- **修复**：
  - `svga_fifo_emit()` 在更新 `SVGA_FIFO_NEXT_CMD` 前后插入真实硬件 `mfence`（`svga_hw_mb()`）。
  - `svga3d_emit_fence_wait()` 快速自旋 4096 次后主动写入 `SVGA_FIFO_BUSY = 1` + `SVGA_REG_SYNC = 1` 唤醒宿主机，并改用 `g_kapi->monotonic_ns` 进行基于单调时钟的限时等待（3D 初始化/自检阶段 3.0 s、稳态渲染 1.5 s），在 FIFO 仍有未读命令且 `BUSY == 0` 时重新唤醒；若真超时则输出详细诊断信息（`want/got/next/stop/fifo_busy/reg_busy`）。
  - `svga3d_selftest()` 为自检 RT 补充 `SVGA3D_SURFACE_HINT_RT_LOCKABLE`；新增 `scripts/test_svga3d.c` 延迟围栏 + `SVGA_REG_SYNC` 唤醒回归测试（2561 项断言全部通过）。

#### 2. 浏览器在百度页面点击链接跳转崩溃（`#PF CR2=0x1f59`）
- **现象**：打开百度首页并点击任意链接跳转时，浏览器在清理旧页面 JS 运行环境（`neko_js_destroy()` → `JS_RunGC()` → `__JS_FreeAtom()`）阶段发生页错误崩溃（`#PF err=0x4 CR2=0x0000000000001f59`）。
- **根因**：
  - `apps/browser/js/url_encoding.c` 的 `neko_url_construct()` 在构造 `new URLSearchParams("?a=1")` 时，对 `JS_ToCStringLen` 返回的 `s` 执行了 `s++` 以跳过前导 `'?'`，随后将偏移后的 `s` 直接传入 `JS_FreeCString(ctx, s)`。
  - `JS_FreeCString` 按 `s - sizeof(JSString)` 反推 `JSString` 头指针时向后偏移了 1 字节，导致 `--JS_REF_COUNT` 错位减 1 破坏了原字符串的 `ref_count`（变成负值）与 `len` 字段，进而提前释放了仍被字节码引用的字符串 Atom，最终在页面跳转销毁 JS 运行时进行 GC 时对空闲 Atom 槽位发生二次释放崩溃。
  - 同时排查发现 `apps/browser/third_party/quickjs/quickjs.c` 中 `JS_ConcatString2()` 的原地拼接分支未检查 `p1->atom_type == 0`，存在原地改写已驻留 Atom 字符串的潜在风险。
- **修复**：
  - `neko_url_construct()` 使用独立游标 `q`/`qlen` 跳过前导 `'?'`，释放时始终将原始未偏移的 `s` 传给 `JS_FreeCString(ctx, s)`（并审计了 `apps/browser/` 全部 `JS_FreeCString` 调用，确认无同类问题）。
  - `JS_ConcatString2()` 增加 `p1->atom_type == 0` 保护条件，避免原地修改 Atom。
  - 本地使用真实百度首页与 28 份外链脚本完整复现并验证所有链接点击及 `neko_js_destroy()` 零崩溃，且在 `tests/browser/js/test_string_dom.c` 新增 `URLSearchParams` 前导 `?` 与 Atom 拼接回归用例。

#### 3. 文件对话框右下角文件类型筛选按钮文字过大与越界
- **现象**：记事本等应用的“打开文件”对话框右下角筛选按钮（如 `文本文件 (*.txt;*.ini;*.md;*.c;*.h)`）使用了过大的 14px/16px 按钮字体且未按按钮宽度裁剪，文字向左侧覆盖文件名输入框并向右侧溢出窗口边界；同时部分应用未传递 `opts.zh`，导致中文标题与英文按钮标签混排。
- **修复**：
  - `sdk/libpxe/file_dialog.c` 改用与文件名输入框、侧栏一致的 12px 小号按钮（`pxe_draw_choice_btn(..., small=1)`）并按按钮内宽（`fw - 10`）进行 UTF-8 像素裁剪与省略号截断。
  - `sdk/libpxe/gfx.c` 为 `pxe_draw_button_modern()`、`pxe_draw_button()`、`pxe_draw_choice_btn()` 统一加入 TTF/位图按钮文本像素宽度裁剪与左边界钳制，防止任何按钮文本越界绘制。
  - 为 `apps/notepad/notepad.c`、`apps/cpanel/cpanel_theme.c`、`apps/player/player.c`、`apps/viewer/viewer.c`、`apps/vplayer/vplayer.c`、`apps/sysinfo/sysinfo.c` 补齐 `opts.zh` 传递；在 `apps/cpanel/tests/test_file_dialog_host.c` 新增筛选按钮字号与宽度裁剪回归测试。

#### 4. 版本信息同步
- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = d`
- `include/version.h`：`OS_BUILD` = `26A451d`、`OS_BUILD_DATE` = `2026-12-20 12:15:00 UTC`、`OS_FULL_STRING` = `Pixel Neko OS (Darwin 26A451d - Codename Snow Neko)`
- `boot/limine.conf`、`boot/limine-installed.conf` 与 `apps/install/install.c` 同步更新为 `26A451d`
- 新增发布说明 `docs/release-v26A451d.md`
