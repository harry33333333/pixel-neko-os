## Pixel Neko OS v26A451a — Snow Neko（Neko Crystal 优化与稳定性更新）

**版本**：`26A451a`（Darwin 26A451a · Codename Snow Neko）  
**发布通道**：GitHub Pre-release（beta）  
**适用平台**：x86-64（UEFI 与传统 Legacy BIOS 双模引导，Live Desktop / Graphical Installer / Safe Mode / Safe Graphics）

本版本基于 v26A450a（Neko Crystal）进行集中修复与体验完善：全面统一 Live CD 与本地安装模式的分区盘符解析、解决图片查看器设置壁纸与系统个性化设置不同步的问题、为全系统“浏览 / 打开 / 保存”入口引入独立的 Windows 风格文件管理对话窗口、修复 VMware Workstation（Windows 7+ 虚拟硬件 / GBObjects）下 SVGA3D 未能激活的问题、为 Neko Basic / Neko Crystal 全面同步白色应用底色与控件样式、为 Neko Crystal 窗口增加全四角圆角及按钮同步样式，并打磨顶部菜单栏与输入法指示器。

---

### 一、Live / 本地模式分区路径与配置同步

- **统一活动系统盘符（`settings_get_active_drive()`）**：
  - Live CD / 安装器模式下所有系统配置、内置主题、壁纸、开关机音与固件路径统一指向当前引导光盘分区（例如 `D:\`），不再错误回落到 `C:\`。
  - Live 模式启动时不再误扫描本地硬盘上的旧 `PIXEL.pse`，避免串读本地已安装分区路径或触发虚假的“未保存的主题”迁移状态。
  - 本地安装模式指向已安装系统分区；内核主题路径展开（`%SYSTEM%`）支持大小写不敏感匹配，并对失效盘符下的 `\system\...` 路径自动重映射到当前活动分区。
- **Live 模式主题切换与内存配置保持**：
  - 修复控制面板「个性化」页在 Live 模式下切换主题时盘符丢失或偶尔点击无效的问题，只读介质下的主题与壁纸修改即时提交至内存会话，关闭控制面板后不会回退。
  - 修复「图片查看器」应用桌面壁纸后未同步至「控制面板 → 个性化」的问题：无论本地模式还是 Live 模式（内存配置），外部设置/清除/恢复默认壁纸均实时同步更新主题描述符、离线模糊缓存与个性化页状态。

---

### 二、独立 Windows 风格文件打开 / 保存对话窗口

- **新增通用组件 `pxe_file_dialog_run()`（Ring 0 / Ring 3 双安全）**：
  - 弹出独立的文件管理选择窗口，支持左侧快捷桌面与全部盘符（磁盘 / 光驱 / U 盘 / 软驱）切换、路径栏与上级目录/刷新按钮、目录优先排序的可滚动文件列表（单击选中、双击进入目录或直接确认）、扩展名筛选切换以及支持 UTF-8 与输入法的文件名输入框。
- **全系统入口统一接入**：
  - **控制面板 → 个性化**：壁纸「浏览」、开机音「浏览」、关机音「浏览」。
  - **记事本**：打开、保存（未命名时）、另存为。
  - **图片查看器**：打开图片（工具栏按钮 / `O` 键）。
  - **媒体播放器**：打开音频文件（WAV / MP3 / FLAC）。
  - **视频播放器**：打开视频文件（菜单 / 工具栏 / `O` 键）。
  - **系统信息**：驱动页「加载 .pdv...」。

---

### 三、Neko Basic / Neko Crystal 视觉统一、圆角与顶栏打磨

- **系统应用白色底色与控件样式同步**：
  - 在 Neko Basic / Neko Crystal 主题下，系统内置应用（控制面板、系统信息、关于本机、计算器、时钟、CPU 检测、文件管理、记事本、任务管理器、图片查看器、媒体播放器、视频播放器）客户区底色统一为纯白（`#FFFFFF`，工具栏/状态栏使用浅灰面板底色 `#F6F7FA`），不再残留 Classic 灰色底色（内置游戏保持原有专属画布配色）。
  - `libpxe` 新增主题感知辅助接口（`pxe_ui_window_bg`、`pxe_ui_panel_bg`、`pxe_ui_border_col`、`pxe_ui_accent_col`、`pxe_draw_tab`、`pxe_draw_choice_btn`），全面同步选项卡、切换按钮、滑块与分隔线样式；清理控制面板中因缺失字形出现的方框乱码（`□`）。
  - 媒体播放器升级为 `RGB32` 真彩画布，融入 Neko 主题渲染体系。
- **Neko Crystal 应用圆角与水晶按钮同步**：
  - Neko Crystal 窗口启用 **8px 全四角圆角**（顶栏玻璃边框 + 底部左右 6px 抗锯齿客户区圆角遮罩，CPU 与 GPU 合成路径均同步支持）。
  - Neko Crystal 下应用内按钮与选项卡同步为 **6px 圆角晶体高光样式**（上层柔光折面、晶体蓝激活态与柔和边框）。
- **顶部菜单栏与输入法指示器优化**：
  - 移除顶部菜单栏文字与时钟背后突兀的白色光晕方块，并柔化光晕算法。
  - Neko 主题下输入法指示器由旧版黑框 `[EN]` / `[中]` 升级为现代圆角胶囊样式（中文态蓝色高亮胶囊、英文态浅色磨砂胶囊，ClearType 渲染）。

---

### 四、VMware SVGA 3D 加速修复与引导版本号更新

- **VMware SVGA 3D（Win7+ 虚拟硬件 / GBObjects）加速修复**：
  - 在 `vmwgfx` 初始化 FIFO 时按规范写入 `SVGA_FIFO_GUEST_3D_HWVERSION`（`WS8_B1`），并在硬件支持 `SVGA_CAP_GBOBJECTS` 时优先通过 STDU + OTables 建立现代显示路径（失败则回退 Legacy 2D）。
  - 修复现代 VMware Workstation 下 `SVGA_CAP_GBOBJECTS` 启用但 Legacy FIFO `3D_HWVERSION` 槽位读回为 `0` 导致误报 `FIFO 2D active (3D HWVERSION unsupported)` 的问题；新增回归单元测试用例覆盖该场景。
- **启动引导与版本信息更新**：
  - 同步更新 Live 引导配置（`boot/limine.conf`）、本地安装引导配置（`boot/limine-installed.conf`）、图形安装程序与内核构建号至 **`26A451a`**。

---

### 五、验证结果

- **全量交叉编译**：`bin/kernel.elf`、全部 PDV 驱动（含 `vmwgfx.pdv`）、`libpxe_r3.a` / `libpxe_r0.a`、POSIX 兼容 `gfx.c`、全部 14 个系统应用与 7 个内置游戏均编译链接通过，新增/修改文件零警告。
- **单元测试与合规检查**：
  - `scripts/test_svga3d.c`：`SVGA3D driver logic tests passed (852 checks)`（含 Win7 GBObjects 零 `3D_HWVERSION` 回归用例）。
  - `scripts/test_nv43.c`：`NV43 driver logic tests passed`。
  - `scripts/test_kernel_a2a6.sh`：5 项主机逻辑与 ABI 静态布局测试全通过。
  - `scripts/license_scan.py`：`[result] OK`（无协议合规问题）。

---

**Pixel Neko OS** 由 **Virtual_Desktop** 创作并以 **MIT License** 发布；内置游戏及早期网络栈部分初始代码由 [TairitsuTeK](https://github.com/TairitsuTeK) 贡献。
