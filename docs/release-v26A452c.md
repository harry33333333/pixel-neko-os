## Pixel Neko OS v26A452c — Snow Neko（Neko Crystal 窗口遮挡修复 + 顶栏托盘图标对齐 Neko Basic）

**版本**：`26A452c`（Darwin 26A452c · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 一、文件管理窗口背后仍能看到被遮挡的窗口标题与按钮

**现象**（用户截图）：打开“文件管理”后，它后面的“系统信息”窗口尽管被文件管理遮住，
仍能看到“系统信息”标题文字和右上角的玻璃圆形按钮，浮在文件管理客户区上方。

**根因**：GPU 合成器把所有窗口的标题栏内容（标题文字、玻璃 bead 按钮等）都上传到
**同一张全屏 `ui_surf` ARGB 覆盖层**，而 `gpu_draw_frame()` 在画完所有窗口之后才把整张
`ui_surf` 上一次画到最顶层。于是不论窗口在 z 序的哪一层，它的标题文字/按钮都会画在
更上面窗口的客户区之上——本质上 *标题栏覆盖层没有参与窗口的 z 排序*。

**修复**（`wm/compositor_gpu.c`）：

- `gpu_win_surf_t` 新增 `title_surf`（ARGB，尺寸 = 窗口宽 × 标题栏高）以及 `title_w/title_h`。
- `gpu_build_overlays()` 不再把标题条上传到 `ui_surf`，而是为每个窗口
  `surf_create(frame_w, titlebar_h, ARGB8888)` 并在其中上传 `gpu_render_title_strip()`
  的结果（窗口尺寸/标题栏高度变化时重建该 surface）。
- `gpu_draw_frame()` 的逐窗口 z 序循环中，在该窗口的实时玻璃边框、客户区内容、开场
  veil 之后立即 `draw_quad_tex(ws->title_surf, ...)`：标题文字与按钮只会在自己的窗口
  之上出现；被更高 z 序窗口遮住的部分会被上层窗口覆盖。
- 窗口销毁/重建（`gpu_sync_windows()`、`gpu_destroy_fixed()`）同时销毁 `title_surf`；
  原先 `ui_surf` 上的 `prev_title[i]` 清理逻辑移除。下拉菜单等真正的顶层 UI
  （菜单栏、弹出面板、通知、光标）仍在 `ui_surf` 中最后绘制，因此仍然位于最上层。

---

### 二、顶栏音量和网络图标恢复为 Neko Basic 的图形（并区分有线 / 无线）

**现象**：Neko Crystal 的 GPU 顶栏覆盖层只画了一个绿色圆环代表网络、三根小柱代表音量，
与 Neko Basic 的“喇叭 + 声波”、“电脑 + 网线 + 地球 / 信号条”图标完全不是一回事，
用户无法从图标辨认音量状态与有线/无线网络状态。

**修复**：在 `wm/compositor_gpu.c` 中按 CPU `draw_net_indicator()` / `draw_volume_icon()`
的同一套像素与调色板（`palette32[0..15]`）重写 GPU 覆盖层图标：

- **音量图标**：喇叭（5 行三角 + 2 列矩形）始终显示；非静音且音量 >0 加内侧声波弧，
  >35 再加外侧声波弧；静音画红色叉（palette 4）。原先的“三柱图”删除。
- **有线网络（Ethernet）**：
  - link up：电脑显示器（8×7 边框 + 底座）+ 绿色网线 + 右侧小地球；
  - link down：地球 + 红色叉。
- **无线网络（Wi-Fi）**：
  - `link_up && wifi_enabled`：4 根 2px 宽信号条（高度 4/7/10/13），按 RSSI 点亮
    （≥−55 4 格、≥−65 3 格、≥−78 2 格、否则 1 格），点亮 palette 10 (绿)、未点亮 palette 8 (灰)；
  - 网卡关闭/未连接：地球 + 红色叉。
- 新增场景字段 `tray_net_type`、`tray_net_wifi_enabled`、`tray_net_wifi_rssi`，
  由 `wm_gpu_fill_menubar_scene()` 从 `net_get_info()` 的 `type / wifi_enabled / wifi_rssi` 填入。
  有线与无线使用**不同的图标语义**（电脑+网线+地球 vs 信号条），未连接时均为地球+红叉。
- IME `EN/中` 药丸、Logo、菜单文字、时钟等其余 GPU 顶栏项保持不变。

---

### 三、版本与验证

- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = c`（BUILD_NUMBER 保持 452）。
- `include/version.h`：`OS_BUILD = 26A452c`、`OS_FULL_STRING = Pixel Neko OS (Darwin 26A452c - Codename Snow Neko)`。
- `boot/limine.conf`、`boot/limine-installed.conf`、`apps/install/install.c` 同步 `26A452c`。

| 检查 | 结果 |
| --- | --- |
| `wm/compositor_gpu.c`、`wm/wm.c` 以内核 CFLAGS（`-Wall -Wextra`）编译检查 | **通过，无告警** |
| `scripts/test_svga3d.c`（2566 checks）与 `scripts/test_nv43.c`（含 scissor 断言） | 通过（v26A452b 基线） |
| 完整 ISO 构建 + QEMU e1000 / rtl8139 网络冒烟测试 | 由 GitHub Actions `Build and Release OS ISO` 云端构建并自动发布 Pre-release |
