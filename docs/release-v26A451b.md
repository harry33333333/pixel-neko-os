## Pixel Neko OS v26A451b — Snow Neko（桌面选框、弹窗/切换器主题化、SVGA3D 修复与实时拖动）

**版本**：`26A451b`（Darwin 26A451b · Codename Snow Neko）  
**发布通道**：GitHub Pre-release（beta）  
**适用平台**：x86-64（UEFI 与传统 Legacy BIOS 双模引导，Live Desktop / Graphical Installer / Safe Mode / Safe Graphics）

本版本基于 v26A451a 进行视觉与图形体验全面打磨：将桌面图标选中/悬停改造为 Windows 风格半透明圆角玻璃磁贴，补齐关机/重启确认弹窗、`Alt+Tab` 窗口切换器以及其余系统浮层（输入法候选框、音量浮窗、右键菜单、重命名/权限/磁盘初始化/崩溃弹窗）的 Neko Basic / Neko Crystal 主题化渲染；定位并修复 VMware Workstation 下 SVGA3D 自检 `stage1 pixel mismatch` 导致的 3D 回退；补齐窗口打开过渡动画使其与关闭动画一致；并新增“拖动时显示窗口内容”开关与持久化支持。

---

### 一、Windows 风格桌面图标选择与全系统浮层主题化

- **Windows 风格桌面图标选中与悬停效果**：
  - 在 Neko Basic / Neko Crystal 主题下，移除旧版青色方框与深蓝文字底色，改为 Windows Aero/Fluent 风格的半透明圆角玻璃选框（支持鼠标悬停轻柔高亮 + 选中态浅蓝渐变玻璃、外框描边与内高光）。
  - 快捷方式左下角小箭头升级为现代白色圆角徽章 + 蓝色斜箭头，图标文字使用 12px ClearType 渲染并根据壁纸/纯色桌面明暗自适应对比度与柔和阴影；同时保留 Classic 经典样式不变。
- **关机 / 重启确认弹窗与 `Alt+Tab` 窗口切换器主题化**：
  - 关机与重启确认框采用 Neko 磨砂玻璃卡片、圆形电源/重启图标、ClearType 文字以及圆角玻璃按钮（取消、重启蓝键、关机红键），支持悬停反馈与 `Esc`/`Enter` 快捷键。
  - `Alt+Tab` 窗口切换器升级为毛玻璃浮窗面板，当前选中项与鼠标悬停项使用圆角玻璃高亮条、窗口缩略图标与底部快捷键提示。
- **其余系统浮层与对话框统一主题化**：
  - 同步美化桌面右键菜单（含悬停高亮条）、桌面图标重命名对话框、音量调节浮窗（现代进度条滑块与静音按钮）、输入法拼音候选浮窗、未初始化磁盘提示框、Ring 0 信任确认弹窗与应用程序崩溃弹窗。

---

### 二、VMware SVGA 3D 加速修复（解决 `stage1 pixel mismatch`）

针对实机日志中 `[SVGA3D] self-test stage failed: stage1 pixel mismatch` 导致回退至 `VMware SVGA II (3D Fallback)` 的问题，共定位并修复 7 处 SVGA3D 协议与着色器字节码缺陷：

- **GB Context MOB 容量不足**：`g_s3d_ctx_mob` 由 `4 KiB` 提升至 `64 KiB`（满足 `SVGAGBContextData` 硬件上下文需求），避免 VMware 主机丢弃 GB 上下文绑定。
- **非索引绘制误绑 STDU 扫描输出面**：`SVGA3dPrimitiveRange.indexArray.surfaceId` 由 `0`（当前主显示扫描输出表面 ID）修正为 `SVGA3D_INVALID_ID`（`0xFFFFFFFF`）。
- **顶点缓冲格式与上传修正**：顶点缓冲表面格式由 `SVGA3D_A8R8G8B8` 修正为 `SVGA3D_BUFFER`（`37`，`192×1` 字节线性缓冲）。
- **清除命令缺少裁剪矩形**：`SVGA3D_CMD_CLEAR` 补齐尾随 `SVGA3dRect`（此前发送 0 个矩形导致清屏为空操作）。
- **补齐视口深度范围、裁剪矩形与 D3D9 半像素偏移**：`svga3d_bind_rt()` 下发 `SVGA3D_CMD_SETZRANGE`（`0.0..1.0`）与 `SVGA3D_CMD_SETSCISSORRECT`，并在正交顶点常量中应用 D3D9 半像素中心偏移。
- **可分离模糊着色器字节码修正**：`svga3d_ps_blur_separable` 5 处采样权重寄存器由错误读取 `c0`（偏移量）修正为 `c1`（高斯权重），并补齐 `r0.zw` 写掩码。
- **Legacy 路径与 MOB ID 回收**：补齐 `SVGA3D_CMD_SURFACE_DMA` 尾随 `SVGA3dCopyBox`、修正 `svga3d_emit_surface_copy` 源/目标坐标参数，并增加 `1..239` MOB ID 循环分配与自检采样像素诊断日志。

---

### 三、窗口打开动画补齐与拖动显示窗口内容

- **窗口打开动画与关闭动画对齐**：
  - 将打开遮罩色调（`WM_GPU_ANIM_OPEN_RGB`）与关闭动画统一为深蓝灰玻璃过渡遮罩（`0x0032405A`），并在 CPU 与 GPU 合成路径均补齐顶部与底部高光边线（150ms 平滑淡出）。
  - 打开动画起始时刻改为窗口首次 `present` / `swap_buffer` 提交画面时触发（附 300ms 超时兜底），避免应用启动初始化期间动画提前结束；进程直接退出销毁全部窗口时也触发关闭动画。
- **支持“拖动时显示窗口内容”与开关持久化**：
  - 窗口管理器支持实时拖动窗口内容（Neko Crystal 下同步实时玻璃模糊合成），也可按需切换回经典“仅显示边框”模式。
  - **控制面板 → 常规** 新增「窗口拖动」双态开关（**显示窗口内容** / **仅显示边框**），默认开启“显示窗口内容”，并通过 `PIXEL.pse` 持久化保存（保持 `pxe_basic_sysinfo_t` 480 字节 ABI 布局不变）。

---

### 四、验证结果

- **VMware SVGA3D 单元测试**：`scripts/test_svga3d.c` 加严协议校验后全部通过（**1925 checks**）。
- **NV43 / 内核 ABI / 主机测试与合规扫描**：`test_nv43.c`、`test_kernel_abi.c`、`test_kernel_a2a6.sh`、`license_scan.py`、`subset_fonts.py --check --strict-hash` 及修改源码编译检查全通过。

---

**Pixel Neko OS** 由 **Virtual_Desktop** 创作并以 **MIT License** 发布；内置游戏及早期网络栈部分初始代码由 [TairitsuTeK](https://github.com/TairitsuTeK) 贡献。
