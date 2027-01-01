# Pixel Neko OS 原生可执行程序开发指南（PXE SDK v1.1 / `v26A475a`）

本指南对应当前 **`v26A475a`** 的 `sdk/`（头文件、libpxe 运行时、crt0、`pxe_app.mk` 与 `mkpxe.py`）。Pixel Neko OS 的应用程序与系统工具统一采用**双特权环原生可执行文件体系（`*.pxe`, Pixel Executable v1.0）**，全面支持 UTF-8 简体中文显示、Rime 拼音输入法（`PXE_KEY_UTF8`）、动态界面语言切换、Ring 3 SMP 多线程与 Futex（`<pxe/thread.h>`）、图形窗口合成（Compositor）、VFS 文件系统、8 通道整数软件混音引擎、动态显示能力查询、Neko 主题体系、ClearType TrueType 字体、文件对话框、SSE2 2D 混合库、`libsdl_pxe` 轻量 SDL3 适配层、POSIX 运行时及特权系统管理。

> ⚠️ **先读：应用二进制兼容性（v26A475a）**
>
> **当前内核不再保证能启动旧版 SDK 构建的 `*.pxe` 二进制**（特别是 Neko Browse v3
> / POSIX 运行时那一次大更新之前发布的应用）。这不是缺陷，本版本**不提供旧二进制兼容层**，
> 旧应用需要由开发者**用当前仓库的 `sdk/` 重新编译**后才能启动。
>
> 升级旧应用的步骤：
>
> 1. 用当前仓库的 `sdk/` 目录整体替换旧 SDK（**不要**只拷头文件，也不要混用旧
>    `libpxe` / `crt0` 对象）；删除旧的 `build/` 与 `sdk/lib/obj_*` 中间产物后 `make clean && make`；
> 2. 重新编译你的源码（容器由 `sdk/tools/mkpxe.py` 重新打包）——不要复用旧的 `.pxe`；
> 3. 若你的代码直接调用 `NEKO_SYSCALL_*` 或使用硬编码的结构体偏移/尺寸，改为使用
>    `<pxe/*.h>` 的 libpxe 包装函数，并对所有 ABI 结构体先 `memset(&x, 0, sizeof x)`；
> 4. 参考下文 §3.6 的“v26A415b → v26A454b 新增能力速查”把旧应用真正更新到新能力。
>
> `PXE_ABI_VERSION_1_0 (0x0100)` 是 `*.pxe` 容器格式版本，**不等于**应用/内核的完整兼容
> 承诺。结构体只允许在尾部追加字段（旧字段偏移保持不变），因此必须用 `sizeof()` 并
> 零初始化结构体，切勿写死大小。以后每次内核版本更新，请用**同一版本仓库内的 sdk**
> 重新构建应用。

---

## 一、 架构概述与双环模型

### 1.1 文件格式与存储布局

- **`*.pxe` 容器（`PXE\x01`）**：由 [sdk/tools/mkpxe.py](../sdk/tools/mkpxe.py) 将声明式清单（`*.pxi`）与位置无关 ELF64 可执行体（`PIE`）打包而成，结构定义见 [sdk/include/pxe/format.h](../sdk/include/pxe/format.h)：
  - **128 字节 `pxe_header_t`**：魔数 `0x01455850u`（`"PXE\x01"`）、`abi_version = 0x0100u`、`arch = 0x8664u`（x86_64）、`exec_ring`（`3` 或 `0`）、`subsystem`、`flags`、`stack_size`、`heap_init_size`、`def_win_w/h`、`min_win_w/h`、全文件 IEEE 802.3 CRC32 校验、`app_name` 与 `app_version`，以及 **`heap_max_size`（0x78 处，追加字段）**：`sbrk` 堆上限；`0` 表示旧镜像默认值 **1 GiB**（`PXE_HEAP_MAX_DEFAULT`），最大 **4 GiB**（`PXE_HEAP_MAX_LIMIT`）。`.pxi` 可用 `heap_max_size` 设置。
  - **384 字节 `pxe_resource_t`**：内嵌 `16x16` 8-bit 索引色图标（`255` 为透明）、窗口标题 `title`、作者 `author`、文件扩展名关联 `ext_assoc`（如 `"txt,log,md"`）。
  - **4096 字节对齐的 ELF64 PIE 载荷**：单文件大小上限 **`256 MiB`**（`PXE_MAX_FILE_BYTES`，由 `mkpxe.py` 与内核同步校验）。内核通过 `vfs_stream_open` / `vfs_stream_seek` / `vfs_stream_read` 配合临时 `64 KiB`（16 页 PMM，加载完即释放）流式分段完成 CRC32 校验、`PT_LOAD` 分段装填与 `SHT_RELA` 批量重定位（按页分块拷贝），无需整文件 `kmalloc`；Ring 0 槽位仍保持 `16 MiB` 安全隔离上限。
- **磁盘部署路径**：
  - 内置系统应用：`\APPS\*.pxe`（包含 `about`、`clock`、`calc`、`notepad`、`cpanel`、`player`、`vplayer`、`browser`、`viewer`、`files`、`sysinfo`、`cpuz`、`taskmgr`、`install`）
  - 默认游戏：`\GAME\*.pxe`（`puzzle`、`solitaire`、`gomoku`、`aerochess`、`2048`、`minesweeper`、`othello`）
  - 桌面快捷方式：`\Desktop\*.pnk`，图标位置保存在 `\Desktop\.desktop-layout`
  - 用户双击文件管理（`files.pxe`）中任意 `.pxe`（或关联扩展名的文件）即可由内核动态加载运行。

### 1.2 Ring 3 与 Ring 0 执行对比

| 特性 | Ring 3 用户态（`PXE_RING = 3`，默认） | Ring 0 特权态（`PXE_RING = 0`） |
| :--- | :--- | :--- |
| **适用场景** | 普通 GUI 应用、工具、媒体播放器、设置客户端 | 系统信息、CPU 检测、磁盘分区/安装器、任务管理器（如 `sysinfo`、`cpuz`、`taskmgr`、`install`、`mini_taskmon`） |
| **编译参数** | `-fPIE -msse2` | `-fPIE -mgeneral-regs-only`（禁用 SSE/FPU） |
| **入口与运行库** | `crt0_r3.asm` (`_start`) + `runtime_r3.c` | `crt0_r0.asm` (`_start_r0`) + `runtime_r0.c` |
| **地址空间** | 独立进程页表（W^X 隔离）、`SYSCALL`/`SYSRET` 系统调用 | 高半区动态 PIE 槽位（`0xFFFFFFFFC0000000`~`0xFFFFFFFFEFFFFFFF`，`16 MB` 槽宽），通过 `g_pxe_ring0_api`（`PXE_R0_API_VERSION = 0x0101u`）直接调用内核函数 |
| **安全与故障隔离** | 发生 `#PF`/`#GP` 异常仅终止当前应用并弹出 System Bomb 隔离窗，不影响系统稳定性 | 启动非内置路径需经桌面特权确认框；拥有硬件/进程底层能力 |

> 注意：`SHM` 共享窗口画布槽步长在 `v26A220a` 中已扩展为 **`NEKO_SHM_STRIDE = 0x04000000ULL`（64 MB）**，足以支持 `4K+` 超高分辨率真彩色可调大小窗口表面映射。

> Ring 0 移植示例：[`apps/cpuz`](../apps/cpuz) 将 libcpuid 的 x86 识别内核裁剪后静态链接进 `*.pxe`。该端口只保留 Intel/AMD/Centaur 数据库与 CPUID 逻辑，通过 `compat/` 映射 PXE 的字符串和堆接口；不加载 MSR 驱动、不读取本地 CPUID 转储文件，并在没有线程亲和 ABI 时按当前执行核心识别缓存与拓扑。libcpuid 的 BSD-2-Clause 原文保存在 [`apps/cpuz/libcpuid/COPYING`](../apps/cpuz/libcpuid/COPYING)。诊断报告通过 `Save Report As...` 对话框选择完整目标路径（必须是带盘符的绝对 `*.TXT` 路径），并支持键盘输入和 `Ctrl+V` 粘贴。

### 1.3 SDK 构建模式（`sdk/pxe_app.mk`，SDK v1.1）

`sdk/pxe_app.mk` 支持两种运行时（默认 classic，未知旧项目无需任何改动）：

| 变量 | 取值 | 说明 |
| :--- | :--- | :--- |
| `PXE_RING` | `3`（默认）/ `0` | Ring 3 用户态 / Ring 0 特权态 |
| `PXE_RUNTIME` | `classic`（默认） | freestanding：`crt0_r3.asm` + `libpxe_r3.a`，与旧式 C 应用一致，可配 `PXE_RING=0` |
| `PXE_RUNTIME` | `posix` | **仅 `PXE_RING=3`**：`crt0_r3_posix.asm` + picolibc + libc++/libc++abi + `libpxec.a`（pthread、BSD socket、stdio、mimalloc 等） |
| `PXE_ALLOC` | `default` / `mimalloc` | 仅 `PXE_RUNTIME=posix` 可设 `mimalloc`（链接 `libmimalloc_pxe.a`，头文件 `<pxe/mimalloc.h>`） |
| `PXE_CXX_STD` | 默认 `gnu++20` | posix C++ 应用 |
| `PXE_RTTI` | `1`（默认）/ `0` | posix C++：`-frtti` / `-fno-rtti` |
| `PXE_USE_SDL` | `0`（默认）/ `1` | 仅 `PXE_RUNTIME=posix`：链接 MIT 许可轻量 SDL3 适配层 `sdk/lib/libsdl_pxe.a`（头文件 `<SDL3/SDL.h>`，示例见 `sdk/examples/sdl_demo/`） |

POSIX 模式的头文件只在该模式下加入：`sdk/posix/include`（`<pxe/posix_*.h>` 胶水）、`sdk/libc/include`（picolibc）、
`sdk/libcxx/include`；classic 模式保留应用自己的 `compat/` 头文件。可参考完整示例
[`sdk/examples/posix_smoke`](../sdk/examples/posix_smoke) 与 [`sdk/libc/README.md`](../sdk/libc/README.md)。

---

## 二、 清单文件规范（`*.pxi`）

`.pxi` 采用 INI 语法，由 [sdk/tools/mkpxe.py](../sdk/tools/mkpxe.py) 解析：

```ini
[app]
name           = myapp
title          = "My PXE App"
author         = "Pixel Neko Developer"
version        = "1.0.0"
ring           = 3              ; 3 = Ring 3 用户态, 0 = Ring 0 特权态
subsystem      = GUI            ; GUI 或 BACKGROUND
flags          = SINGLE_INST | RESIZABLE
stack_size     = 64K            ; 支持 K / KB / M / MB 后缀
heap_init_size = 128K
def_w          = 360
def_h          = 240
min_w          = 260
min_h          = 180
; ext_assoc    = "txt,md"       ; 可选：关联双击打开的文件扩展名（嵌入 pxe_resource_t.ext_assoc，供 files.pxe 与 system\assoc.ini 协同解析）

[icon]
row00 = ................
row01 = ..000000000000..
row02 = .09999999999990.
...
row15 = ................
```

### 可选 `[app]` 标志（`flags`，支持 `|`、`,`、`+` 组合）

- `NONE`：无特殊标志
- `SINGLE_INST`（`PXE_FLAG_SINGLE_INST`）：单实例模式，重复启动时聚焦已运行窗口而非新开进程
- `RESIZABLE`（`PXE_FLAG_RESIZABLE`）：允许窗口右下角拖拽调整大小，内核会自动分配充足的窗口画布并发送 `PXE_EV_RESIZE` 事件
- `NO_CLOSE`（`PXE_FLAG_NO_CLOSE`）：隐藏标题栏关闭/折叠按钮
- `SYS_SETTINGS`（`PXE_FLAG_SYS_SETTINGS`）：授予 Ring 3 程序写系统显示/桌面配置的权限（如 `pxe_display_apply_mode()`、`pxe_display_set_mode()`；只读查询 `pxe_display_get_caps()` 不受此标志限制）

### `[icon]` 字符调色板

若省略 `[icon]`，打包器会自动填充默认 R3/R0 图标；若提供则必须完整编写 `row00` 到 `row15`（每行 16 个字符）：
- `.`、`_`、`-`：透明像素（索引 `255`）
- `0`~`9`、`a`~`f`（十六进制）：标准 16 色调色板索引（例如 `0`=黑，`7`=浅灰，`8`=深灰，`9`=蓝，`c`=红，`e`=黄，`f`=白）

---

## 三、 PXE SDK 核心头文件与 API 参考

头文件统一位于 [sdk/include/pxe/](../sdk/include/pxe/)，应用代码只需 `#include <pxe/sys.h>` 等对应头。

### 3.1 系统与动态显示能力（`<pxe/sys.h>`, `<pxe/abi.h>`）

- **进程、时间与启动参数**：
  - 入口函数支持标准 `int main(int argc, char** argv)`（`crt0_r3.asm` / `crt0_r0.asm` 传入 `argc`/`argv`，双击关联文档启动时 `argv[1]` 为目标路径；`SINGLE_INST` 重复唤醒通过 `PXE_EV_ACTIVATE` 事件的 `ev.text` 传递）
  - `void pxe_exit(int status)`、`int pxe_getpid(void)`、`void pxe_yield(void)`、`void pxe_sleep_ms(uint32_t ms)`、`uint64_t pxe_get_ticks(void)`、`void pxe_debug_log(const char* msg)`
  - `int pxe_spawn(const char* path, int argc, const char* const* argv)`、`int pxe_waitpid(int pid, int* out_status)`
  - `int pxe_get_rtc_time(pxe_rtc_time_t* out)`、`int pxe_sys_get_basic_info(pxe_basic_sysinfo_t* out)`（含 `ui_lang` 字段，取值为 `PXE_LANG_ZH` = `1` 或 `PXE_LANG_EN` = `0`）
  - `pxe_basic_sysinfo_t` 在 v26A450a 之后**尾部追加**了主题/背景字段：`desktop_color`（0x00RRGGBB 纯色桌面）、`ui_theme_pref`（偏好主题 0 Classic / 1 Neko Basic / 2 Neko Crystal）、`ui_theme_active`（当前生效主题）、`theme_pad[0]` 位掩码 **`PXE_THEME_PAD_DRAG_FULL_WIN`（0x01，拖动窗口时显示内容；否则仅显示边框）**、**`PXE_THEME_PAD_RESIZE_FULL_WIN`（0x02，缩放窗口时显示内容；否则仅显示边框）**。结构体以 `sizeof` 为准并请先零初始化。
  - v26A452d 起还有 `pxe_sleep_us(uint64_t us)`、`pxe_get_time_ns()`、`pxe_getrandom()`、`pxe_sys_query_meminfo()`、`pxe_get_unix_time_ms()` 与时间时区 API（见 `<pxe/sys.h>`）。
  - **多语言控制（`v26A280a` 新增）**：`int pxe_is_zh(void)`（判断当前系统是否处于简体中文模式）、`int pxe_set_language(int lang)`（需 `SYS_SETTINGS` 或 Ring 0，写入 `SYSTEM.PSE` 并广播全桌面窗口重绘）
- **显示能力探测与分辨率/色深控制（`v26A220a` 新增）**：
  - **`int pxe_display_get_caps(pxe_display_caps_t* out)`**：从当前激活的显卡驱动动态读取显示能力，核心字段如下：
    - `flags`：`PXE_DISP_FLAG_DRIVER_ACTIVE`（存在有效显卡驱动）、`PXE_DISP_FLAG_HW_2D`（硬件 2D 加速激活）、`PXE_DISP_FLAG_UNLIMITED_RES`（驱动已开启无人工上限模式）
    - `min_w` / `min_h`：固定从 `640x480` 起步（彻底移除 `320x200`）
    - `max_w` / `max_h`：当前显卡及系统内存允许的最大分辨率（回退无驱动模式时为 `1024x768`）
    - `current_w` / `current_h` / `current_bpp`：当前屏幕实际分辨率与色深
    - `vram_bytes`：显卡驱动精确探测到的显存字节数（如 ATI 2MB/4MB 或 VMware 实际分配显存）
    - `bpp_mask`：全局支持的色深掩码（`PXE_DISP_BPP_8` | `16` | `24` | `32`；无有效驱动回退时仅有 `8 | 16`）
    - `mode_count` 与 `modes[0..PXE_DISP_MAX_MODES-1]`：每个条目 `pxe_display_mode_t` 包含 `{ width, height, bpp_mask, preferred, refresh_hz }`（`refresh_hz=0` 表示旧式默认 60Hz）
    - `current_refresh_hz`：当前刷新率；`driver_name[48]`、`driver_status[48]`（**没有**旧文档中的 `fallback_reason` 字段）
  - `int pxe_display_set_mode(int width, int height, int bpp)` / `int pxe_display_apply_mode(int width, int height, int bpp)` 及 **`_ex(width, height, bpp, refresh_hz)`**：动态设置（并可选持久化保存）分辨率、色深与刷新率（需要 `.pxi` 携带 `SYS_SETTINGS` 标志或以 Ring 0 运行）。固定 LFB 模式仅登记待切换目标，应用应先请求用户确认，再调用 `pxe_display_set_mode()` 与 `pxe_system_reboot()`。
  - `int pxe_system_reboot(void)`：在用户明确确认后重启系统（需要 `SYS_SETTINGS` 权限）。
  - `int pxe_system_shutdown(void)`：关机；`pxe_settings_save()`：把当前会话设置写入 `SYSTEM.PSE`；`pxe_mouse_set_speed(1..5)`、`pxe_clock_set_options(show_date, show_seconds)`、`pxe_set_language(lang)`。
- **桌面、窗口外观与会话设置（`<pxe/sys.h>`，v26A451a+）**：
  - `pxe_desktop_set_color(rgb)`（`pxe_desktop_set_pattern()` 仅保留为返回 0 的兼容桩；8×8 pattern 已移除）、`pxe_desktop_set_wallpaper(path, mode)`、`pxe_desktop_set_wallpaper_mode(mode)`、`pxe_desktop_clear_wallpaper()`、`pxe_desktop_restore_default_wallpaper()`。
  - `pxe_set_drag_full_window(1/0)`：拖动窗口时显示完整内容（1）或仅显示虚线边框（0）。
  - **`pxe_set_resize_full_window(1/0)`（v26A452d 新增，`PXE_CFG_SET_RESIZE_FULL_WIN = 22`）**：缩放窗口时显示完整内容（实时预览，1）或仅显示虚线边框（0）；默认值 1。两项设置由内核持久化到 `SYSTEM.PSE`，状态同时反映在 `pxe_basic_sysinfo_t.theme_pad[0]` 的 `PXE_THEME_PAD_*` 位。
  - 系统设置类调用需要 `.pxi` 的 `SYS_SETTINGS` 标志或 Ring 0 权限；调用成功返回 0。

### 3.2 窗口合成与图形界面（`<pxe/gui.h>`, `<pxe/gfx.h>`）

- **窗口生命周期**：
  - `int pxe_win_create(const pxe_win_desc_t* desc, pxe_win_surface_t* out_surface)`
  - `int pxe_win_destroy(int win_id)`
  - `int pxe_win_set_title(int win_id, const char* title)`
  - `int pxe_win_set_menu(int win_id, const pxe_menu_bar_t* menu_bar)`
  - `int pxe_win_get_surface(int win_id, pxe_win_surface_t* out_surface)`（收到 `PXE_EV_RESIZE` 后**务必调用**以刷新 `width`/`height`/`stride`）
  - `int pxe_win_present(int win_id)` / `int pxe_win_present_rect(int win_id, int x, int y, int w, int h)`
  - `int pxe_win_poll_event(int win_id, pxe_event_t* out_ev)` / `int pxe_win_wait_event(int win_id, pxe_event_t* out_ev)`
  - **键盘与中文输入法事件**：普通按键返回 `PXE_EV_KEY_DOWN` 并在 `ev.key` 中携带 ASCII 或 `PXE_KEY_*` 控制键；当内置拼音输入法上屏中文/标点时，窗口收到 `ev.type == PXE_EV_KEY_DOWN`、`ev.key == PXE_KEY_UTF8`（`0x1020`），上屏的 UTF-8 多字节文本位于 `ev.text[256]`（`pxe_event_t.text` 为 256 字节；`ev.modifiers` 为 `PXE_MOD_CTRL/SHIFT/ALT`）。
  - **鼠标滚轮事件**：`PXE_EV_MOUSE_WHEEL`（`10`）仅在鼠标位于窗口客户区时发送；`ev.x`/`ev.y` 为客户区坐标，`ev.arg0` 为有符号滚轮增量，正值向上、负值向下。复用既有字段以保持 `pxe_event_t` ABI 大小不变。
  - `int pxe_clipboard_get(char* buf, size_t max_len)` / `int pxe_clipboard_set(const char* text)`、`void pxe_notify_banner(const char* message)`、`void pxe_beep(void)`
- **基础与控件绘图（同时兼容 `PXE_CANVAS_PAL8` 与 `PXE_CANVAS_RGB32`）**：
  - 像素与几何：`pxe_palette_to_rgb32`、`pxe_put_pixel`、`pxe_put_rgb32`、`pxe_fill_rect`、`pxe_draw_rect`、`pxe_draw_hline`、`pxe_draw_vline`
  - 字体与经典 UI 控件：`pxe_draw_char`、`pxe_draw_text`、`pxe_draw_text_small`、`pxe_text_width`、`pxe_text_width_small`、`pxe_draw_bevel_box`、`pxe_draw_button`、`pxe_draw_scrollbar`、`pxe_point_in_rect`

- **窗口状态、全屏与多缓冲（v26A451b+）**：
  - `int pxe_win_set_state(int win_id, int state)` / `int pxe_win_get_state(int win_id)`：状态 `PXE_WIN_STATE_NORMAL` (0) / `PXE_WIN_STATE_MAXIMIZED` (1) / `PXE_WIN_STATE_FULLSCREEN` (2)，`PXE_WIN_STATE_QUERY` (0xFF) 用于查询。状态变化会先产生 `PXE_EV_STATE_CHANGE` (11)（`ev.arg0` = 新状态，`ev.w/h` = 新客户区尺寸），随后 `PXE_EV_RESIZE` + `PXE_EV_REDRAW`。
  - 窗口创建 flags（`pxe_win_desc_t.flags` / `*.pxi`）：`PXE_WIN_RESIZABLE`、`PXE_WIN_NO_CLOSE`、`PXE_WIN_CENTERED`、`PXE_WIN_TRIPLE_BUF`（三缓冲 SHM）、`PXE_WIN_NO_MAXIMIZE`、`PXE_WIN_ALLOW_FULLSCREEN`。
  - `int pxe_win_swap_buffer(int win_id, pxe_win_surface_t* out_surface)`：三缓冲时轮换到下一块 SHM 画布并返回新表面；普通绘制仍用 `pxe_win_present()` / `pxe_win_present_rect()`。
  - 画布格式还包括 **`PXE_CANVAS_RGB565`**（原生 16bpp RGB565）与 `PXE_CANVAS_PAL8`、`PXE_CANVAS_RGB32`；`desc.format = PXE_CANVAS_RGB32` 的窗口才会启用 ClearType TTF。
  - 程序退出前 `pxe_win_destroy(win_id)`；`pxe_win_get_surface()` 在收到 `PXE_EV_RESIZE` / `PXE_EV_STATE_CHANGE` 后重新获取表面。
- **ClearType TrueType（`<pxe/gfx.h>`，v26A420a）**：`int pxe_ttf_available(void)`、`void pxe_draw_text_ttf(const pxe_win_surface_t*, int x, int y, const char* text, uint32_t rgb32_fg, int size_px, uint32_t flags)`、`int pxe_text_width_ttf(const char* text, int size_px, uint32_t flags)`。`flags` 为 `PXE_FONT_FLAG_NONE / BOLD / MONO / CLEARTYPE / GLOW / GRAYSCALE / BGR`；不支持的显示器/无字体 SHM 时请回退到 `pxe_draw_text()`。
- **现代主题感知控件（`<pxe/gfx.h>`，v26A450a）**：`uint32_t pxe_ui_theme_active(void)`（返回 `PXE_THEME_TIER_*`，约 100ms 缓存）、`void pxe_ui_theme_invalidate(void)`、`int pxe_ui_is_modern(const pxe_win_surface_t*)`、`int pxe_ui_is_crystal(...)`、`pxe_ui_window_bg / pxe_ui_panel_bg / pxe_ui_border_col / pxe_ui_accent_col`、`pxe_draw_tab(...)`、`pxe_draw_choice_btn(...)`、`pxe_draw_button_ex(...)` / `pxe_draw_scrollbar_ex(...)`（`PXE_BTN_STATE_NORMAL / HOVER / PRESSED`）。经典的 `pxe_draw_button` / `pxe_draw_bevel_box` / `pxe_draw_scrollbar` 在现代主题 + RGB32 下会自动画出 Neko Basic/Crystal 外观。

### 3.3 内存、字符串、文件系统与音频

- **动态内存与字符串（`<pxe/mem.h>`, `<pxe/str.h>`）**：`pxe_sbrk`、`malloc`、`calloc`、`realloc`、`free`、`memcpy`、`memmove`、`memset`、`memcmp`、`strlen`/`strcpy`/`strncpy`/`strcat`/`strcmp`/`strncmp`/`strcasecmp`/`strchr`/`strrchr`/`snprintf`/`vsnprintf`。
- **UTF-8 / UTF-16 文本处理（`<pxe/str.h>`，`v26A280a` 新增）**：
  - `utf8_decode_next`、`utf8_encode_one`、`utf8_prev_char_bytes`、`utf8_next_char_bytes`、`utf8_clip_by_pixels`、`utf8_validate`
  - `utf16le_to_utf8`、`utf8_to_utf16le`、`ucs2be_to_utf8`（供 VFS 长文件名与外部文本转换使用）
- **虚拟文件系统（`<pxe/fs.h>`）**：使用 Windows 风格盘符路径（如 `"C:\\TEST.TXT"`）：
  - `pxe_open`、`pxe_read`、`pxe_seek`、`pxe_close`、`pxe_stat`、`pxe_read_file`、`pxe_write_file`、`pxe_copy_file`、`pxe_listdir`、`pxe_mkdir`、`pxe_unlink`、`pxe_rename`、`pxe_get_drives`、`pxe_eject_drive`。
- **音频控制与流式输入（`<pxe/audio.h>`）**：
  - `pxe_audio_play_file`、`pxe_audio_pause`、`pxe_audio_resume`、`pxe_audio_stop`、`pxe_audio_seek`、`pxe_audio_set_volume`、`pxe_audio_toggle_mute`、`pxe_audio_get_status`、`pxe_audio_feed_pcm`。
- **Ring 3 多线程与同步原语（`<pxe/thread.h>`）**：
  - 线程生命周期：`pxe_thread_create`、`pxe_thread_create_ex`、`pxe_thread_exit`、`pxe_thread_join`
  - 底层 Futex 与同步：`pxe_futex_wait`、`pxe_futex_wake`、`pxe_mutex_*`、`pxe_cond_*`、`pxe_sem_*`

### 3.4 Ring 0 专属硬件与系统接口（`<pxe/ring0.h>`，仅 `PXE_RING = 0`）

- 进程管理：`pxe_r0_enum_processes`、`pxe_r0_kill_process`、`pxe_r0_focus_process_window`、`pxe_r0_get_memory_summary`
- 硬件与驱动管理：`pxe_r0_enum_pci_devices`、`pxe_r0_enum_usb_devices`、`pxe_r0_enum_pdv_drivers`、`pxe_r0_load_pdv_file`、`pxe_r0_rescan_pdevice_dir`
- 存储与电源控制：`pxe_r0_enum_disks_and_parts`、`pxe_r0_format_partition`、`pxe_r0_raw_disk_rw`、`pxe_r0_vfs_remount_all`、`pxe_r0_sync_filesystems`、`pxe_r0_init_uninit_disk`、`pxe_r0_power_control`

---

### 3.5 主题文件（`<pxe/theme.h>`）与文件对话框（`<pxe/file_dialog.h>`）

- **主题描述符 `pxe_theme_desc_t`**（`<pxe/abi.h>`）：`tier`（`PXE_THEME_TIER_CLASSIC=0` / `PXE_THEME_TIER_NEKO_BASIC=1` / `PXE_THEME_TIER_NEKO_CRYSTAL=2`）、`font_aa`、`glass_opacity`（0..100）、`desktop_mode`（0 纯色 / 1 壁纸）、`glass_color`、`desktop_color`、`wallpaper_mode`（0 Fill .. 4 Center）、`sound_scheme`（0 WAV / 1 Beeper / 2 Silent）、`sound_volume`、`wallpaper_path[256]`、`startup_wav[256]`、`shutdown_wav[256]`、`theme_name[160]`。
- **内核主题会话（需要 `SYS_SETTINGS` 或 Ring 0）**：`int pxe_theme_ctl(uint32_t op, const pxe_theme_desc_t* desc, const char* theme_path)`，`op` 为 `PXE_THEME_PREVIEW_BEGIN (0)` / `PXE_THEME_PREVIEW_SET (1)` / `PXE_THEME_COMMIT (2)` / `PXE_THEME_REVERT (3)` / `PXE_THEME_APPLY (4)` / `PXE_THEME_GET_CURRENT (5)`；返回 `PXE_THEME_RC_OK (0)`、`PXE_THEME_RC_CRYSTAL_UNAVAILABLE (1)`、`PXE_THEME_RC_READONLY_FALLBACK (2)` 或负错误码（`PXE_THEME_RC_ERR_*`）。`pxe_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path, uint32_t out_path_cap)` 读取当前生效主题。
- **用户态 .pth 库（classic / posix R3 均可链接）**：`.pth` 是 UTF-8 INI 文件（≤16 KiB，单行 ≤320 字节，最多 64 个扫描条目）。`pxe_theme_parse_file / pxe_theme_parse_buf / pxe_theme_serialize / pxe_theme_desc_validate / pxe_theme_desc_default / pxe_theme_builtin_desc / pxe_theme_builtin_name / pxe_theme_scan / pxe_theme_save_file / pxe_theme_delete_file / pxe_theme_dir / pxe_theme_path_for_name / pxe_theme_path_expand / pxe_theme_name_validate` 等；错误详情用 `pxe_theme_error_t`，扫描条目为 `pxe_theme_entry_t`（`kind` 为 `PXE_THEME_ITEM_BUILTIN / USER / BROKEN`）。
- **文件对话框**：`int pxe_file_dialog_run(const pxe_file_dialog_opts_t* opts, char* out_path, size_t out_cap)`（`opts.mode` = `PXE_FDLG_OPEN (0)` / `PXE_FDLG_SAVE (1)`，可选 `title / initial_path / default_name / filter_label / filter_exts`（`;` 分隔、不带点，如 `"bmp;png;jpg"`）与 `zh`）。返回 1 = 已选择（`out_path` 写入完整路径）、0 = 取消、<0 = 错误。该调用会打开独立的模态 Windows 风格文件管理窗口，期间应用窗口事件循环阻塞直到对话框关闭。

### 3.6 v26A415b → v26A454b 变更速查（升级旧应用必读）

| 版本 | 新增 / 变化 | 头文件 |
| :--- | :--- | :--- |
| v26A420a | ClearType TTF：`pxe_ttf_available`、`pxe_draw_text_ttf`、`pxe_text_width_ttf`、`PXE_FONT_FLAG_*`；Ring 0 的 `get_ttf_shm / draw_text_ttf / measure_text_ttf` 钩子 | `gfx.h`、`ring0.h` |
| v26A450a | Neko 主题体系与三档 tier；`ui_theme_pref/active`、`desktop_color`、`theme_pad[0]`（`PXE_THEME_PAD_*`）；`pxe_desktop_set_color`、`pxe_set_drag_full_window`（`PXE_CFG_SET_DESKTOP_COLOR=20`、`PXE_CFG_SET_DRAG_FULL_WIN=21`，`SYS_THEME_CTL=103`）；`pxe/theme.h` 整套 .pth 库；现代控件 API（`pxe_ui_*`、`pxe_draw_*_ex`、`pxe_draw_tab`、`pxe_draw_choice_btn`）；`pxe_desktop_set_pattern()` 变成返回 0 的兼容桩 | `abi.h`、`sys.h`、`theme.h`、`gfx.h` |
| v26A451a/b | 文件对话框 `pxe_file_dialog_run()`（`file_dialog.h`）；窗口状态/全屏 `pxe_win_set_state/get_state`、`PXE_EV_STATE_CHANGE`、`PXE_WIN_NO_MAXIMIZE`、`PXE_WIN_ALLOW_FULLSCREEN`、`pxe_win_swap_buffer`；`PXE_CANVAS_RGB565` | `file_dialog.h`、`gui.h`、`abi.h` |
| v26A452d | `pxe_set_resize_full_window(1/0)`（`PXE_CFG_SET_RESIZE_FULL_WIN=22`）与 `PXE_THEME_PAD_RESIZE_FULL_WIN`；窗口缩放实时预览 | `sys.h`、`abi.h` |
| v26A452e | 主题描述符 `glass_opacity` 仍为**不透明度**（alpha：0 透明 → 100 不透明）；控制面板个性化页的“透明度”改为反向显示（`透明度 = 100 − glass_opacity`，100% = 完全透明）。API/ABI 无变化。网络方面 RTL8168H PCI 支持修复；Neko Crystal 窗口 8px 圆角修复 | `cpanel_theme.c`、驱动 |
| v26A452f | API/ABI 无变化。**BIOS/CMOS RTC 按本地时间解释**：默认 UTC+8 时 `pxe_get_rtc_time()` 直接显示 BIOS 时间（不再把 RTC 当 UTC 再加 8 小时）；`pxe_time_set_timezone` / `pxe_time_set_tz_offset_min` / `pxe_time_set_unix_ms` 成功及 SNTP 校正后内核把本地时间写回 RTC。`pxe_get_unix_time_ms()` 仍为 UTC。另：RTL8168M (XID `0x6c0`) 网卡支持；xHCI 中断端点错误恢复修复；GPU 合成器窗口阴影按 z 序逐窗口绘制 | 内核、`rtl8168.pdv`、`wm/compositor_gpu.c` |
| v26A453a | API/ABI 无变化。AR9280 PDV 完成 MAC/BB/RF 初始化、信道切换与 DMA RX 环，可收到真实信标并完成被动扫描（TX/关联/数据面仍待实现）；NV43 移除非法 NV30/NV20 方法（`NORMALIZE_ENABLE`、`0x1da4`），修复 6600LE 3D DWM 自检和由此引发的 2D 连锁故障，点击后首次窗口呈现强制整帧合成刷新；NMI 自检改为每 CPU pending、无 level 位的 self-NMI 并带 INT2 兜底；NVIDIA 驱动日志前缀改为通用 `NVIDIA PCIe GPU` | `ar9280.pdv`、`nvg7x.pdv`、`wm/wm.c`、`tests` |
| v26A453b | API/ABI 无变化。NV43 修复 NV40_3D `DMA_*`（`0x0180..0x019C`）需经 RAMHT 句柄查找且 DMA 类为 `0x003D` 的实机故障、修复 `fp_blur_separable`/`fp_crystal_glass` 缺失目的寄存器与 `0x02BC` 空洞方法、3D 故障时重置/重绑 PFIFO+PGRAPH 2D 引擎并加 SMP 自旋锁；AR9280 修复 `AR_RXS8_KEY_MISS` 误丢弃全部未加密信标帧，新增 EEPROM（MAC/天线开关/链掩码）读取、`AR_PHY_CCA` 噪声底加载与 NF 校准及调谐后驻留计时 | `nvg7x.pdv`、`ar9280.pdv`、`net/wifi/mlme.c` |
| v26A453c | API/ABI 无变化。控制面板 Wi-Fi 页适配内核异步扫描，轮询 `WIFI_SCAN_GET` 实时列出已发现热点并在切入页面时同步内核扫描缓存，`wifi_scan_*`/`wifi_get_status` 补齐 `g_net_lock` 并发保护；NV43 修复实机 `PGRAPH INVALID_STATE / DMA_WIDTH_B`（绑定全部 `DMA_COLOR1..3`/`VTXBUF1`/`FENCE`/`QUERY`、为 `COLOR1..3` 编程有效 64B pitch、初始化 `ANTI_ALIASING_CONTROL` 与 `TRANSFORM_TIMEOUT` 等静态状态、清除 `TEX_FORMAT`/`TEX_SWIZZLE` 的 NV30 专属位、修正 `COL1` 顶点输出 `o[2]`/`VP_RESULT_EN` bit1 并拆分诊断日志避免截断） | `cpanel.pxe`、`net/wifi`、`nvg7x.pdv` |
| v26A453d | API/ABI 无变化。修复 v26A453c 引入的 Wi-Fi 状态查询自死锁：`net_get_info()` 已持 `g_net_lock`，AR9280 注册 `wlan#` 后桌面首帧读取网络状态会再次调用自动加锁的 `wifi_get_status()`，在显示桌面前冻结；新增 `wifi_get_status_locked()` 供持锁快照使用。AR9280 校正 EEPROM 状态寄存器协议错误位，并在 RTC 上电复位后先编程 PLL。未修复 6600LE 3D 加速 | `net/net_core.c`、`net/wifi/ieee80211_core.c`、`include/wifi.h`、`ar9280.pdv` |
| v26A453e | API/ABI 结构体无布局变化。`NEKO_NET_CTRL_WIFI_STATUS` 的 `result` 改为状态位掩码（`PXE_WIFI_STATE_L2_CONNECTED` / `IPV4_READY` / `ONLINE` / `CONNECTING`，新增于 `pxe/sys.h`），`mode` 承载最近错误码，并返回 `ip/netmask/gateway/dns1/dns2`；控制面板 Wi-Fi 页仅在 `ONLINE`（ICMP ping 成功）后显示已连接。AR9280 补齐 TX 队列/描述符、2.4/5 GHz 速率与 MAC 定时寄存器、GTK 组播解密并修正 5 GHz 关联速率；修复 TrueType 字体下密码输入光标错位 | `net/wifi`、`ar9280.pdv`、`cpanel.pxe` |
| v26A453f | API/ABI 无变化。修复 WPA1 vendor IE 先于 RSN IE 时 BSS 被误判不支持的问题；MLME 扫描期间保留 BSS 缓存、连接优先使用缓存中兼容且信号最强的目标，5 GHz 扫描驻留提高到 260 ms；控制面板进入 Wi-Fi 页自动扫描，目标不兼容时限制重试并输出 BSS 诊断字段；WPA2-PSK + 强制 PMF 目标通告 MFP-capable 尝试连接（BIP/SA Query 未实现）。未新增 `WIFI_STATUS` 字段 | `net/wifi/mlme.c`、`net/wifi/rsn.c`、`apps/cpanel/cpanel_wifi.c` |
| v26A453g | API/ABI 无变化。修复 `rsn_prf()` 消息缓冲区越界导致的 KEK/TK 推导错误（实机 ASUS-6600 的 M3 `key data unwrap failed` 根因）；修正 RFC 3394 unwrap 的 64 位计数器截断与 RSN IE 解析边界检查；新增 `scripts/test_rsn.c` 宿主回归测试并接入 CI。未新增 `WIFI_STATUS` 字段 | `net/wifi/rsn.c`、`scripts/test_rsn.c` |
| v26A453h | API/ABI 无变化。继续修复 NV43（6600LE）3D：`DMA_FENCE` 槽位不再绑定共享普通 VRAM DMA 对象，改为 null handle（该槽要求 4KiB 对齐的专用 fence notifier）；NV4x DMA 对象 dword 3 补成与 dword 2 相同的 frame\|flags；更新 `scripts/test_nv43.c` 与 `DMA_FENCE` 诊断日志。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`nv43_2d.inc`、`scripts/test_nv43.c` |
| v26A453I | API/ABI 无变化。AR9280 按 EEPROM 校准值编程每速率 TX 功率（修复 24–54 Mbps 数据帧无 ACK / DHCP 与静态 IPv4 不可用），重试序列末级回退 1 Mbps CCK / 6 Mbps OFDM；软件 CCMP 将成对密钥与组密钥的 RX PN 重放计数分开并按 AP BSSID 过滤组播；数据帧改用最高基础速率起步。未新增 `WIFI_STATUS` 字段 | `ar9280.pdv`、`net/wifi/rsn.c`、`net/wifi/ieee80211_core.c`、`net/wifi/wifi_internal.h` |
| v26A453J | API/ABI 无变化。NV43（6600LE）3D：在 RAMHT 中注册 NV01_NULL_CLASS 的 handle 0 对象并绑定到 `DMA_FENCE`，消除 PFIFO CACHE_ERROR(NO_HASH)；不再绑定未使用的 `DMA_QUERY` 槽；新增 PFIFO cache 方法/HASH 诊断日志；`scripts/test_nv43.c` 覆盖 RAMHT 线性探测与 null 对象。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`scripts/test_nv43.c` |
| v26A453k | API/ABI 无变化。NV43（6600LE）3D：修正 `TRANSFORM_TIMEOUT`（`0x1EF8`）参数为 `0x0020FFFF`（高 16 位 VP 寄存器数 = 32、低 16 位超时计数 = `0xFFFF`），修复此前 `0x0000FFFF` 触发的 `PGRAPH DATA_ERROR / INVALID_VALUE`；`scripts/test_nv43.c` 断言 `0x1EF8` 寄存器计数合法。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`scripts/test_nv43.c` |
| v26A454a1 | API/ABI 无变化。NV43（6600LE）3D：恢复 `TEX_FORMAT`（`0x1A04`）必备的 bit15（`0x8000`），修复 v26A453c 清除 NV30 日志尺寸位时误删该位导致的 `PGRAPH DATA_ERROR / INVALID_VALUE`（`data=00016529`）；现在发送 `0x0001E529`。`scripts/test_nv43.c` 断言 bit15 存在、bits `[31:20]` 为 0 且自检纹理格式精确匹配。CI 版本号解析支持 `a1` 这类多字符后缀。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`scripts/test_nv43.c`、`.github/workflows/build.yml` |
| v26A454a2 | API/ABI 无变化。NV43（6600LE）3D：补齐 `TEX_FILTER`（`0x1A14`）必备的 bit13（`0x2000`），修复缺少该位时 `MIN_LINEAR | MAG_LINEAR`（`0x02020000`）触发的 `PGRAPH DATA_ERROR / INVALID_VALUE`；现在发送 `0x02022000`（NEAREST 为 `0x01012000`）。`scripts/test_nv43.c` 断言 bit13 存在并校验自检线性过滤值。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`scripts/test_nv43.c` |
| v26A454a3 | API/ABI 无变化。NV43（6600LE）3D：修复 v26A454a2 进桌面前卡死与 3D 管线静默失效——`nv43_init_engines()` 复位前静默 PFIFO/PGRAPH 并装入 NV43（`0x43`）PGRAPH 3D 上下文默认寄存器；FP30 微码补齐 `COND_TR`（`0x1C9C0000`）并修正 `NONE_SRC`；修正 `RENDER_ENABLE`（`0x01000000`）、`ENGINE`（`0x00000001`）、`DEPTH_CONTROL`（`0x00000110`）、属性路由（`0x1FC4..0x1FD4`）、ZCULL（`0x1EA4..0x1EAC`）、`CONST_READ_LIMITS`（`0x1D64`）、`FP_REG_CONTROL`（`0x1450 = 0xF`）、16 纹理单元禁用、`VIEWPORT_SCALE_W = 0`、RT 切换纹理缓存失效及模式切换 `blur_ready` 恢复；`scripts/test_nv43.c` 全覆盖断言。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_2d.inc`、`nv43_3d.inc`、`nv43_shaders.h`、`scripts/test_nv43.c` |
| v26A454a4 | API/ABI 无变化。NV43（6600LE）3D：修复 v26A454a3 实机零报错但 Stage 1 回读全零（`00000000`）根因——取消小端 x86-64 上错误的 FP30 16 位半字交换（`NV40_FP_WORD`，仅大端主机交换，对齐 Mesa `nv30_fragprog.c`/`nv30_transfer.c`）；将 `ENGINE`（`0x1E94`）设为窗口空间直通 VP 模式 `0x00000103` 并设 `VIEWPORT_SCALE_W = 1.0f`；`atlas_off` 与 4 段 FP30 偏移按 256B 对齐（`0x000`/`0x100`/`0x200`/`0x300`）；将 `FP_REG_CONTROL`（`0x00000004`）、`ATTRIB_TEX_COORD_EX`（`0x0000006F`）、`CONST_READ_LIMITS`（`0x01D300D4`）、`MIPMAP_ROUNDING`（`0x00100000`）、`DEPTH_CONTROL`（`0x00000010`）、`DMA_UNK190/1AC/1B0`（null）及绘制前顶点缓存失效（`0x1710`/`0x1714`/`0x1718`×3）对齐 Mesa NV40 实机管线；`scripts/test_nv43.c` 同步校验。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`nv43_shaders.h`、`scripts/test_nv43.c` |
| v26A454a5 | API/ABI 无变化。NV43（6600LE）3D：修复 v26A454a4 实机零报错但 Stage 1 回读未渲染杂色（`ece733ff`）根因——在 `nv43_init_engines()` 中为 NV43（`0x43`）生成并执行硬件 PGRAPH `ctxprog` 同步 `USER_LOAD`（初始化非 MMIO 3D 管线 RAM `0x800001` 与 3 组顶点着色器 SRAM `0x800041`，映射 PRAMIN GRCTX `0x00720000`/实例 `0x2000`），修正 `DEBUG_3`（`0xE0DE8055`）、`0x400710`/`0x400714` 与 `0x0032E0`；`NV43_3D_INST` 修正为 `{0x00004097,0,0,0,0}`；移除未定义方法 `0x1FEC`/`0x1D84`；`nv43_3d_bind_fp()` 补齐 `TEX_CACHE_CTL` 刷新；全部 4 段 FP30 追加末尾 `END` 指令；BAR1 写入补齐回读排空与 `mfence`；自检 RT 预置哨兵 `0x5A5AA5A5` 并输出 `ctxprog` 诊断；`scripts/test_nv43.c` 模拟 `ctxprog`/`USER_LOAD` 全覆盖断言。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nvg7x.c`、`nv43_2d.inc`、`nv43_3d.inc`、`nv43_shaders.h`、`scripts/test_nv43.c` |
| v26A454a6 | API/ABI 无变化。NV43（6600LE）3D 拖影与撕裂修复：禁止 Tier 2 GPU 合成激活时 `kernel/ui_compat.c` 将陈旧 CPU `backbuffer` 覆写至 LFB（VRAM `0x0` = NV43 Front FB）；修正 `nvidia_wait_vblank()` 等待 VBlank 起始而非结束；`NV_CRTC_CONFIG_REG` 置位 `MMIO_START` 并清除 `HSYNC_START`，`frame_present()` 先写 `NV_CRTC_START_REG` 再等 `PCRTC_INTR_0` 硬件 VBlank 锁存后交换前后缓冲；硬件光标激活时抑制 GPU 双重软件光标残影与鼠标移动冗余整屏重绘；销毁 `back_rt` 切回 Basic 时恢复扫描基址 `0x0`；`surf_upload_rect` 补齐 BAR1 回读排空、模糊边距 `+2` 并去除背景三倍重绘；`scripts/test_nv43.c` 补齐 VBlank 锁存与扫描恢复断言。未新增 `WIFI_STATUS` 字段 | `kernel/ui_compat.c`、`wm/compositor_gpu.c`、`drivers/pdv/nvg7x/nvg7x.c`、`nv43_3d.inc`、`scripts/test_nv43.c` |
| v26A454a7 | API/ABI 无变化。修复 v26A454a6 中 `kernel/ui_compat.c` 的 `ui_update_hardware_cursor()` 误加 `wm_gpu_compositor_is_active()` 早退导致 6600LE 点击开启 3D 加速后硬件光标冻结、鼠标无法移动的回归。未新增 `WIFI_STATUS` 字段 | `kernel/ui_compat.c` |
| v26A454b | API/ABI 无变化。修复 NV43 3D 加速卡顿（`scheduler_compositor_entry` 消除 VBlank 后整帧二次休眠、`nv43_3d.inc` 持久 BAR1 WC 顶点/表面映射与 64 位上传及 `PCRTC_INTR_0`+VGA `0x3DA` 双信号 VBlank 锁存、`compositor_gpu.c` 顶栏/标题栏签名缓存与 2px 边框精简），并修复 `vplayer.pxe` 多核 OpenH264 异步回写栈局部 `dst[3]` 覆盖 `SemWait` `%r15` 触发 `#PF` 崩溃及信号量/线程 join 同步竞态。未新增 `WIFI_STATUS` 字段 | `drivers/pdv/nvg7x/nv43_3d.inc`、`wm/compositor_gpu.c`、`kernel/process/scheduler.c`、`apps/vplayer/vplayer_h264.cpp`、`welsDecoderExt.cpp`、`wels_decoder_thread.h/.cpp` |

> 注：v26A410a 起，`NEKO_SYSCALL_*` 编号只允许在尾部追加（102 `FONT_GET_SHM`、103 `THEME_CTL` 等）。**不要直接写 syscall 编号**，请统一调用 libpxe 的 `pxe_*` 包装。
> 自 v26A410a（Neko Browse v3 / POSIX runtime）之后，旧的 `*.pxe` 二进制不再保证能在当前内核启动；**请用当前 `sdk/` 重新编译**（详见本文开头的兼容性说明）。

> **主题透明度语义（v26A452e）**：`pxe_theme_desc_t.glass_opacity` 是 **不透明度**（alpha，
> 0 = 完全透明、100 = 完全不透明）。控制面板「个性化 → 视觉效果」页显示的「透明度」是
> `100 − glass_opacity`：滑块拉到 100% 时玻璃完全透明，拉到 0% 时完全不透明。
> 自己实现主题编辑器时请保持该字段的含义不变（`.pth` 文件里的 `glass_opacity` 仍按 alpha 存）。

## 四、 开发示例：创建并集成一个 GUI 应用

### 4.1 最小 GUI 应用（带动态显示信息与调整大小支持）

```c
#include <pxe/sys.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/str.h>

static void render(const pxe_win_surface_t* surf, const pxe_display_caps_t* caps) {
    char line[96];
    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, PXE_COL_LIGHT_GRAY);
    pxe_draw_bevel_box(surf, 8, 8, surf->width - 16, surf->height - 16, 1, PXE_COL_WHITE);

    snprintf(line, sizeof(line), "Driver: %s", caps->driver_name[0] ? caps->driver_name : "Fallback");
    pxe_draw_text(surf, 16, 18, line, PXE_COL_BLACK);

    snprintf(line, sizeof(line), "Cur: %ux%ux%u  Max: %ux%u  Modes: %u",
             caps->current_w, caps->current_h, caps->current_bpp,
             caps->max_w, caps->max_h, caps->mode_count);
    pxe_draw_text(surf, 16, 38, line, PXE_COL_BLUE);

    snprintf(line, sizeof(line), "VRAM: %u KB  Status: %s",
             (unsigned int)(caps->vram_bytes / 1024U),
             (caps->flags & PXE_DISP_FLAG_DRIVER_ACTIVE) ? "Active Driver" : "Fallback (8/16b <=1024x768)");
    pxe_draw_text(surf, 16, 58, line, PXE_COL_BLACK);
}

int main(void) {
    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    strcpy(desc.title, "Display Caps Demo");
    desc.w = 380;
    desc.h = 160;
    desc.min_w = 280;
    desc.min_h = 120;
    desc.flags = PXE_WIN_RESIZABLE;
    desc.format = PXE_CANVAS_PAL8; /* 可选 PXE_CANVAS_PAL8 或 PXE_CANVAS_RGB32 */

    pxe_win_surface_t surf;
    int win = pxe_win_create(&desc, &surf);
    if (win < 0) return 1;

    pxe_display_caps_t caps;
    memset(&caps, 0, sizeof(caps));
    caps.struct_size = sizeof(caps);
    pxe_display_get_caps(&caps);

    render(&surf, &caps);
    pxe_win_present(win);

    pxe_event_t ev;
    while (pxe_win_wait_event(win, &ev) >= 0) {
        if (ev.type == PXE_EV_CLOSE) break;
        if (ev.type == PXE_EV_RESIZE || ev.type == PXE_EV_STATE_CHANGE) {
            pxe_win_get_surface(win, &surf);
            pxe_display_get_caps(&caps);
            render(&surf, &caps);
            pxe_win_present(win);
        } else if (ev.type == PXE_EV_REDRAW) {
            render(&surf, &caps);
            pxe_win_present(win);
        }
    }
    pxe_win_destroy(win);
    return 0;
}
```

### 4.2 构建 `Makefile`

```makefile
APP_NAME := myapp
APP_SRCS := myapp.c
APP_PXI  := myapp.pxi
PXE_RING := 3
SDK_DIR  := ../../sdk
include $(SDK_DIR)/pxe_app.mk
```

- 独立开发目录运行 `make`（首次构建可先确保 `sdk_libs` 已编译）即生成 `build/myapp.pxe`。
- 如需编译为系统内置应用并进入 ISO 镜像的 `APPS\` 目录：
  1. 将源码与 `Makefile`、`.pxi` 放在 `pixel-neko-os/apps/myapp/`；
  2. 在 [Makefile](../Makefile) 的 `APPS_PXE_NAMES` 中追加 `myapp`；
  3. 在 [scripts/make_iso.sh](../scripts/make_iso.sh) 的 `REQUIRED_APPS` 中追加 `myapp`；
  4. 参考完整内置示例：[apps/cpanel/cpanel.c](../apps/cpanel/cpanel.c)（Ring 3 + `SYS_SETTINGS` 动态分辨率与语言切换）、[apps/notepad/notepad.c](../apps/notepad/notepad.c)（UTF-8 中文编辑与 `PXE_KEY_UTF8` 接入）、[apps/sysinfo/sysinfo.c](../apps/sysinfo/sysinfo.c)（Ring 0 系统诊断）、[apps/taskmgr/taskmgr.c](../apps/taskmgr/taskmgr.c)（Ring 0 任务管理器）、[sdk/examples/hello_gui/hello.c](../sdk/examples/hello_gui/hello.c)、[sdk/examples/mini_taskmon/mini_taskmon.c](../sdk/examples/mini_taskmon/mini_taskmon.c)。

---

## 五、 简体中文、UTF-8 与拼音输入法开发指南（`v26A280a`）

### 5.1 字体渲染与像素宽度度量

- **内置字体与字库**：系统启动时加载 `system/FONT_CJK.FNT`，`pxe_draw_text()` 使用 **8×16 ASCII + 12×12 中日韩点阵字模**（中文单字宽 `12px`，英文半角宽 `8px`，行高建议 `16px`~`18px`）；`pxe_draw_text_small()` 在纯 ASCII 行使用 **5×7** 字模（宽 `6px`），若同一行混排中文等非 ASCII 字符，SDK 与内核字体引擎会自动对 ASCII 字符做 `+3px` 基线居中对齐，中文仍占 `12px` 宽。
- **严禁用 `strlen(s) * 8` 估算中文宽度**：由于 1 个 UTF-8 汉字占 3 字节但仅占 `12px`（而非 `24px`），必须改用像素度量与按码点截断工具：
  - `int pxe_text_width(const char* text)` / `int pxe_text_width_small(const char* text)`
  - `void utf8_clip_by_pixels(const char* src, int max_pixels, int is_small_font, char* dst, size_t dst_cap)`（保证在完整 UTF-8 字符边界处截断，绝不切碎多字节序列导致乱码）。

### 5.2 接入拼音输入法（`PXE_KEY_UTF8`）与光标编辑

系统窗口管理器（`wm/ime.c`）内置与 Windows 7 一致的 **`Ctrl + Shift`** 快捷键以及顶部状态栏 `[中]`/`[EN]` 切换按钮，词库 `system/IME.PNY` 由 [scripts/gen_ime_dict.py](../scripts/gen_ime_dict.py) 基于 Rime 朙月拼音/八股文词库预先构建，支持全拼、简拼、词组与整句联想。应用无需手动实现输入法，只需正确处理 `PXE_KEY_UTF8` 事件与 UTF-8 光标移动：

```c
if (ev.type == PXE_EV_KEY_DOWN) {
    if (ev.key == PXE_KEY_BACKSPACE && len > 0) {
        /* 关键：按完整 UTF-8 字符退格，不能 len-- */
        int step = utf8_prev_char_bytes(buf, len);
        len -= step;
        buf[len] = '\0';
    } else if (ev.key == PXE_KEY_UTF8 && ev.text[0]) {
        /* 输入法上屏的中文或中文标点（UTF-8） */
        int n = (int)strlen(ev.text);
        if (len + n < (int)sizeof(buf)) {
            memcpy(buf + len, ev.text, (size_t)n);
            len += n;
            buf[len] = '\0';
        }
    } else if (ev.key >= 32 && ev.key <= 126) {
        if (len + 1 < (int)sizeof(buf)) {
            buf[len++] = (char)ev.key;
            buf[len] = '\0';
        }
    }
}
```

### 5.3 双语界面适配（简体中文 / English）与 ABI 缓冲区限制

1. **启动与运行时同步**：在 `main()` 初始化时调用 `int zh = pxe_is_zh();`（系统默认即为简体中文 `1`）。用户在控制面板切换语言后，内核会向所有窗口投递 `PXE_EV_REDRAW`；在事件循环收到 `PXE_EV_REDRAW` 时重新比对 `pxe_is_zh()`，若发生变化则调用 `pxe_win_set_title()` 和 `pxe_win_set_menu()` 更新标题栏与菜单栏，并重绘界面。
2. **注意 ABI 结构体字节长度上限**（UTF-8 中 1 个汉字占 **3 字节**，编译与赋值前请留足 `\0` 结尾）：
   - `pxe_win_desc_t.title[48]`（约 15 个汉字以内）
   - `pxe_menu_t.title[16]`（顶部菜单名，最多 **5 个汉字**）
   - `pxe_menu_item_t.label[24]`（菜单项标签，最多 **7 个汉字**）
   - `*.pxi` 清单中的静态窗口标题同样受编译期打包检查约束，建议在程序 `main()` 内根据 `pxe_is_zh()` 动态设置窗口标题以支持双语热切换。
3. **第三方词库声明**：拼音词库转换与引擎构建规范见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

---

## 六、 `v26A475a` 游戏级 SDK 扩展与 `libsdl_pxe`

- **8 通道多路音频混音（`<pxe/audio.h>`）**：新增 `pxe_audio_ch_open()`、`pxe_audio_ch_write()`、`pxe_audio_ch_set_vol()`、`pxe_audio_ch_set_mute()`、`pxe_audio_ch_close()`，支持独立 BGM 与多路音效并行混音，进程退出由内核自动回收。
- **游戏级窗口事件与光标隐藏（`<pxe/abi.h>` / `<pxe/gui.h>`）**：新增 `PXE_EV_KEY_UP (12)`、`PXE_EV_FOCUS_GAINED (13)`、`PXE_EV_FOCUS_LOST (14)`、功能键 `PXE_KEY_F1..F12` 与小键盘 `PXE_KEY_KP0..KP9`、`pxe_win_set_cursor_visible(win, visible)`（同步控制 GPU 合成器、硬件光标与软件光标显隐）以及单调毫秒时钟 `pxe_get_ticks_ms()`。
- **SSE2 2D Blit 与仿射变换库（`<pxe/gfx.h>`）**：内置 `pxe_blit_copy`、`pxe_blit_fill_alpha`、`pxe_blit_alpha`、`pxe_blit_tint_alpha`、`pxe_blit_additive` 与 16.16 定点仿射变换 `pxe_blit_transform`，适用于高频 2D 精灵与动画合成。
- **按 Key 动态共享内存 IPC（`<pxe/sys.h>`）**：`pxe_shm_attach(uint64_t shm_key)` 对 `key >= 0x100` 按需分配 4 KiB 共享页供多进程实时协同（例如游戏与独立辅助工具）。
- **C++ 原生头文件兼容**：`<pxe/fs.h>`、`<pxe/gui.h>`、`<pxe/gfx.h>`、`<pxe/sys.h>`、`<pxe/file_dialog.h>` 已内置 `extern "C"` 保护，POSIX C++20 应用可直接 `#include`。
- **轻量 SDL3 适配层（`sdk/libsdl_pxe/`）**：在应用 `Makefile` 中设置 `PXE_RUNTIME := posix` 与 `PXE_USE_SDL := 1` 即可使用 `<SDL3/SDL.h>`（窗口、SSE2 渲染器/纹理、键盘/鼠标/焦点事件、`SDL_AudioStream`、定时器与路径接口），并可参考 `sdk/examples/sdl_demo/`。
