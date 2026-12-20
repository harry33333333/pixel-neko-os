## Pixel Neko OS v26A450a — Snow Neko（Neko Crystal）

**版本**：`26A450a`（Darwin 26A450a · Codename Snow Neko）  
**发布通道**：GitHub Pre-release（beta）  
**适用平台**：x86-64（UEFI 与传统 Legacy BIOS 双模引导，Live Desktop / Graphical Installer / Safe Mode / Safe Graphics）

本版是 Pixel Neko OS 的 **Neko Crystal** 里程碑版本。在 v26A420b 引入的 ClearType TrueType 字体引擎之上，v26A450a 完成了 **三层渐进主题体系（Neko Crystal / Neko Basic / Classic）**、统一 `.pth` 主题与「个性化」体系、纯代码合成 WAV 系统开关机音、面向 NV43（GeForce 6600 LE）与 VMware SVGA 3D 的 **GPU 实时高斯模糊合成**，以及全项目署名与许可证清理。系统默认使用 **Neko Basic** 主题（Neko Aurora 默认壁纸 + ClearType 字体 + WAV 开关机音），在受支持的 3D 硬件上自动升级为 **Neko Crystal** 实时模糊玻璃，在任何不满足条件的环境中安全回退，保证零回归。

---

### 一、三层渐进主题体系

| 层级 | 主题 | 渲染方式 | 硬件依赖 | 使用场景 |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 2** | Neko Crystal | GPU 实时 4-Pass 可分离高斯模糊 + 主题着色 + 竖向晶体高光 + 圆角遮罩，VRAM 双缓冲 + VBlank/Fence 无撕裂呈现 | 支持 DWM 实时模糊的 GPU（首发 **NV43 / GeForce 6600 LE**、**VMware SVGA 3D**），32bpp | 受支持 GPU 且主题选择 Crystal 时自动启用 |
| **Tier 1** | Neko Basic（**系统默认**） | 纯 CPU 合成：透明顶栏 + 透明玻璃标题栏 + Windows 8 式扁平透明着色（真实透出下层窗口，壁纸区域采样离线模糊缓存） | 零 GPU 3D 依赖，16/32bpp LFB（含纯 2D 的 VMware SVGA II、QEMU 默认显卡） | 默认主题；Crystal 不可用或故障时的回落层级 |
| **Tier 0** | Classic（保底） | 经典 Mac Platinum 外观：20px 菜单栏 + 19px 条纹标题栏 + 点阵字体 | 零依赖，8–32bpp | 8bpp、安全模式、安装器模式与回归对照 |

- **透明顶栏与玻璃标题栏（Neko Basic / Crystal 共用）**：24px 透明顶栏（菜单文字 13px ClearType 深色 + 白色柔光，下拉菜单使用同材质且不透明度 ≥ 80%）；23px 透明玻璃标题栏（顶部 5px 抗锯齿圆角，外层暗描边 + 内层高光，居中 13px Bold ClearType 标题 + 柔和光晕）；左右下 2px 玻璃边框；窗口投影 Basic 6px / Crystal 12px。三颗标题栏按钮为 14px 圆形玻璃珠（左关闭樱粉、右折叠/缩放天蓝，非活跃半透明，悬停显现图标）。
- **Basic ↔ Crystal 零几何偏移**：两个 Neko 层级共享全部布局度量（`menubar_h=24 / titlebar_h=23 / border_w=2 / corner_radius=5 / btn_size=14 / btn_margin=6 / btn_gap=6`），切换主题时客户区坐标、按钮命中区与交互完全不变；仅阴影大小与晶体高光开关不同。
- **自动协商与热降级**：启动、分辨率/色深切换与应用主题时，内核按 `PDV_GFX_CAP_DWM_BLUR`、3D 故障状态、色深（必须 32bpp）与安全/安装器模式协商生效层级。选择 Crystal 但硬件不支持时，系统以 Neko Basic 样式显示并弹出说明，**主题偏好仍保留为 Crystal**，更换受支持显卡后自动启用；运行中发生 3D 超时/故障时当帧无黑屏回落 Neko Basic，弹出非阻塞顶部通知条，2D 显示与鼠标光标保持正常。
- **Neko 控件与交互**：`libpxe` 按钮、凹凸面板/输入框与滚动条在 Neko 主题下渲染为 4px 圆角、浅灰细边、柔和渐变与 ClearType 文本（PAL8 画布与 Classic 保持原经典外观）；窗口打开/关闭带约 100–150 ms 的轻量过渡反馈，标题栏玻璃珠按钮悬停以纯整数透明度插值 3–4 帧平滑亮起/淡出（Classic / 安全模式 / 安装器跳过；不影响输入响应）。
- **Classic 无回归**：Classic 层级保留原 Platinum 外观与全部经典交互路径（Classic 下窗口/菜单/控件的绘制与命中盒与旧版逐像素一致）。

---

### 二、GPU 实时模糊合成后端（Tier 2）

- **NVIDIA NV43（GeForce 6600 LE）**：在既有 2D/显示时序驱动之上实现 `pdv_dwm_ops_t` 加速后端——NV40 3D 管线（预汇编 FP30 微码，内联常量以整数位模式固化 9-tap 等效分离高斯权重）、1 MiB Shader & UI Atlas（4 段微码 + 64×64 纯整数圆角/竖向高光图集 + 96 个顶点槽）、双纹理单元、**4-Pass 实时模糊**（1/2 降采样 → 水平模糊 → 垂直模糊 → `fp_crystal_glass` 合成回 Back RT，仅覆盖玻璃矩形区域）、`frame_present(1)` VBlank 翻页。
- **VMware SVGA 3D**：严格区分 **`VMware SVGA II`**（纯 2D、无 3D 能力或自检未通过）与 **`VMware SVGA 3D`**（3D 加速、离屏自检 PASS）。兼容 Legacy SVGA3D 与 GBObjects 两种后端；5 段 DX9 SM2.0 字节码着色器（1 个直通顶点着色器 + 4 个像素着色器，共 712 B < 2 KiB）以整数 token 构造；离屏 **5 阶段自检**（纹理、纯色、真实模糊阶跃边缘检验、tint + 圆角遮罩、高光）全部通过才升级设备名称并上报 `PDV_GFX_CAP_DWM_BLUR`，否则回退为 `VMware SVGA II (3D Fallback)` 并热降级 Neko Basic。
- **GPU 合成器**：统一管理 Back RT、壁纸/图标/阴影/UI 叠加层与最多 32 个窗口表面（增量脏矩形上传，RGB32 直传 / RGB565 整数转换）；每帧按 Z 序合成实时模糊玻璃标题栏与边框、客户区纹理、24px 顶栏、菜单与 ClearType 文字叠加层。模态对话框/音量弹窗/右键菜单/输入法候选等复杂 CPU 叠加场景先由 CPU 渲染整帧再经 GPU 上传呈现，保持扫描输出连续；PAL8 窗口（如 `cmd`、`player`）整帧走 CPU 渲染上传兜底，不误触发降级。
- **洁净室与协议合规**：NV40/NV43 接口依据 [Envytools](https://github.com/envytools/envytools)（MIT）公开硬件文档，VMware SVGA3D 依据 VMware 公开的 MIT 许可硬件规范独立实现，**零 GPL/LGPL 代码**；全部 Ring 0 代码为纯整数（`-mgeneral-regs-only`，无 `float`/`double`）。详见 [`docs/THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 第 5 节。

---

### 三、统一主题与个性化体系（`.pth`）

- **主题内容**：一个 `.pth` 主题统一描述视觉效果层级（`classic` / `basic` / `crystal`）、玻璃颜色（`#RRGGBB`）与不透明度（0–100）、桌面背景（`wallpaper` / `color`，壁纸路径与显示模式或纯色值）、字体平滑（`bitmap` / `grayscale` / `cleartype_rgb` / `cleartype_bgr`）、系统声音方案（`wav` / `beeper` / `silent`、开机音/关机音路径与音量）。
- **主题文件格式**：UTF-8 INI 文本（`format=1`），支持 `%SYSTEM%` 路径展开与绝对路径；解析与序列化由 Ring 3 `libpxe` 完成，内核只接收校验后的二进制描述符（`pxe_theme_desc_t`，`theme_name[160]` 可容纳 48 个中文字符且保持 8 字节对齐，ABI 布局由 `scripts/test_kernel_abi.c` 静态断言锁定）。
- **主题目录与扫描**：`X:\system\themes\` 为唯一主题目录；每次打开个性化页与收到目录变更时自动扫描 `*.pth`（单文件 ≤ 16 KiB，最多 64 个；损坏文件以灰色条目提示且不会被应用）；内置主题固定在前，用户主题其后。内置 `Neko Crystal.pth`、`Neko Basic.pth`、`Classic.pth` 带 `builtin=1` 只读标记，可「另存为」但不可覆盖或删除；若在可写系统盘上误删，系统启动时自动从内置副本恢复。
- **LiveCD / 只读介质守卫**：在 LiveCD / ISO9660 / 安装器模式或系统卷只读时，跳过一切写盘（不恢复文件、不写 `PIXEL.pse`、不生成迁移主题），直接读取内核/libpxe 内置主题副本并禁用「保存主题 / 另存为 / 删除主题」，不产生写盘报错日志；内存中的主题切换仍完全可用。
- **双击 `.pth` 应用**：`system/assoc.ini` 注册 `pth=cpanel.pxe`；在文件管理器中双击 `.pth` 立即解析并应用主题（完整路径直传，支持含空格与中文文件名的主题文件）；若主题文件不在主题目录中，会询问是否复制到 `system\themes\`。
- **「个性化」页（控制面板）**：主题卡片与 96×60 实时缩略图、桌面背景（壁纸/纯色 12 色预设与 RGB 编辑）、视觉效果层级、玻璃颜色预设与不透明度滑块、字体平滑样张、系统声音方案与开机/关机音试听；支持保存主题、另存为（1–48 字符主题名，中文可）、删除用户主题、恢复默认。存在未保存修改时，关闭窗口、切换控制面板页或选择其他主题均会被弹窗拦截（另存为 / 放弃修改并还原 / 继续编辑）；控制面板被任务管理器强制结束或崩溃时，内核会话回收钩子自动还原外观。
- **持久化与迁移**：`PIXEL.pse` 升级至 **v3**（A/B 双槽、CRC 校验），新增已提交主题快照（`pxe_theme_desc_t`）与当前主题文件路径，保证主题文件被删除或损坏时仍以最后一次提交外观启动；100% 兼容读取 v1/v2 旧配置：旧点阵 `pattern` 字段读取后丢弃，在可写已安装系统盘上自动生成迁移主题 `我的主题 (升级迁移).pth`（`tier=basic`；原无壁纸时背景为灰色纯色 `#A8A8A8`，原有壁纸时沿用原壁纸路径与模式）；只读介质仅在内存中迁移。预览值永不写盘，电源路径不读取预览中的关机音。
- **桌面背景**：删除旧点阵桌面图案（`pxe_desktop_set_pattern()` 与 `PXE_CFG_SET_PATTERN` 保留为兼容空操作），改为 RGB 纯色背景（默认灰 `#A8A8A8`）+ 完整图片壁纸（Fill / Fit / Stretch / Tile / Center，Fit/Center 留边使用纯色背景）；默认壁纸为 **Neko Aurora**（`system/wallpapers/neko_aurora.png`，1920×1200 PNG，粉蓝丝绸极光与晶体折射光点；文件缺失或解码失败时回退灰色纯色并记录日志）。Basic 的离线壁纸模糊缓存（1/4 降采样 + 3 次整数盒式模糊，等效高斯）在壁纸/模式/分辨率变化或切入 Basic 时计算一次并参与玻璃采样。

---

### 四、系统开关机声音

- **默认 WAV 音效**：内置 `system/sounds/startup.wav`（约 3.0 秒，清澈明亮的上行大九和弦 + 玻璃铃音泛音 + 渐弱混响尾）与 `system/sounds/shutdown.wav`（约 2.0 秒，柔和温暖的下行终止和弦 + 平滑淡出）。两者均由仓库内 `scripts/gen_system_sounds.py` 以 Python 标准库纯代码合成（加法合成 + ADSR 包络 + 立体声延迟混响，44.1 kHz / 16-bit / 立体声，单文件 ≤ 700 KiB），无任何第三方音频素材，可随时复现。
- **开机音时机**：进入桌面并呈现首帧后，由后台低优先级工作线程播放，不阻塞合成器与桌面启动（播放期间打开播放器会正常抢占音频管线）。
- **关机/重启音与并发隔离**：进入关机/重启流程立即置 `g_shutting_down` 冻结调度器切回用户态与新的磁盘写入，先完成日志与文件系统落盘，再从内存预载的 PCM 缓冲播放关机音（上限 1.5 MiB、约 8.9 秒；解码支持 8/16/24/32-bit PCM 与 32-bit 浮点 WAV、单声道/立体声，非 44.1/48 kHz 采样率自动重采样归一化；落盘后不再访问磁盘；6 秒硬超时后立即断电/重启）。
- **方案可选与优雅回退**：主题可在 WAV / 蜂鸣器 / 静音三种方案间切换（内置主题默认均为 WAV）。无音频硬件、安装器模式或 WAV 缺失/解码失败时，在对应时机自动改用蜂鸣器开机/关机和弦并记录 `[SOUND] fallback to beeper`；蜂鸣器方案保持原 splash 时机不变。
- 说明：由于系统当前没有混音器，开机音播放期间启动播放器会停止开机音（属预期行为）。

---

### 五、署名、许可证与鸣谢清理

- **`LICENSE`**：MIT License，版权行更新为 `Copyright (c) 2026 Virtual_Desktop`（MIT 正文保持不变）。
- **关于本机**：第一层仅显示 `作者：Virtual_Desktop` / `基于 MIT 许可证发布`（英文：`Author: Virtual_Desktop` / `Released under the MIT License`）与系统信息，不出现任何游戏作者或第三方详情；底部左侧新增独立按钮 **「鸣谢…」/ `Credits...`**，点击进入二级鸣谢页面（带「返回 / Back」按钮，支持滚轮与滚动条），分区展示系统与工具链作者、内置游戏与早期网络贡献（`Tairitsu_tty`）以及第三方开源组件（FreeType、picolibc、mimalloc、libcpuid、Limine 等），并指向 `docs/THIRD_PARTY_NOTICES.md`。
- **启动画面与终端横幅**：启动画面署名改为 `Virtual_Desktop · MIT License`；命令提示符横幅改为 `MIT License · Virtual_Desktop.`。系统界面不再出现旧版权声明字样。
- **文档与贡献者**：新增 [`docs/CREDITS.md`](CREDITS.md) 鸣谢文档；`README.md` 文末新增 **Contributors** 一节，列出 `Virtual_Desktop`（作者：内核、桌面环境、SDK 与 PXE 工具链）与 [TairitsuTeK](https://github.com/TairitsuTeK)（内置游戏及早期网络栈部分初始代码）；内置主题 `author=Virtual_Desktop`。第三方上游必需版权声明（libcpuid、Limine、picolibc、FreeType、mimalloc、OFL 字体等）全部保留。
- **`docs/THIRD_PARTY_NOTICES.md`**：新增第 5 节「硬件洁净室参考（无第三方代码）」与第 6 节「项目自有资产（MIT 许可）」，登记 NV43 与 SVGA3D 洁净室实现依据、零 GPL 声明，以及 `neko_aurora.png`、`startup.wav`、`shutdown.wav`、`scripts/gen_system_sounds.py` 与三个内置 `.pth` 主题的 MIT 归属。

---

### 六、兼容性、升级与已知说明

- **从 v26A420b 升级**：首次启动会在可写系统盘上将旧 `PIXEL.pse`（v1/v2）迁移至 v3 并生成 `我的主题 (升级迁移).pth`（`tier=basic`，保留原语言/音量/壁纸状态；旧点阵 `pattern` 被丢弃）。全新安装或配置损坏时默认应用并提交 `Neko Basic.pth`（Neko Aurora 壁纸 + WAV 声音）。
- **降级路径**：8bpp、安全模式（`nopdv=1`）、安装器模式 → Classic；16bpp 或无 3D DWM 能力 → Neko Basic；32bpp + 3D 自检 PASS → 可在 Neko Crystal 运行。`-vga std` / 纯 2D `VMware SVGA II` 下正常以 Neko Basic 桌面运行。
- **ABI 兼容**：`pxe_basic_sysinfo_t` 仅在末尾追加字段（`desktop_color`、`ui_theme_pref`、`ui_theme_active` 等），`pxe_theme_desc_t` 布局固定并由 ABI 测试锁定；旧应用调用 `pxe_desktop_set_pattern()` / `PXE_CFG_SET_PATTERN` 为空操作返回成功，不崩溃。
- **已知限制**：
  - Neko Crystal 实时模糊需要 32bpp 与通过自检的 3D 硬件；当存在 PAL8 应用窗口（`cmd`、`player` 等）时该帧由 CPU 渲染后经 GPU 上传呈现（功能与 2D 内容正常，玻璃模糊不适用于该帧）。
  - 3D 加速的 NV43 实机（GeForce 6600 LE）与启用 3D 的 VMware SVGA 3D 虚拟机的实时模糊帧率与画质建议在对应硬件上体验；驱动会以离屏回读自检验证能力，任何硬件差异或故障都会自动安全回退 Neko Basic / 2D。
  - 系统当前无音频混音器：开机音播放期间启动播放器会停止开机音；无音频硬件时自动回退蜂鸣器。

---

### 七、主要验证结果

本版本在本地 MSYS2/clang 工具链与 CI 同款主机测试下完成以下验证：

- **全量构建**：`make -j8 CC=clang.sh CXX=clangxx.sh LD=ld.sh AR=ar.sh USER_CC=clang.sh all` 通过（`bin/kernel.elf` 链接成功；`nvg7x.pdv` 约 115 KB、`vmwgfx.pdv` 约 101 KB；全部 `APPS\*.pxe` 与 `GAME\*.pxe` 构建成功）。
- **主机单测与 ABI 测试**：`bash scripts/test_kernel_a2a6.sh` 5 项全 OK（含 `test_kernel_abi`：`pxe_theme_desc_t` = 952 字节、`pxe_basic_sysinfo_t` = 480 字节，布局静态断言通过）；`scripts/test_nv43.c` → `NV43 driver logic tests passed`；`scripts/test_svga3d.c` → `SVGA3D driver logic tests passed (844 checks)`；`scripts/test_nv43.c` 在 CI 中同时以 ASan/UBSan 运行。
- **协议与许可合规**：`python3 scripts/license_scan.py` → `[result] OK`（无 GPL / LGPL / AGPL / MPL / SSPL / CC-BY-SA / EUPL；`docs/THIRD_PARTY_NOTICES.md` 覆盖全部 26 个组件目录与 30 份许可证文件）；`python3 scripts/wpt_run.py --list` 正常选中 830 项纯 testharness 测试。
- **Ring 0 约束与保护资产**：内核、WM、驱动与 GPU 合成器代码全部以 `-mgeneral-regs-only` 编译，Ring 0 无 `float`/`double`；`Neko_Crystal_plan.md` 与默认壁纸 `neko_aurora.png` 校验和与基线一致。
- **ISO 打包与 QEMU 启动冒烟**：ISO 完整包含 `system/wallpapers/neko_aurora.png`、`system/themes/*.pth`、`system/sounds/startup.wav` / `shutdown.wav`、`system/assoc.ini`、`nvg7x.pdv`、`vmwgfx.pdv`；无头串口启动冒烟核对版本号显示 `26A450a`、无 panic/page fault、LiveCD 只读守卫无写盘报错，`-vga vmware` 下准确识别为 `VMware SVGA II` 并进入 Neko Basic 桌面。
- **CI 同款检查**：`.github/workflows/build.yml` 的 NV43 主机测试、内核 A2–A6 测试、协议/字体/WPT 检查、浏览器与渲染器测试、mimalloc 与 AAC 适配测试及完整 ISO 构建流水线均与本版兼容。

---

### 八、资源与相关文档

- 发布产物：`pixel-neko-os_26A450a.iso`（校验文件 `.iso.sha256`）与 `pixel_neko_source_26A450a.zip`（源码归档）。
- 相关文档：[鸣谢与贡献者](CREDITS.md) · [第三方开源许可与版权记录](THIRD_PARTY_NOTICES.md) · [持久化桌面与 Live 只读规则](DESKTOP.md) · [P6 离线安装器与独立引导](P6_INSTALLER.md) · [PDV 驱动开发指南](driver_develop.md) · [PXE 原生应用开发指南](executable_develop.md)。

---

**Pixel Neko OS** 由 **Virtual_Desktop** 创作并以 **MIT License** 发布；内置游戏及早期网络栈部分初始代码由 [TairitsuTeK](https://github.com/TairitsuTeK) 贡献。
