## Pixel Neko OS v26A452d — Snow Neko（Crystal 虚线边框修复、窗口缩放预览开关、PXE/PDV 开发文档更新）

**版本**：`26A452d`（Darwin 26A452d · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 一、Neko Crystal 下窗口拖动 / 缩放时的虚线边框不显示

**现象**：Neko Crystal 主题下，窗口拖动设为“仅显示边框”、或缩放窗口（旧行为始终是仅显示
边框）时，本应出现的虚线（XOR 橡皮筋边框）完全看不到；切换到 Neko Basic 时正常。

**根因**：虚线框一直走 CPU 旧路径——`kernel/ui_compat.c` 的 `ui_xor_drag_box()` 把棋盘
像素 XOR 进 **CPU backbuffer**，再由 `ui_sync_drag_box_to_lfb()` / `copy_rect_to_lfb()` 写旧
LFB。Tier 2 激活后 SVGA3D STDU / NV43 Back RT 扫描的是 **GPU 渲染目标**，CPU backbuffer
不在扫描输出上，所以虚线框（以及桌面图标拖动框）都看不见。这和 v26A452b 修复的光标 /
关机提示是同一类问题。

**修复**：

- `include/compositor_gpu.h` 的 `wm_gpu_scene_t` 新增 `dragbox_on / dragbox_x / dragbox_y /
  dragbox_w / dragbox_h`，由 `wm_gpu_build_scene()` 通过 `wm_get_drag_box()` 填入
  （覆盖窗口拖动、窗口缩放、桌面图标拖动的橡皮筋框）。
- `wm/wm.c :: wm_draw()`：Tier 2 激活时跟踪 `wm_get_drag_box()` 返回值，只要框出现 /
  消失 / 位置或尺寸变化（包括按下刚起步、没移动鼠标的情况）就置 `redraw = 1`，走一次
  完整 GPU 帧重建覆盖层。
- `wm/compositor_gpu.c` 新增 `gpu_build_dragbox_overlay()`：把四条边以
  **黑/白相间的 marching-ants 像素**（同样的 `(x+p)&1` 节拍，改成两种不透明色以便在
  明/暗壁纸上都可见）写进全屏 `ui_surf` ARGB 覆盖层的对应行/列（顶行、底行、左列、
  右列 1px 条带，4 次 `surf_upload_rect`）；`gpu_clear_prev_overlays()` 在下一帧先抹掉上一
  个框的四条边，再画新框。`ui_surf` 在窗口 / 菜单栏之后、光标之前绘制，因此虚线框始终
  在窗口之上、光标之下，和 CPU 路径的叠放顺序一致。
- Neko Basic / CPU 合成路径的 `ui_xor_drag_box()` 原逻辑保持不变。

---

### 二、窗口缩放新增“预览”开关（与窗口拖动的开关放在一起）

- `include/settings.h`：新增 `settings_set_resize_full_window(bool)` /
  `settings_get_resize_full_window(void)`；`kernel/ui_settings.c` 以 `PSE_FLAG_RESIZE_OUTLINE
  (0x40)` 持久化到 `SYSTEM.PSE`（默认 ON，即实时预览窗口内容）。
- `sdk/include/pxe/abi.h`：`PXE_THEME_PAD_RESIZE_FULL_WIN (0x02)`；新增系统配置命令
  **`PXE_CFG_SET_RESIZE_FULL_WIN = 22`**。`pxe_basic_sysinfo_t.theme_pad[0]` 同时返回
  拖动(0x01)与缩放(0x02)两个开关状态；`kernel/process/pxe.c` 的 sysinfo / sys_config 已接。
- `sdk/include/pxe/sys.h` + `sdk/libpxe/runtime_r3.c` / `runtime_r0.c`：新增
  **`int pxe_set_resize_full_window(int enabled)`**（libpxe 包装，R3 走 syscall，
  R0 走 `g_pxe_ring0_api->sys_config`）。
- `wm/wm.c :: wm_update()` 的 `resizing` 分支与拖动开关对称：
  - `settings_get_resize_full_window() == 1` 且窗口有效时：每次鼠标移动立即按同样的
    min_w/min_h、alloc 与屏幕边界约束算出客户区尺寸并应用，向应用推 `PXE_EV_RESIZE` +
    `PXE_EV_REDRAW`，`wm_bump_geom_generation()`、`redraw = 1`（实时预览）。
  - 开关为 OFF 时：保持原来的 `rs_active` 橡皮筋路径——现在该虚线框在 Crystal 下也能
    正常显示（见上一节）。
- **控制面板 → 常规页**：在“窗口拖动: 显示窗口内容 / 仅显示边框”一行正下方新增
  **“窗口缩放: 显示窗口内容 / 仅显示边框”** 一行（y=250/254，点击区域
  (126,250,98,20) 与 (228,250,98,20)，调用 `pxe_set_resize_full_window()` 并保存）。
  为了容纳新行，语言 / 时区 / NTP / 驱动信息 / 底部按钮整体下移 24px（相应点击区域
  同步调整）；控制面板默认窗口高度 480 → 504，常规页 `CPANEL_GENERAL_MIN_H` 450 → 474
  （窗口仍可缩小到 min_h=430，常规页有滚动逻辑）。

---

### 三、PXE 与 PDV 开发文档同步到当前 SDK / DDK

> 目前 Neko Browse v3 之前发布的旧 `*.pxe` 已无法在当前内核上打开。本项目**不为旧二进制
> 提供兼容**；文档现已按当前实现重写，开发者可以照文档用当前 `sdk/` 直接重建自己的应用。

#### 1. `docs/executable_develop.md`（PXE SDK 指南，从 v26A415b 更新到 v26A452d）

- 开头新增 **“先读：应用二进制兼容性（v26A452d）”**：明确旧二进制不再保证能启动、无兼容
  层；给出重建步骤（用同一仓库的整套 `sdk/` 替换、`make clean && make`、重新打包、
  不要写死结构体大小 / syscall 编号、ABI 结构体先 `memset`）。
- 新增 §1.3 **SDK 构建模式**：`PXE_RUNTIME = classic`（默认）/ `posix`（picolibc + libc++
  + libpxe POSIX 胶水，仅 R3）、`PXE_ALLOC = default / mimalloc`、`PXE_CXX_STD`、`PXE_RTTI`。
- 补全当前 `pxe_basic_sysinfo_t` 的追加字段（`desktop_color`、`ui_theme_pref`、
  `ui_theme_active`、`theme_pad` 的两个 `PXE_THEME_PAD_*` 位）、`pxe_sleep_us`、
  `pxe_get_time_ns` 等新系统 API。
- 修正显示能力文档：`pxe_display_mode_t` 现在有 `refresh_hz`；新增 `current_refresh_hz`、
  `pxe_display_set_mode_ex / apply_mode_ex`；删除实际不存在的 `fallback_reason` 字段。
- 新增桌面 / 外观 / 设置 API：`pxe_desktop_set_color`、`pxe_set_drag_full_window`、
  **`pxe_set_resize_full_window`**、`pxe_settings_save` 等，以及 `pxe_desktop_set_pattern`
  已变为兼容桩的说明。
- 窗口 API 增补：`pxe_win_set_state/get_state`、`PXE_EV_STATE_CHANGE`、
  `PXE_WIN_NO_MAXIMIZE / ALLOW_FULLSCREEN / TRIPLE_BUF`、`pxe_win_swap_buffer`、
  `PXE_CANVAS_RGB565`；把过时的 `ev.text[32]` 修正为实际的 `ev.text[256]`。
- 新增 ClearType TTF API（`pxe_ttf_available / pxe_draw_text_ttf / pxe_text_width_ttf` 与
  `PXE_FONT_FLAG_*`）与现代主题控件 API（`pxe_ui_*`、`pxe_draw_tab`、`pxe_draw_choice_btn`、
  `pxe_draw_button_ex` / `pxe_draw_scrollbar_ex`）。
- 新增 §3.5 **主题 .pth (`<pxe/theme.h>`) 与文件对话框 (`<pxe/file_dialog.h>`)**：`pxe_theme_desc_t`、
  `pxe_theme_ctl` 的 PREVIEW_BEGIN/SET/COMMIT/REVERT/APPLY/GET_CURRENT 与返回码、
  `pxe_theme_*` 用户态库、`pxe_file_dialog_run()` 的选项与返回值。
- 新增 §3.6 **v26A415b → v26A452d 变更速查表**（TTF / 主题 / 文件对话框 / 窗口状态 /
  resize-preview 等逐版本对应头文件），并说明 syscall 编号只在尾部追加（102 FONT_GET_SHM、
  103 THEME_CTL）。
- 修正 §4.1 示例（`desc.title` 不能用字符串字面量给数组赋值，改为 `strcpy`；
  `pxe_display_caps_t` 先 `memset` + 设 `struct_size`；处理 `PXE_EV_STATE_CHANGE`）。
- 补充 Ring 0 API 新项（`pxe_r0_get_cpu_stats` 等）与 v26A410a POSIX runtime 的说明。

#### 2. `docs/driver_develop.md`（PDV DDK 指南，从 v26A270a 更新到 v26A452d）

- 标题 / 基准版本更新为 `v26A452d`，说明新增 **GPU DWM 合成后端**与**网络 PDV**两类驱动。
- §1.2 `pdv_kernel_api_t` 能力清单补齐追加接口：`display_get_mode_timing_ex`、
  `monotonic_ns`、网络六个注册/收发成员；说明 `pdv_kernel_api_t` 只允许尾部追加且
  `PDV_DDK_VERSION_1_0 (0x0100)` 不变。
- §2.1：`pdv_display_mode_t` 的 `reserved` 更正为 `refresh_hz`（0=默认60Hz），补充
  `pdv_display_timing_t` 时序结构。
- §2.2：`pdv_display_driver_t` 补全尾部扩展字段 `can_set_mode_ex`、`set_mode_ex`、
  `get_current_refresh_hz`、`wait_vblank`、`enable_vblank_irq`、`flip_scanout`、
  **`get_dwm_ops`**。
- 新增 **§2.4 GPU DWM 合成后端（`pdv_dwm_ops_t`）**：完整函数表与常量（DWM 能力位、
  XRGB/ARGB 格式、ALPHA_BLEND / BILINEAR）、能力自检（自检失败必须 `get_caps()==0` 并置
  `has_faulted()` 粘滞位）、Back RT 首次 `surf_create` 约定、上传 pitch 单位、
  **整数像素中心**坐标系（D3D9/SVGA3D 约定，NV43 同步遵守）、`draw_crystal_glass` 的
  4-pass 半分辨率模糊与圆角/高光语义、`frame_begin/frame_present` 帧循环与扫描输出约定、
  软件光标由 WM 绘制（后端无需 HW cursor）、资源生命周期与有界等待要求。
- §5.5 网络 PDV 契约保留并纳入基准版本说明（e1000 / rtl8139 / rtl8168 / ar9280 都经
  `PDEVICE\` 的 PDV 装载，无 built-in 伪条目）。

#### 3. README 与配套文档同步（同版补充）

- `README.md` 版本号 26A450a → **26A452d**；新增 v26A452a → v26A452d 更新速览，删除过时的
  “v26A355a 网络预览”行；Tier 2 段落补充 v26A452b/c/d 修复与窗口拖动/缩放预览开关说明；
  QEMU / 冒烟测试 ISO 文件名改为 `pixel-neko-os_26A452d.iso`；文档索引补齐网络、浏览器说明与
  v26A451a … v26A452d 的全部发布说明。
- `docs/NETWORK.md` 重写为 v26A452d：外置 PDV（e1000 / rtl8139 / rtl8168 / ar9280 实验性）、
  Wi-Fi 802.11 核心与控制面板网络 / Wi-Fi 页、静态 IPv4 / 代理 / NTP 配置、DHCP 续租、
  完整套接字与 `pxe_net_ctrl` API；删除“无 Wi-Fi / 无套接字”等过时描述。
- `docs/DESKTOP.md` 更新到 v26A452d：Neko Aurora 默认壁纸 / 纯色背景 / `.pth` 主题（删除
  Stipple 50% 的旧描述），补充窗口拖动/缩放预览开关。
- `docs/P6_INSTALLER.md` 版本行与 Limine 引导项改为当前配置（含 Advanced Boot Options），
  删除过时的 `800x600x16` 描述；`docs/ACPI_S5.md` 版本行更新并补充 Tier 2 关机提示屏幕；
  `docs/THIRD_PARTY_NOTICES.md` §5 补充 v26A452a–d 修复均为自有实现的说明。

---

### 四、版本与验证

- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = d`（BUILD_NUMBER 保持 452）。
- `include/version.h`：`OS_BUILD = 26A452d`、`OS_FULL_STRING = Pixel Neko OS (Darwin 26A452d - Codename Snow Neko)`。
- `boot/limine.conf`、`boot/limine-installed.conf`、`apps/install/install.c` 同步 `26A452d`。

| 检查 | 结果 |
| --- | --- |
| 修改的 `wm/wm.c`、`wm/compositor_gpu.c`、`kernel/ui_settings.c`、`kernel/process/pxe.c`、`apps/cpanel/cpanel_general.c`、`apps/cpanel/cpanel.c`、`sdk/libpxe/runtime_r3.c`、`runtime_r0.c` 以内核 / 应用 CFLAGS（`-Wall -Wextra`）编译检查 | **通过，无告警** |
| `scripts/test_svga3d.c`（2566 checks）、`scripts/test_nv43.c`（含 scissor 断言） | **通过** |
| 完整 ISO 构建 + QEMU e1000 / rtl8139 网络冒烟测试 | 由 GitHub Actions `Build and Release OS ISO` 云端构建并自动发布 Pre-release |
