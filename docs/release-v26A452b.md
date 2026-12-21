## Pixel Neko OS v26A452b — Snow Neko（Neko Crystal GPU 合成器修复：光标 / 顶栏 Logo / 音量面板 / 关机提示，NV43 3D 加速修复）

**版本**：`26A452b`（Darwin 26A452b · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 背景

v26A452a 修正 SVGA3D 的整数像素中心后，VMware 下的 3D 自检全部通过，**Tier 2 Neko Crystal
的 GPU 合成器第一次真正接管扫描输出**。随之暴露出来的问题都源于同一个事实：以前 3D
回退到 2D 时一直由 CPU Tier 1 兜底，这套 GPU 路径（尤其与其它子系统/旧软件光标、
CPU 覆盖帧和 Intel 风格 STDU 扫描输出之间的关系）从未在真机上跑通：

- 切到 Neko Crystal 后 **鼠标光标消失**；
- **顶部栏异常**：缺少左侧 Neko 彩虹 Logo（图 1）；
- 点一下（顶部栏音量区）后 **整个画面变回 Neko Basic 样式**（图 2 打开了音量面板）；
- 关机确认框点“关机”后，**黄色的“正在关机…”提示消失**；
- NVIDIA GeForce 6600LE 的 **3D 加速一直无法启用**（NV43 自检失败 → 回退 2D）。

---

### 一、Neko Crystal Tier 2 GPU 合成器修复

#### 1. 鼠标光标消失

- **根因**：Tier 2 激活后 `svga3d_frame_present()` 把 SVGA3D 的 STDU 屏幕目标绑定到自己的
  **Back RT** 上，显示器不再扫描 CPU `backbuffer`。而软件光标仍由
  `kernel/ui_compat.c :: ui_draw_cursor()` 画到 CPU backbuffer，再经 `copy_rect_to_lfb()`
  写到旧 LFB——两者都不在扫描输出上，所以光标不可见。
- **修复**：
  - `wm/compositor_gpu.c` 新建 12×17 `ARGB` 光标表面（沿用 `ui_cursor_shape.h` 的 X/· 形状），
    在 `gpu_draw_frame()` 的 `ui_surf` 覆盖层之后以 alpha blend 画成最后一个 GPU 四边形；
    `wm_gpu_compositor_present_cpu_frame()`（CPU 覆盖帧，如关机确认框）同样在 `frame_present`
    之前补画光标；`wm_gpu_compositor_render()` 把光标位置/可见性变化纳入 `need` 判定。
  - 新增 `wm_gpu_compositor_set_cursor(x, y, visible)`：`wm_update()` 每次收到新坐标都调用，
    位置变化且 Tier 2 激活时置 `g_gpu_client_dirty`，驱动下一帧 GPU 合成。
  - `kernel/ui_compat.c`：Tier 2 激活时不再往 CPU backbuffer 画旧软件光标
    （`sw_cursor = !hw_cursor && !wm_gpu_compositor_is_active()`），Basic/Classic 的旧路径不变。

#### 2. 顶部栏缺少 Neko 彩虹 Logo（图 1）

- CPU `draw_menubar()` 在 x=10..21 画 12×12 的调色板 1..6 条纹 Logo，GPU 的
  `gpu_build_overlays()` 菜单栏条带只画了菜单文字/托盘，漏了 Logo。
- 在 GPU 菜单栏覆盖层按同一公式 `palette[(y/2)%6+1]`、同位置 x=10、
  y=(menubar_h−12)/2 补回 12 行 Logo（蓝/绿/青/栗/紫/棕）。

#### 3. 点击后整体变回 Neko Basic：音量面板改走 GPU 路径（图 2）

- **根因**：`wm_gpu_cpu_overlay_required()` 把 `volume_popup_open || volume_drag_active`
  列为“必须 CPU Tier 1 渲染”的覆盖层。点顶部栏音量图标打开音量面板时，`wm_draw()`
  退回 CPU Tier 1 合成器，再把整帧 CPU 画面经 `present_cpu_frame()` 贴到 GPU 扫描输出，
  于是整屏看起来变成 Neko Basic 的静态玻璃（图 2 右上角的 80% 音量面板即 CPU 绘制）。
- **修复**：音量面板完全迁移到 GPU 管线：
  - `wm_gpu_scene_t` 新增 `vol_popup_open / vol_x,vol_y,vol_w,vol_h / vol_level /
    vol_muted / vol_drag / vol_mute_label`；`wm_gpu_build_scene()` 用
    `notification_volume_panel()` 填几何、`audio_get_volume()/audio_is_muted()` 填状态；
  - `gpu_draw_frame()` 用 `draw_crystal_glass()`（实时模糊）绘制 56×144 面板底板，
    `gpu_build_volume_overlay()` 把百分比/MUTE 文本、轨道、蓝色填充、滑块、静音按钮
    作为 ARGB 覆盖层上传到 `ui_surf`（`prev_vol_*` 负责旧区域清除）；
  - 从 `wm_gpu_cpu_overlay_required()` 移除音量面板条件。滑块拖动仍然每帧 `redraw=1`
    走 GPU 全帧更新；关闭面板后不再需要 CPU 帧兜底，Crystal 观感保持不变。

#### 4. 关机后黄色“正在关机…”提示消失

- **根因**：`kernel/sys_sound.c :: snd_draw_power_screen()` 把黑底黄字
  `正在关机… / Shutting down...` 画进 `backbuffer` 后仅 `copy_fullscreen_to_lfb()`；Tier 2
  下 STDU 扫描的是 GPU Back RT，LFB 上的字不可见。`kernel/ui_power.c` 的
  “It is now safe to turn off your computer.” 安全关机回退屏同理。
- **修复**：两处在 `copy_fullscreen_to_lfb()` 之后，若
  `wm_gpu_compositor_is_active()`，调用 `wm_gpu_compositor_present_cpu_frame(backbuffer,
  screen_w, screen_h, screen_pitch)` 把该 CPU 画面（含黄字）经 GPU Back RT 呈现并
  `frame_present`。GPU 光标也会叠加在这张关机屏上。

---

### 二、NVIDIA GeForce 6600LE（NV43）3D 加速无法启用

- **排查**：`nv43_3d_selftest()` 在真机上回读失败后调用 `nv43_3d_fault()` 进入
  “NV43 2D + HW Cursor active (3D DWM fault)” 的粘滞回退，Neko Crystal 因
  `DWM_BLUR` 能力为 0 而被拒绝。
- **根因**：NV40_3D 对象（class 0x4097）是我们**手工创建**的，没有加载 nouveau 的
  PGRAPH grctx 默认状态。NV40 3D 没有独立的 scissor enable 位，`SCISSOR_HORIZ /
  SCISSOR_VERT (0x08C0/0x08C4)` 始终裁剪光栅化（高位=W/H，低位=X/Y）；对象刚创建时
  二者为 0 → 零面积裁剪 → 所有图元被裁掉 → 自检回读全是 0 → 3D 被永久关闭。
  对照 nvfx（Mesa NV30/NV40 驱动）的 `nvfx_state_scissor_validate()`：即使关闭
  scissor 也要写 `4096 << 16`，可见该状态必须由软件显式编程。
- **修复**：
  - `nv43_3d_emit_rt()` 在为每个渲染目标（自检 RT、Back RT、半分辨率模糊 A/B）设置
    viewport 后，同时写 `SCISSOR_HORIZ = w<<16`、`SCISSOR_VERT = h<<16`（x=y=0）；
  - `nv43_3d_emit_static()` 在初始 disable 状态里写入 4096<<16 的满屏 scissor 作为安全值；
  - `scripts/test_nv43.c`：stub 记录 `SCISSOR_HORIZ/VERT` 并在自检成功后断言最近一次
    RT 为 32×32 满幅裁剪（防回归）。

---

### 三、版本与验证

- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = b`（BUILD_NUMBER 保持 452）。
- `include/version.h`：`OS_BUILD = 26A452b`、`OS_FULL_STRING = Pixel Neko OS (Darwin 26A452b - Codename Snow Neko)`。
- `boot/limine.conf`、`boot/limine-installed.conf`、`apps/install/install.c` 同步 `26A452b`。

| 检查 | 结果 |
| --- | --- |
| `scripts/test_svga3d.c`（含 v26A452a 的整数像素中心/WS8_B1 回归） | **通过，2566 checks** |
| `scripts/test_nv43.c`（新增 scissor 轴满幅断言；CI 上 ASan/UBSan） | 由 GitHub Actions 执行 |
| 修改的 `wm/compositor_gpu.c`、`wm/wm.c`、`kernel/ui_compat.c`、`kernel/sys_sound.c`、`kernel/ui_power.c` 以内核 CFLAGS 编译检查（`-Wall -Wextra`） | **通过，无告警** |
| 完整 ISO 构建 + QEMU e1000 / rtl8139 网络冒烟 + v26A452a 网络 PDV 回归 | 由 GitHub Actions `Build and Release OS ISO` 云端构建，并自动发布 Pre-release |

本地未进行完整内核/ISO 构建（按要求）。NVIDIA 6600LE 的 scissor 修正基于 NV40 方法表与
nvfx 驱动对照；建议在 6600LE 实机复测 `[NV43] 3D DWM self-test PASS` 日志。
