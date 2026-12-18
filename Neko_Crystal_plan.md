# Pixel Neko OS Neko 主题体系开发计划（Neko Crystal / Neko Basic / Classic）

> **文档状态**：架构设计与分阶段实施计划（基于 `v26A420b` 代码实测审计；Phase 1 TrueType ClearType 字体引擎已交付并从本计划移除）
> **目标版本**：全部完成后发布 **`v26A450a`**
> **核心目标**：
>
> 1. 在已就绪的 ClearType TrueType 字体之上，重塑桌面主题与合成架构，形成 **三层渐进式渲染管线**：
>    - **Tier 2 — Neko Crystal（GPU 实时模糊）**：与 Neko Basic **布局、度量、交互完全相同**，仅将玻璃背板升级为 **GPU 实时动态高斯模糊 + VBlank / Fence 无撕裂呈现**。首发支持 **GeForce 6600LE（NV43 实机）** 与 **VMware SVGA 3D（虚拟机 3D 加速，且与纯 2D 的 VMware SVGA II 严格区分）**。
>    - **Tier 1 — Neko Basic（纯 CPU，系统默认主题）**：**透明顶栏 + 透明玻璃窗口标题栏 + ClearType 字体 + 离线壁纸模糊 / 纯色着色**，玻璃语义接近 Windows 8：扁平着色、真实透出下方内容、无实时模糊。
>    - **Tier 0 — Classic（现有经典主题）**：保留现有 Mac Platinum 经典外观与点阵字体，作为 8bpp、安全模式、安装器模式与回归对照的保底基线。
> 2. 提供 **类 Windows 的统一主题与个性化体系**：内置三个主题，用户可自定义并另存为 `*.pth` 主题文件，主题目录自动扫描，双击 `.pth` 即可应用；系统声音（开机 / 关机）与主题绑定。
> 3. 开关机提示音由蜂鸣器升级为 **WAV 系统音频**（默认），蜂鸣器与静音作为可选项。
> 4. 项目署名与许可证清理：去除系统界面中的版权声明字样，系统主界面作者署名仅保留 **Virtual_Desktop**（原 XNZM），全项目以 MIT 协议发布；同时在「关于本机」第二层新增独立的 **「鸣谢 / Credits」** 入口，收录内置游戏贡献者（`Tairitsu_tty`）与第三方开源致谢。
>
> **硬性协议约束**：全项目严禁引入任何 GPL / LGPL 代码；第三方库与硬件资料严格限定在 **FTL、MIT、BSD-2/3-Clause、ISC、Apache-2.0、zlib、CC0 / Public Domain**，并同步更新 [`docs/THIRD_PARTY_NOTICES.md`](docs/THIRD_PARTY_NOTICES.md)。默认壁纸与系统音效为项目自有资产，随项目以 MIT 协议发布。

---

## 〇、修订记录

### 第 4 次修订（本次）

| # | 变更 | 说明 |
| :--- | :--- | :--- |
| 1 | **修复 `theme_name` UTF-8 溢出并锁定 ABI** | `pxe_theme_desc_t.theme_name` 由 `char[64]` 扩至 **`char[160]`**（容纳 48 个 3 字节 UTF-8 中文字符 + 终止符），UI/libpxe 校验限制为 `1–48 字符且 ≤ 159 UTF-8 字节`，并在 `scripts/test_kernel_abi.c` 中加入结构体大小与字段偏移断言；同步核实 `files.c` 直传 `argv[1]` 与 `fs/fat.c` 中文 LFN 读写无空格分词或编码问题。 |
| 2 | **增加只读介质（LiveCD / ISO9660 / 安装器）守卫** | §5.2 内置主题自动恢复、§5.6 主题写盘操作与 §5.8 旧配置迁移生成 `.pth` 均先检测 `settings_get_boot_mode()` 与系统卷 `is_readonly`，只读介质下直接从内存/内置副本加载与运行，不触发写盘报错。 |
| 3 | **加固关机音并发隔离、非标准 WAV 兼容与预览缓冲保护** | §6.4 进入 `sys_shutdown()` / `sys_reboot()` 立即置 `g_shutting_down = 1` 禁止切回用户态/WM 线程，仅允许硬件 IRQ 续填 DMA；关机音预载缓冲记录源格式或统一转换并按帧边界截断淡出，避免非 44.1 kHz / 单声道 / 8-bit WAV 变调倍速；`THEME_PREVIEW_SET` 不覆盖已提交的关机音常驻缓冲。 |
| 4 | **「关于本机」新增第二层「鸣谢 / Credits」入口** | §九保持「关于本机」第一层仅显示 `Virtual_Desktop` 与 MIT 协议，底部新增独立按钮 **「鸣谢…」/ `Credits...`**，点击后在第二层展示系统作者、`Tairitsu_tty`（基于工具链开发的内置游戏）与第三方开源组件致谢。 |

### 第 3 次修订

| # | 变更 | 说明 |
| :--- | :--- | :--- |
| 1 | **新增 VMware SVGA 3D 加速支持** | Tier 2 Neko Crystal 首发硬件扩展为 **GeForce 6600LE（NV43）+ VMware SVGA 3D** 双后端，共享同一套 `pdv_dwm_ops_t` 抽象；同时支持在 VMware 虚拟机中直接联调验收 Tier 2 实时模糊合成器。 |
| 2 | **严格区分 VMware SVGA II 与 SVGA 3D** | 两者共享 PCI ID `0x15AD:0x0405`，驱动改由 `SVGA_CAP_3D` + FIFO `3D_HWVERSION`（≥ WS6.5 / SM2.0+）+ 离屏回读自检进行精确判定：具备 3D 加速上报 **`VMware SVGA 3D`** 并启用 Tier 2；纯 2D（如 QEMU `-vga vmware` 或未勾选 3D 加速）上报 **`VMware SVGA II`** 并回落至 Tier 1。 |

### 第 2 次修订

| # | 变更 | 说明 |
| :--- | :--- | :--- |
| 1 | **文件更名** | `Aero_truetype.md` → `Neko_Crystal_plan.md`。 |
| 2 | **Neko Basic 玻璃改为 Windows 8 语义** | 不再是"只透出模糊壁纸"。Basic 玻璃**真实透出下方一切内容**（包括其他窗口），扁平着色、无实时模糊、无高光渐变；直接位于壁纸上方的部分采样离线模糊缓存，位于其他窗口上方的部分对实际像素做高浓度着色（见 §4.4）。 |
| 3 | **旧用户迁移** | 之前未使用壁纸的用户，升级后显示**灰色纯色背景**。 |
| 4 | **统一主题体系** | 新增 `.pth` 主题文件、主题目录自动扫描、三个内置主题、自定义另存为、双击应用、未保存不得退出（否则还原），见第五节。 |
| 5 | **Tier 2 不可用时的行为** | 允许选择 Neko Crystal；若显卡不支持，以 Neko Basic 样式显示并弹出提示（偏好保留为 Crystal）。 |
| 6 | **系统声音（代码合成 WAV）** | 开关机改为播放 WAV，声音方案与主题绑定，可选"音频 / 蜂鸣器 / 静音"；开机/关机 WAV 音效均通过仓库内 Python 合成脚本纯代码生成；开机音时机分析与结论见第六节。 |
| 7 | **署名与许可证清理** | 见第九节。 |
| 8 | **版本号** | 完成后发布 `v26A450a`。 |

### 第 1 次修订

移除 Phase 1；主题更名为 Neko Crystal / Neko Basic / Classic；默认 Neko Basic；维持 macOS 式顶栏 + 窗口标题栏布局（左关闭、右折叠/缩放），仅重绘按钮并略增高度；删除 8×8 点阵桌面图案，新增自定义纯色；保留图片壁纸；新增默认壁纸 Neko Aurora。

---

## 一、仓库现状审计与关键约束

| 子系统 | 现有实现 | 对本计划的约束 |
| :--- | :--- | :--- |
| **内核编译约束 (`Makefile`)** | 64 位 Higher-Half 内核，`-mgeneral-regs-only`。 | Ring 0 严禁 `float`/`double`；离线壁纸模糊、玻璃着色、阴影均为纯整数实现（64 位 SWAR）。 |
| **已交付字体基线 (`wm/font_ttf.c`, `include/font.h`, `sdk/include/pxe/gfx.h`)** | `font_draw_text_ttf()` / `font_measure_text_ttf()` / `font_draw_text_ttf_surface()`；用户态 `pxe_draw_text_ttf()` / `pxe_text_width_ttf()`；`FONT_FLAG_BOLD/MONO/CLEARTYPE/GLOW/GRAYSCALE/BGR`；`font_ttf_set_aa_mode()`。 | 直接复用，不再修改字体引擎；`FONT_FLAG_GLOW` 用于标题文字柔光。 |
| **窗口管理器 (`wm/wm.c`)** | 内核态合成器，最多 32 个 PXE 窗口；脏矩形与 Direct Scanout。几何硬编码：`win_client_origin()` 中 `x+1 / y+19`，顶部 20px 菜单栏，标题栏按钮 12×12（`in_cl` 关闭在左，`in_mi` / `in_mx` 在右），`clamp_win_pos()` 中 `screen_h - 28` 等。 | 先抽出主题度量；按钮位置语义保持不变；遮挡剔除需感知"玻璃框非不透明"。 |
| **桌面背景 (`wm/wm.c`, `wm/wallpaper.c`)** | 无壁纸时用 `g_patterns[6][8]` 点阵图案 + `palette32[7]/[8]`；图片壁纸 5 种模式；`wm/image_dec.c` 支持 BMP/PNG/JPEG。 | 删除图案，改为 RGB 纯色；新增离线模糊缓存。 |
| **设置与 ABI (`kernel/ui_settings.c`, `kernel/process/pxe.c`, `sdk/include/pxe/abi.h`)** | `PIXEL.pse` v2（A/B 双槽，v1 兼容）；`settings_init()` 在 splash **之前**执行，`settings_load()` 在 splash **之后**执行；`PXE_CFG_SET_PATTERN / SET_WALLPAPER* / CLEAR_WALLPAPER`。 | 升级到 v3；ABI 只追加；开机前需要能"预读"声音方案（§6.3）。 |
| **文件关联 (`system/assoc.ini`, `apps/files/files.c`)** | `[assoc] ext=app.pxe`，Files 双击时以文件路径作为 `argv[1]` 启动应用；`cpanel.pxe` 已支持 `argv[1]` 子页面参数（`net` / `wifi`）。 | 新增 `pth=cpanel.pxe` 即可实现双击应用主题。 |
| **窗口关闭事件 (`sdk/include/pxe/abi.h`)** | `PXE_EV_CLOSE` 由应用自行处理（记事本已有未保存拦截先例）。 | 控制面板可拦截关闭，实现"未保存不得退出"。 |
| **音频 (`drivers/audio/audio.c`, `drivers/audio/speaker.c`, `drivers/pdv/{hdaudio,ac97,cmi8738,ct4810}`)** | `audio_init()` 仅在 `ui_desktop_start()` 中调用（splash 之后）；播放依赖 `audio_poll()` 与 APIC 定时器 IRQ 中的 `audio_service_dma_irq()` 填充 DMA；`audio_play_file()` 已支持 WAV。蜂鸣器：`speaker_boot_chord()`（`splash_run()` 内）、`speaker_shutdown_chord()` / `speaker_reboot_chord()`（`kernel/ui_power.c`）。 | 开机 WAV 需要音频驱动 + 中断 + 调度器均已就绪（详见第六节）。 |
| **NV43 驱动 (`drivers/pdv/nvg7x/`)** | 2D 加速成熟；`pdv_display_driver_t` 预留 `wait_vblank` / `enable_vblank_irq` / `flip_scanout`。 | 尚未实例化 `NV40_3D`（Class `0x4097`），缺 VRAM 表面分配器与 `pdv_dwm_ops_t`。 |
| **VMware 驱动 (`drivers/pdv/vmwgfx/vmwgfx.c`)** | 已绑定 PCI `0x15AD:0x0405`，具备 FIFO 2D、STDU / GBObjects / MOB / OTable 框架与 `SVGA_CAP_3D` 探测，但名称一律硬编码为 `"VMware SVGA II"` 且未接入 3D 渲染命令。 | 需根据 `SVGA_CAP_3D`、`3D_HWVERSION` 与 3D 自检精确区分 **VMware SVGA II** 与 **VMware SVGA 3D**，并在 `vmwgfx` 中实现 `pdv_dwm_ops_t`（SVGA3D 离屏表面、Pixel Shader 高斯模糊与 Fence 呈现）。 |
| **署名 (`LICENSE`, `apps/about/about.c`, `kernel/splash.c`, `apps/cmd/cmd.c`)** | `LICENSE`: `Copyright (c) 2026 harry33333333 / Pixel Neko OS Contributors`；关于窗口与 splash：`(C) 2026 Tairitsu_tty / XNZM`；终端横幅：`(C) Pixel Neko OS Project`。 | 见第九节。 |

---

## 二、总体架构与三层降级体系

### 2.1 分层架构总览

```mermaid
flowchart TD
    subgraph Userland["Ring 3 应用层"]
        CPanel["控制面板 个性化页<br/>主题列表 / 编辑 / 另存为 / 双击 .pth 应用"]
        LibPXE["libpxe gfx.c / theme.c<br/>.pth 解析与序列化 + Neko/Classic 双态控件"]
    end

    subgraph Kernel["内核 (wm / kernel)"]
        ThemeCore["主题核心 wm/theme.c<br/>预览会话 / 提交 / 还原 + 度量 wm_theme_metrics_t"]
        Desktop["桌面背景 wm/wallpaper.c<br/>纯色 / 图片 + 离线模糊缓存"]
        Sound["系统声音 kernel/sys_sound.c<br/>WAV / 蜂鸣器 / 静音"]
        Settings["PIXEL.pse v3<br/>已提交主题快照 + 主题文件路径"]
    end

    subgraph Compositor["三层合成后端"]
        T2["Tier 2: Neko Crystal<br/>GPU 实时模糊 + VBlank 翻页"]
        T1["Tier 1: Neko Basic (默认)<br/>CPU Win8 式扁平透明玻璃"]
        T0["Tier 0: Classic"]
    end

    CPanel --> LibPXE --> ThemeCore
    ThemeCore --> Desktop
    ThemeCore --> Sound
    ThemeCore --> Settings
    ThemeCore --> T2
    ThemeCore --> T1
    ThemeCore --> T0
    T2 --> NV43["NV43 6600LE"]
    T2 --> SVGA3D["VMware SVGA 3D"]
    T1 --> LFB["任意 16/32bpp LFB / VMware SVGA II"]
    T0 --> LFB
```

### 2.2 三层能力对比矩阵

| 维度 | Tier 2: Neko Crystal | Tier 1: Neko Basic（默认） | Tier 0: Classic |
| :--- | :--- | :--- | :--- |
| **硬件依赖** | 支持 `PDV_GFX_CAP_DWM_BLUR` 的 GPU（首发 **NV43 6600LE**、**VMware SVGA 3D**），32bpp | 零 GPU 依赖，16/32bpp（含纯 2D **VMware SVGA II**） | 零依赖，8–32bpp |
| **布局与控制** | **与 Neko Basic 完全一致** | 透明顶部菜单栏 + 窗口顶部透明玻璃标题栏；左关闭、右折叠/缩放 | 现有 20px 菜单栏 + 19px 条纹标题栏 |
| **玻璃材质** | 背后实际内容的**实时高斯模糊** + 着色 + 柔和晶体高光 | **Windows 8 式扁平透明着色**：透出下方真实内容（壁纸部分取离线模糊缓存，窗口部分高浓度着色），无高光渐变 | 不透明 |
| **帧提交** | VRAM 双缓冲 + VBlank 无撕裂翻页 | backbuffer 脏矩形 + WC 回写 LFB | 现有路径 |
| **字体** | ClearType + 标题柔光 | ClearType + 标题柔光（16bpp 灰度 AA） | 点阵（可选 TTF） |
| **降级** | 不支持 / 3D 故障 / <32bpp → 以 Basic 样式显示并提示 | 8bpp / 安全模式 → Classic | 保底 |

### 2.3 协商与热降级状态机

```mermaid
stateDiagram-v2
    [*] --> ProbeCaps: 启动 / 分辨率切换 / 应用主题
    ProbeCaps --> NekoBasic: 主题 tier=basic 且 >=16bpp
    ProbeCaps --> NekoCrystal: 主题 tier=crystal 且 32bpp 且 DWM_BLUR 自检PASS
    ProbeCaps --> CrystalFallback: 主题 tier=crystal 但 GPU 不支持
    CrystalFallback --> NekoBasic: 以 Basic 样式显示 + 弹出提示
    ProbeCaps --> Classic: tier=classic 或 8bpp 或 安装器/安全模式

    NekoCrystal --> NekoBasic: 3D Fault / 超时 / 显存不足 / 降至16bpp（弹出提示）
    NekoBasic --> NekoCrystal: 应用 Crystal 主题且 GPU 就绪
    NekoBasic --> Classic: 8bpp / 应用 Classic 主题
    Classic --> NekoBasic: 应用 Basic 主题且 >=16bpp
```

**Crystal 不可用时的规则**：

- 控制面板中 Neko Crystal 主题与"视觉效果：Neko Crystal"选项**始终可选**，不灰显。
- 应用后若 GPU 不支持（无 `PDV_GFX_CAP_DWM_BLUR`、自检失败、非 32bpp），生效层级为 Basic，主题文件与 `PIXEL.pse` 中保存的偏好仍为 `crystal`，换到支持的显卡后下次启动自动升级。
- 弹出提示（控制面板内模态框；双击 `.pth` 应用时同样弹出）：

  > **Neko Crystal 当前不可用**
  > 当前显卡（{gpu_name}）不支持 GPU 实时模糊合成，已改用 Neko Basic 样式显示。主题设置已保留，更换或启用支持的显卡（如 GeForce 6600LE 或 VMware SVGA 3D）后将自动启用。
  > [确定]

- 运行中 3D 故障热降级时，由 WM 弹出系统通知条（不打断当前操作）。
- `pxe_basic_sysinfo_t` 中 `ui_theme_pref` 与 `ui_theme_active` 分开上报，控制面板据此显示"已选择 Crystal（当前以 Basic 运行）"。

---

## 三、Neko 主题布局与视觉规范（Basic / Crystal 共用）

### 3.1 主题度量抽象（`include/wm_theme.h`, `wm/theme.c`）

```c
typedef enum {
    WM_THEME_CLASSIC      = 0, /* Tier 0 */
    WM_THEME_NEKO_BASIC   = 1, /* Tier 1（默认） */
    WM_THEME_NEKO_CRYSTAL = 2, /* Tier 2 */
} wm_theme_tier_t;

typedef struct {
    wm_theme_tier_t tier;
    int menubar_h;        /* Classic: 20 | Neko: 24 */
    int titlebar_h;       /* Classic: 19 | Neko: 23 */
    int border_w;         /* Classic: 1  | Neko: 2（1px 外暗线 + 1px 内高光） */
    int corner_radius;    /* Classic: 0  | Neko: 5 */
    int shadow_size;      /* Classic: 0  | Basic: 6 | Crystal: 12 */
    int btn_size;         /* Classic: 12 | Neko: 14 */
    int btn_margin;       /* Classic: 4  | Neko: 6 */
    int btn_gap;          /* Classic: 4  | Neko: 6 */
    int title_font_px;    /* Neko: 13（Bold） */
    int menu_font_px;     /* Neko: 13 */
    bool glass;
    bool glass_highlight; /* Basic: false（Win8 扁平） | Crystal: true */
    bool title_glow;
    uint32_t glass_color;     /* 0x00RRGGBB，来自主题 */
    uint8_t  glass_opacity;   /* 0..100，来自主题 */
} wm_theme_metrics_t;

extern wm_theme_metrics_t g_theme;
```

- 所有几何函数（`win_client_origin`、`get_win_geom`、`rs_dir`、`in_cl/in_mi/in_mx`、最大化工作区 `y = menubar_h`、`clamp_win_pos`）统一读取 `g_theme`；Neko 下按钮命中区外扩 2px。
- Basic 与 Crystal 共享全部几何字段，切换时客户区坐标零变化。

### 3.2 透明顶部菜单栏（macOS 式）

- 高度 20 → **24px**，内容布局（左侧 Neko 徽标 / 应用菜单，右侧输入法、时钟等托盘）保持现状。
- 材质：玻璃背板 + 主题色着色（顶栏不透明度 = `glass_opacity` × 0.8，最低 35%）+ 底部 1px `rgba(255,255,255,0.55)` 高光线 + 1px `rgba(0,0,0,0.12)` 分隔线。
- 文字 13px ClearType 深色 `#1E1E28` + 白色柔光；下拉菜单面板同材质，着色浓度 ≥ 80%。
- 菜单项悬停：4px 圆角 `rgba(120,160,230,0.35)` 淡蓝高亮块。

### 3.3 透明玻璃窗口标题栏

- 高度 19 → **23px**；顶部两角 5px 抗锯齿圆角；外层 1px `rgba(0,0,0,0.45)` 描边，内层 1px `rgba(255,255,255,0.50)` 高光。
- 活跃窗口按 `glass_color` / `glass_opacity` 着色；非活跃窗口不透明度 × 0.7 并向白色降饱和。
- Crystal 额外叠加上半部 0→35% 白色竖向晶体高光；Basic 保持 Win8 式纯扁平。
- 标题：居中 13px Bold ClearType `#1A1A24` + `FONT_FLAG_GLOW`（半径 6px）；非活跃 `#6A6A78`。
- 左/右/下边框 2px 同材质；外投影 Basic 6px / Crystal 12px（整数预计算 9-Slice Alpha）。

### 3.4 标题栏按钮重绘（位置不变）

| 按钮 | 位置 | Neko 外观（14px 圆形玻璃珠） | 悬停 / 按下 |
| :--- | :--- | :--- | :--- |
| **关闭** | 左侧 | 樱粉红 `#F07890 → #D04868` 径向渐变 + 顶部椭圆高光 + 1px 暗描边 | 显现白色 "×" 并增亮；按下加深 |
| **折叠** | 右侧 | 淡天蓝 `#9CC8F0 → #5A90D0` | 显现 "−" |
| **缩放** | 右侧最外 | 淡天蓝，同上 | 显现 "+" / 还原图标 |

非活跃窗口三颗按钮为半透明灰白，悬停恢复彩色；禁用按钮绘制为 30% 透明空心环；按钮位图在主题切换时整数预渲染进 `wm/theme_assets.c` 图集。

### 3.5 Classic（Tier 0）

保持 `wm/wm.c` 现有绘制与交互完全不变；唯一变化：无壁纸时点阵图案改为纯色背景。

### 3.6 Ring 3 控件现代化（`sdk/libpxe/gfx.c`）

`pxe_draw_button()`、`pxe_draw_bevel_box()`、`pxe_draw_scrollbar()` 读取 `ui_theme_active`，Neko 下渲染 4px 圆角柔和按钮、浅灰细边、圆润滚动条与 TrueType 文本；`PAL8` 画布保持经典外观。

---

## 四、桌面背景重构：纯色 + 图片壁纸 + 默认 Neko Aurora

### 4.1 删除点阵桌面图案

- 删除 `g_patterns[6][8]`、`wm_draw()` 内全部图案填充分支、`g_desktop_pattern`、`settings_set_pattern()`、控制面板 `k_pat_names[]` / `k_pat_names_zh[]` 及切换逻辑。
- ABI 兼容桩：`pxe_basic_sysinfo_t.desktop_pattern` 恒为 0；`PXE_CFG_SET_PATTERN` / `pxe_desktop_set_pattern()` 为空操作返回 0。

### 4.2 自定义纯色背景

- `uint32_t g_desktop_color`（`0x00RRGGBB`）。**灰色默认值** `0x00A8A8A8`（与 Classic 桌面灰调一致），用于：Classic 内置主题、旧用户迁移、壁纸加载失败兜底。
- 32bpp 行级 `memset32` 填充；24/16bpp 转换；8bpp 映射最近调色板索引。
- Fit / Center 模式留边区域改用 `g_desktop_color`（取代硬编码黑色）。
- 新增 `PXE_CFG_SET_DESKTOP_COLOR` 与 `pxe_desktop_set_color(uint32_t rgb)`（作为主题预览会话中的单项修改通道，见 §5.5）。

### 4.3 图片壁纸（完整保留）

- `wallpaper_set_image()` / `wallpaper_render()`、Fill / Fit / Stretch / Tile / Center 五种模式、BMP/PNG/JPEG 解码全部保留。
- 默认壁纸 `system/wallpapers/neko_aurora.png`（1920×1200 PNG，**已完成，可直接使用**，详见第八节），由 Neko Crystal / Neko Basic 内置主题引用；文件缺失或解码失败时回退为灰色纯色并记录日志。

### 4.4 Neko Basic 玻璃取样（Windows 8 语义）

合成器按 Z-Order 自底向上绘制，绘制某窗口玻璃框时，backbuffer 中已是其下方的完整画面。对每段玻璃跨度（span）：

1. **下方仅为壁纸**（玻璃矩形减去所有更低层窗口矩形后的剩余区域）：采样**离线壁纸模糊缓存** `wallpaper_blur_cache[x,y]`，再按 `glass_opacity` 着色——呈现柔和通透的毛玻璃感，零实时模糊开销。
2. **下方是其他窗口**：直接对 backbuffer 中的**实际像素**做扁平着色混合，不模糊；此区域着色不透明度自动提升到 `max(glass_opacity, 70%)`，保证标题文字可读——这与 Windows 8 窗口框真实透出下方窗口、但无模糊的观感一致。
3. **纯色背景**：不分配模糊缓存，规则 1 直接使用 `g_desktop_color`（"纯色着色"）。

配套要求：

- **模糊缓存**：壁纸设置/更换、显示模式变化、分辨率变化、切到 Basic 时计算一次；1/4 降采样 → 3 次整数盒式模糊（等效高斯，原分辨率半径 ≈ 24px）→ 双线性放大；每 32 行调用 `scheduler_compositor_pointer_checkpoint()`；1920×1200 源图目标 < 80 ms。分配失败时退化为对壁纸实际像素着色。
- **脏矩形传播**：任何位于玻璃框下方的内容变化（下层窗口 present、移动、壁纸刷新），其脏矩形与上层玻璃框求交后按 Z-Order 重绘玻璃框。
- **遮挡剔除修正**：玻璃框（标题栏 + 边框）标记为半透明，不再参与"完全遮挡下层"的剔除判定；客户区仍为不透明。
- **Span 切分**：每窗口最多与 31 个下层矩形求差，结果缓存在窗口几何未变时复用。

### 4.5 持久化（`PIXEL.pse` v3）

- `PSE_VERSION 3u`，A/B 双槽不变；v1/v2 兼容读取（迁移规则见 §5.7）。
- v3 新增"已提交主题快照"（`pxe_theme_desc_t`，见 §5.4）与 `char theme_path[256]`（当前主题文件路径）。快照保证主题文件被删除或损坏时，系统仍能以最后一次提交的外观启动。

---

## 五、统一主题与个性化体系（`.pth`）

### 5.1 主题内容范围

一个主题完整描述以下全部可定制项（与 Windows 主题同理）：

| 分组 | 项目 |
| :--- | :--- |
| **视觉效果** | 层级 `classic` / `basic` / `crystal` |
| **玻璃颜色** | `glass_color`（#RRGGBB）、`glass_opacity`（0..100） |
| **桌面背景** | 模式 `wallpaper` / `color`；壁纸路径；壁纸显示模式；纯色值 |
| **字体平滑** | `bitmap` / `grayscale` / `cleartype_rgb` / `cleartype_bgr` |
| **系统声音** | 方案 `wav` / `beeper` / `silent`；开机音、关机音路径；提示音音量 |

### 5.2 主题目录与扫描

| 目录 | 内容 |
| :--- | :--- |
| `X:\system\themes\` | **唯一主题目录**：三个内置主题与用户另存的主题均放在此处；控制面板每次打开个性化页、以及收到目录变更时自动扫描 `*.pth` |
| `X:\system\wallpapers\` | 系统壁纸（`neko_aurora.png`） |
| `X:\system\sounds\` | 系统音效（`startup.wav`、`shutdown.wav`） |

（`X:` 为系统盘，由 `pxe_basic_sysinfo_t.system_drive` 解析。）

- 扫描规则：只解析扩展名为 `.pth` 且文件 ≤ 16 KiB 的文件，最多列出 64 个；解析失败的文件以"损坏的主题"灰色条目列出并提示原因，不会被应用。
- 排序：内置主题固定在前（Neko Crystal、Neko Basic、Classic），其后为用户主题按名称排序。
- 内置主题带 `builtin=1` 标记，控制面板中**只读**（不可覆盖、不可删除，只能"另存为"）；即使用户在磁盘上误删，系统在启动时从内置副本自动恢复这三个文件。
- **只读介质守卫（LiveCD / ISO9660 / 安装器模式）**：恢复前必须检查 `settings_get_boot_mode()`（是否为 `SETTINGS_BOOT_LIVE` / `SETTINGS_BOOT_INSTALLER`）以及系统卷的 `drive->is_readonly`；在只读介质上**跳过写盘恢复**，直接从内核/libpxe 内置的主题描述符副本读取并列出这三个主题，不产生写盘报错日志。

### 5.3 `.pth` 文件格式（UTF-8 INI 文本）

```ini
; Pixel Neko OS Theme
[theme]
format=1
name=Neko Basic
name_zh=Neko 基础
author=Virtual_Desktop
builtin=1

[visual]
tier=basic                 ; classic | basic | crystal
glass_color=#F4EEF8
glass_opacity=55
font_aa=cleartype_rgb      ; bitmap | grayscale | cleartype_rgb | cleartype_bgr

[desktop]
mode=wallpaper             ; wallpaper | color
wallpaper=%SYSTEM%\wallpapers\neko_aurora.png
wallpaper_mode=fill        ; fill | fit | stretch | tile | center
color=#C8D8F0

[sounds]
scheme=wav                 ; wav | beeper | silent
startup=%SYSTEM%\sounds\startup.wav
shutdown=%SYSTEM%\sounds\shutdown.wav
volume=80
```

- `%SYSTEM%` 展开为 `X:\system`；也接受绝对路径（如用户自己的 `D:\Pictures\cat.png`）。
- 未知键忽略，缺失键取 Neko Basic 默认值；`format` 大于支持版本时拒绝应用并提示升级系统。
- 解析与序列化共用 `sdk/libpxe/theme.c`（Ring 3），内核不解析文本，只接收校验后的二进制描述符。

### 5.4 三个内置主题

| 主题文件 | 视觉效果 | 背景 | 玻璃 | 字体 | 声音 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `Neko Crystal.pth` | crystal | Neko Aurora（Fill） | `#F4EEF8` / 50% | ClearType RGB | WAV |
| `Neko Basic.pth`（**系统默认**） | basic | Neko Aurora（Fill） | `#F4EEF8` / 55% | ClearType RGB | WAV |
| `Classic.pth` | classic | 纯色灰 `#A8A8A8` | — | 点阵 | WAV |

> 三个内置主题默认均使用 WAV 音频；蜂鸣器需用户在声音设置中手动选择并另存为自己的主题。

内核侧二进制描述符（`sdk/include/pxe/abi.h`）：

```c
typedef struct {
    uint16_t size, version;          /* sizeof / 1 */
    uint8_t  tier;                   /* 0 classic, 1 basic, 2 crystal */
    uint8_t  font_aa;
    uint8_t  glass_opacity;
    uint8_t  desktop_mode;           /* 0 color, 1 wallpaper */
    uint32_t glass_color;
    uint32_t desktop_color;
    uint8_t  wallpaper_mode;
    uint8_t  sound_scheme;           /* 0 wav, 1 beeper, 2 silent */
    uint8_t  sound_volume;
    uint8_t  reserved0;
    char     wallpaper_path[256];
    char     startup_wav[256];
    char     shutdown_wav[256];
    char     theme_name[160];        /* 容纳 48 个 UTF-8 中文字符 (≤144B) + NUL，保持 8B 对齐 */
} pxe_theme_desc_t;
```

- **ABI 布局锁定**：`theme_name` 扩充至 `char[160]` 以避免 48 个中文字符（UTF-8 最长 144 字节）被截断；在 `scripts/test_kernel_abi.c` 中补充 `sizeof(pxe_theme_desc_t)` 与各关键字段 `offsetof` 的检查（及 `_Static_assert`），确保内核态与用户态 ABI 严格一致。

### 5.5 内核主题会话（预览 / 提交 / 还原）

新增系统调用 `SYS_THEME_CTL(op, const pxe_theme_desc_t* desc, const char* theme_path)`：

| op | 行为 |
| :--- | :--- |
| `THEME_PREVIEW_BEGIN` | 记录当前已提交快照为还原点，登记会话所有者 PID（全系统同一时刻仅一个会话） |
| `THEME_PREVIEW_SET` | 立即应用 `desc` 到屏幕与声音设置，**不写 `PIXEL.pse`** |
| `THEME_COMMIT` | 将 `desc` + `theme_path` 写入 `PIXEL.pse` v3，结束会话 |
| `THEME_REVERT` | 恢复还原点外观，结束会话 |
| `THEME_APPLY` | 一步到位"应用并提交"（用于双击 `.pth` 与列表中选择已保存主题） |

- **进程退出兜底**：会话所有者进程退出（正常关闭、崩溃、被任务管理器结束）而未 COMMIT 时，内核在进程回收钩子中自动 `REVERT`。
- **掉电 / 重启兜底**：预览值从不写盘，重启后天然回到最后提交的主题；此外 `THEME_PREVIEW_SET` **不覆盖**已提交的关机音常驻 PCM 缓冲（控制面板内试听通过 `pxe_audio_play_file()` 独立完成），仅在启动加载与 `THEME_COMMIT` / `THEME_APPLY` 时重新预载关机音，防止预览未保存期间意外关机或断电时误播预览音。
- 应用顺序：先算壁纸与模糊缓存（后台分块，期间保持旧画面），再一次性切换度量与层级并整屏重绘，避免闪烁；Crystal 不可用时按 §2.3 回退并通过返回码 `THEME_RC_CRYSTAL_UNAVAILABLE` 通知调用方弹窗。

### 5.6 控制面板"个性化"页（`apps/cpanel/cpanel_theme.c`）

```
┌─ 个性化 ─────────────────────────────────────────────────────┐
│ 主题                                                         │
│ ┌─────────┐ ┌─────────┐ ┌─────────┐ ┌─────────┐              │
│ │ 预览缩略 │ │ 预览缩略 │ │ 预览缩略 │ │ 预览缩略 │ ...          │
│ │✓Neko    │ │ Neko    │ │ Classic │ │ 我的主题 │              │
│ │ Basic   │ │ Crystal │ │         │ │         │              │
│ └─────────┘ └─────────┘ └─────────┘ └─────────┘              │
│ [未保存的主题 ●]（有修改时出现）                               │
│──────────────────────────────────────────────────────────────│
│ 桌面背景   [图片壁纸 ▼]  路径 [..........] [浏览] 模式 [填充 ▼] │
│            纯色  ■■■■■■■■■■■■ (12 色预设)  R[ ] G[ ] B[ ]      │
│ 视觉效果   (•) Neko Basic  ( ) Neko Crystal  ( ) Classic       │
│ 玻璃颜色   ■■■■■■■■ (预设)  透明度 [====|----] 55%            │
│ 字体平滑   [ClearType (RGB) ▼]   样张：Pixel Neko 像素猫       │
│ 系统声音   (•) 音频 WAV  ( ) 蜂鸣器  ( ) 静音                  │
│            开机音 [startup.wav] [浏览] [▶试听]                  │
│            关机音 [shutdown.wav] [浏览] [▶试听]   音量 [===|--] │
│──────────────────────────────────────────────────────────────│
│        [保存主题]  [另存为...]  [删除主题]  [恢复默认]          │
└──────────────────────────────────────────────────────────────┘
```

**交互规则**：

1. **选择主题卡片**：若当前无未保存修改，立即 `THEME_APPLY` 并提交；若有未保存修改，先弹出 §5.6-5 的保存确认。
2. **修改任意项**：首次修改时 `THEME_PREVIEW_BEGIN`，之后每次修改 `THEME_PREVIEW_SET` 实时预览；列表出现"未保存的主题 ●"条目并被选中。
3. **保存主题**：仅当基于用户主题修改时可用，覆盖原 `.pth`（先写 `*.pth.tmp` 再重命名，原子替换）后 `THEME_COMMIT`；基于内置主题修改时该按钮禁用，提示"内置主题只读，请另存为"。
4. **另存为**：输入主题名（1–48 字符且 ≤ 159 UTF-8 字节，禁止 `\ / : * ? " < > |`；中文允许），文件名为 `<主题名>.pth`；重名时确认覆盖（内置主题名不可覆盖）；写入成功后 `THEME_COMMIT` 并在列表中选中新主题。只读介质（LiveCD）下禁用「保存主题」「另存为」「删除主题」并提示系统盘为只读，仍支持在内存中实时切换内置主题。
5. **未保存不得退出**：存在未保存修改时，以下操作均被拦截并弹出模态框：关闭控制面板窗口（拦截 `PXE_EV_CLOSE`）、切换到其他控制面板页、选择其他主题卡片。

   > **主题尚未保存**
   > 你修改了当前主题。必须保存为主题文件才能保留这些修改，否则将还原为「{上次主题名}」。
   > [另存为主题...]   [放弃修改并还原]   [继续编辑]

   - "另存为主题…" → 走第 4 步，保存成功后才继续原操作；用户取消另存为则回到编辑状态。
   - "放弃修改并还原" → `THEME_REVERT`，再继续原操作。
   - 进程被强制结束 → 内核兜底还原（§5.5）。
6. **删除主题**：仅用户主题可删；删除当前正在使用的主题时，自动切换回 Neko Basic 并提交。
7. **恢复默认**：应用 `Neko Basic.pth`（若有未保存修改，先走第 5 步确认）。
8. **Crystal 不可用**：选择后按 §2.3 弹出提示，页面中视觉效果显示"Neko Crystal（当前以 Basic 运行）"。
9. **缩略图**：卡片缩略图 96×60，按主题实时生成（壁纸缩略 + 玻璃色条 + 标题栏示意），结果缓存到内存，目录变化时失效。
10. **试听**：调用 `pxe_audio_play_file()` 播放所选 WAV；蜂鸣器方案下"试听"播放蜂鸣器开机和弦。

### 5.7 双击 `.pth` 应用

- `system/assoc.ini` 新增 `pth=cpanel.pxe`；Files 双击 `.pth` 时启动 `cpanel.pxe <path>`。
  - *代码实测确认*：`apps/files/files.c` 通过 `const char* argv[2] = { app_path, full }; pxe_spawn(app_path, 2, argv);` 直接以数组传递完整路径，不经 shell 按空格分词；且 `fs/fat.c`（`write_lfn_component()` / `decode_lfn_slot_chars()`）已完整支持 UTF-8 ↔ UTF-16LE 长文件名（LFN）读写，因此 `Neko Basic.pth`、`Neko Crystal.pth`、`我的主题 (升级迁移).pth` 等含空格与中文括号的路径可安全直传与读写。
- `cpanel` 在 `argv[1]` 以 `.pth` 结尾时：解析 → 校验 → `THEME_APPLY` → 打开个性化页并在顶部提示"已应用主题「{name}」"。主题不在 `X:\system\themes\` 时，提示"是否同时复制到主题目录？[复制] [仅应用]"，以便下次出现在列表中。
- 解析失败：弹窗显示错误行号与原因，系统外观不变。
- Files 中 `.pth` 显示专用主题图标，右键菜单提供"应用主题"。

### 5.8 首次启动与旧版本迁移

| 情况 | 行为 |
| :--- | :--- |
| 全新安装 / 无 `PIXEL.pse` / 配置损坏 | 应用并提交 `Neko Basic.pth`（Neko Aurora 壁纸 + WAV 声音） |
| v1/v2 配置，`wallpaper_active == 0` | 自动生成用户主题 `我的主题 (升级迁移).pth`：tier=basic、**灰色纯色背景 `#A8A8A8`**、其余取 Neko Basic 默认，设为当前主题 |
| v1/v2 配置，`wallpaper_active == 1` | 同上生成迁移主题，背景沿用原壁纸路径与显示模式 |
| 旧 `pattern` 字段 | 读取后丢弃 |

> **只读介质守卫**：上述旧配置迁移（生成 `我的主题 (升级迁移).pth` 与写入 `PIXEL.pse` v3）仅在**可写已安装系统盘**上执行；若处于 LiveCD / ISO9660 或安装器模式（系统卷 `is_readonly == 1`），仅在内存中应用对应主题描述符，不尝试创建迁移 `.pth` 文件或写盘。

---

## 六、系统开关机声音

### 6.1 开机音时机分析

当前启动顺序（`kernel/core/main.c`）：

```
[18/23] storage_init → vfs_init → settings_init → font_ttf_init
[18b]   pdv_autoload_boot_drivers（音频 PDV 模块装入，但尚未探测）
        ui_compat_init → splash_run()  ← 现有蜂鸣器开机和弦 speaker_boot_chord() 在这里
        settings_load()               ← 用户设置在 splash 之后才加载
[19/23] fpu_init → scheduler_init
...
[22/23] ui_desktop_start() → gfx_accel_init → audio_init()  ← 音频驱动在这里才探测
        smp_init → scheduler_start()  ← 中断在这里才首次开启
```

WAV 播放链路需要：① `audio_init()` 完成驱动探测与编解码器初始化；② APIC 定时器 IRQ 驱动 `audio_service_dma_irq()` 续填 DMA；③ `audio_poll()` 从文件流式解码。**这三项在 splash 时刻全部不具备**。

| 方案 | 做法 | 代价 / 风险 | 评估 |
| :--- | :--- | :--- | :--- |
| **A. splash 时机播放**（Classic Mac OS 式，与现有蜂鸣器同时机） | 把 `audio_init()` 前移到 splash 之前；为 HDA / AC97 / CMI8738 / CT4810 四个驱动各新增"无中断一次性播放"接口：整段解码进 DMA 缓冲后启动流，由硬件自行播完；同时需在 splash 前预读声音方案 | HDA 编解码器复位与枚举需数百毫秒，直接拖慢 splash 出现；四个驱动都要新增无 IRQ 路径；中断关闭期间无法处理缓冲耗尽；splash 可被按键跳过，声音会被截断 | 工程量大、风险高，不推荐 |
| **B. 进入桌面后播放**（Windows Vista/7 式） | 调度器启动、桌面首帧呈现后，由后台线程调用现有 `audio_play_file()` | 声音比 splash 晚约 1–3 秒出现 | **零驱动改动、全部现有声卡即刻可用，推荐** |

**结论：采用方案 B——全部加载完成、进入桌面后播放开机音。**蜂鸣器方案保持现有 splash 时机不变（蜂鸣器不依赖驱动与中断，本就适合早期发声）。

### 6.2 开机音具体触发点

- 新增 `kernel/sys_sound.c`，在 `ui_desktop_start()` 中登记"待播放开机音"。
- 调度器启动后，合成器线程在**桌面首帧呈现到 LFB 之后**、且 init 进程完成桌面启动项拉起时（或最迟首帧后 1.5 秒），唤醒一个低优先级内核工作线程执行 `audio_play_file(startup_wav)`，不阻塞合成器。
- 若用户在开机音播放期间打开播放器，播放器正常抢占音频管线（当前无混音器，开机音被停止，可接受）。

### 6.3 三种声音方案的开关机行为

| 方案 | 开机 | 关机 | 重启 |
| :--- | :--- | :--- | :--- |
| **音频 WAV（默认）** | 进入桌面后播放 `startup_wav` | 播放 `shutdown_wav` 至结束后断电 | 播放 `shutdown_wav` 后重启 |
| **蜂鸣器** | splash 时刻 `speaker_boot_chord()`（现状） | `speaker_shutdown_chord()`（现状） | `speaker_reboot_chord()`（现状） |
| **静音** | 无 | 无 | 无 |

- **splash 前预读方案**：`settings_init()` 之后新增 `settings_peek_sound_scheme()`，只读 `PIXEL.pse` v3 已提交快照中的 `sound_scheme` 一个字段，splash 据此决定是否鸣响蜂鸣器（不提前执行完整 `settings_load()`）。
- **WAV 方案的兜底**：无音频硬件（`audio_has_hardware() == 0`）、安装器模式、或 WAV 文件缺失 / 解码失败时，在原本播放 WAV 的时刻改用对应蜂鸣器和弦，并记录 `[SOUND] fallback to beeper: <reason>`。

### 6.4 关机流程改造（`kernel/ui_power.c`）

```
sys_shutdown():
  1. g_shutting_down = 1        冻结调度器切回用户态/WM 线程，禁止新磁盘写入与外部抢占声卡
  2. audio_stop()               停止正在播放的音乐/视频音轨
  3. log_disk_flush(); fat_flush_all()   先落盘，保证数据安全
  4. 按方案发声：
     WAV   → 从内存预载缓冲按其记录格式启动播放 shutdown_wav，屏幕显示"正在关机…"
             显式开中断（仅响应硬件 IRQ 供 APIC 定时器驱动 audio_service_dma_irq 续填 DMA），
             循环轮询 audio_poll() / audio_is_playing()==0，超时上限 6 秒，结束后立即 cli
     蜂鸣器 → speaker_shutdown_chord()
     静音   → 跳过
  5. acpi_shutdown()；失败则显示现有 "It is now safe to turn off your computer." 画面
```

- **关机阶段并发隔离**：一旦进入 `sys_shutdown()` / `sys_reboot()` 立即置全局标志 `g_shutting_down = 1`，调度器时钟中断检测到该标志后**不再调度任何 Ring 3 进程或桌面/WM 线程**（也不允许再触发磁盘写操作或 `audio_play_file()` 覆盖关机音），`sti` 等待循环仅保留硬件中断（含 APIC 定时器调用 `audio_service_dma_irq()`）并主动轮询 `audio_poll()` / `audio_is_playing()`，播完或达到 6 秒硬超时后立即 `cli` 再断电/重启。
- **关机音内存预载与非标准 WAV 兼容**：桌面启动后（以及 `THEME_COMMIT` / `THEME_APPLY` 切换声音时）由后台线程通过 `wav_dec` 把 `shutdown_wav` 解码为 PCM 常驻内存（上限 **1.5 MiB**，约 8.9 秒 44.1 kHz 16-bit 立体声；超限则按帧边界截断并做平滑线性淡出），关机时直接从内存喂给音频管线，**落盘后不再访问磁盘**，也避免存储驱动已静默时读文件失败。
  - **格式兼容**：预载时同时记录或统一归一化源格式（处理 48 kHz / 44.1 kHz / 22.05 kHz、单声道/立体声、8/16/24/32-bit 整数或 32-bit 浮点 WAV）——将样本统一转为 16-bit 立体声 PCM 并保留实际采样率（非 44.1 kHz / 48 kHz 族或硬件不支持的采样率在预载阶段重采样至目标采样率），关机播放前通过 `audio_stream_open(rate, 2, 16, 0)` 匹配硬件速率再调用 `audio_feed_raw_pcm()`，避免用户自选非标准 WAV 出现变调或倍速。
  - **预览隔离**：`THEME_PREVIEW_SET` 不覆盖已提交的关机音常驻缓冲，防止预览未保存时发生关机或掉电误播预览音。
- 确认三个调用点（`wm/wm.c:3082`、`kernel/process/pxe.c:660/1430`、`kernel/process/scheduler.c:665`）进入 `sys_shutdown()` 时在置位 `g_shutting_down = 1` 后均可安全进入上述 `sti` 受控等待循环；`sys_reboot()` 同理改造。

### 6.5 系统音效资产（纯代码合成生成）

- `system/sounds/startup.wav`（约 2.5–3.5 秒）与 `system/sounds/shutdown.wav`（约 1.5–2.5 秒），44.1 kHz、16-bit、立体声 PCM WAV，每个 ≤ 700 KiB。
- **纯代码生成**：所有内置开关机音效均由仓库内脚本 `scripts/gen_system_sounds.py`（仅依赖 Python 标准库 `math` / `struct` / `wave`，无第三方音频素材）通过程序化加法合成 + 包络整形 + 简单立体声混响生成，确保许可证 100% 干净且可复现：
  - **开机音 (`startup.wav`)**：清澈明亮的上行大七/加九和弦 + 柔和玻璃铃音泛音 + 渐弱混响尾，呼应 Neko Crystal / Aurora 视觉风格。
  - **关机音 (`shutdown.wav`)**：柔和温暖的下行终止和弦 + 平滑淡出，与开机音形成听觉呼应。
- 生成脚本一并纳入仓库与构建流程（可随时重生成），生成产物作为项目自有资产以 MIT 协议随系统打包；用户也可在主题设置中自行指向任意本地 `.wav` 文件。

---

## 七、Tier 1 / Tier 2 合成器实现

### 7.1 Neko Basic CPU 合成器

1. **脏矩形裁剪合成**：`g_dirty_rects` 合并上限 16；按"背景 → 桌面图标 → Z-Order 窗口（投影 → 客户区 → 玻璃框）→ 顶栏 → 菜单/弹窗/通知"重绘脏区；玻璃框按 §4.4 取样。
2. **纯整数 SWAR 混合**：

   ```c
   static inline uint32_t blend_tint_xrgb8888(uint32_t dst, uint32_t src, uint32_t alpha) {
       uint32_t inv = 255u - alpha;
       uint32_t rb = ((src & 0x00FF00FFu) * alpha + (dst & 0x00FF00FFu) * inv + 0x00800080u);
       uint32_t g  = ((src & 0x0000FF00u) * alpha + (dst & 0x0000FF00u) * inv + 0x00008000u);
       rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
       g  = ((g  + ((g  >> 8) & 0x0000FF00u)) >> 8) & 0x0000FF00u;
       return rb | g;
   }
   ```

   64 位下 2 像素/迭代展开，1280×1024 拖动玻璃窗口单帧 < 3 ms。
3. **16bpp**：32 位中间值计算后打包 RGB565；字体走灰度 AA。
4. **Direct Scanout 保留**：顶层不透明全屏 / 无遮挡视频窗口继续走 `copy_direct_surface_to_lfb()`。

### 7.2 Neko Crystal：DDK / HAL 扩展（`sdk/ddk/include/pdv/ddk.h`）

```c
#define PDV_GFX_CAP_DWM_COMPOSITE  (1U << 0)
#define PDV_GFX_CAP_DWM_BLUR       (1U << 1)
#define PDV_GFX_CAP_DWM_PAGEFLIP   (1U << 2)

typedef uint32_t pdv_gpu_surf_t; /* 0 = 无效句柄 */

typedef struct {
    uint32_t (*get_caps)(void);
    pdv_gpu_surf_t (*surf_create)(int w, int h, uint32_t format);
    void           (*surf_destroy)(pdv_gpu_surf_t surf);
    int            (*surf_upload_rect)(pdv_gpu_surf_t surf, int dx, int dy,
                                       const void* src_pixels, int src_pitch,
                                       int w, int h);
    int  (*frame_begin)(void);
    void (*draw_quad_solid)(int x, int y, int w, int h, uint32_t argb);
    void (*draw_quad_tex)(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                          int dx, int dy, int dw, int dh,
                          uint32_t tint_argb, uint32_t flags);
    void (*draw_crystal_glass)(int x, int y, int w, int h,
                               int corner_radius, uint32_t tint_argb,
                               uint8_t blur_radius, uint8_t highlight_alpha);
    int  (*frame_present)(int wait_vblank);
    int  (*has_faulted)(void); /* 非 0 → 热降级至 Neko Basic 并通知 */
} pdv_dwm_ops_t;
```

### 7.3 NV43 VRAM 布局（1280×1024×32bpp，64B 对齐线性）

| 区域 | 偏移 | 大小 | 用途 |
| :--- | :--- | :--- | :--- |
| Front Scanout FB | `0x00000000` | 5.0 MiB | CRTC 当前扫描帧 |
| Back Render Target | 紧接 Front | 5.0 MiB | 当前帧合成目标 |
| Blur Ping-Pong A / B | 紧接 Back | 各 ~1.25 MiB | 1/2×1/2 降采样与分离模糊 |
| Shader & UI Atlas | 固定小池 | 1.0 MiB | FP30 微码 + 圆角遮罩 / 阴影 / 按钮图集 / 高光纹理 |
| Wallpaper Surface | 动态堆 | ≤ 9.2 MiB | 壁纸纹理 |
| Dynamic Surface Heap | 剩余至 `work_off` | ~100 MiB | 最多 32 个窗口重定向表面 |
| Work Area + RAMIN | 显存末尾（现有） | `NV43_WORK_BYTES` + 1 MiB | scratch / HW Cursor / Pushbuffer / PRAMIN |

### 7.4 NV40_3D（Class `0x4097`）管线

1. **对象注册**：`NV43_HANDLE_3D = 0x80000020U`、实例 `0x1210U`、Class Word `0x02084097U`、子通道 `NV43_SUB_3D = 7U`；DMA 绑定 `NV43_DMA_VRAM_INST`；关闭深度/模板/剔除。纯洁净室编程，仅参考 Envytools 等公开文档。
2. **线性 NPOT 纹理**：`A8R8G8B8_RECT` + LN + PITCH，CPU WC 直接拷贝，硬件双线性过滤。
3. **四个预汇编 FP30 着色器**：`fp_solid`、`fp_tex_tint`、`fp_blur_separable`（5-tap 等效 9-tap）、`fp_crystal_glass`：

   $$\text{RGB}_{\text{out}} = \text{lerp}(\text{blur}, \text{tint}_{rgb}, \text{tint}_a) + \text{highlight} \cdot \text{hl}_a, \qquad \text{A}_{\text{out}} = \text{corner\_mask}$$

4. **单帧流水线**：

   ```
   1. 增量上传 present_dirty 窗口脏矩形
   2. Back RT ← 壁纸 / 纯色 + 桌面图标
   3. Z-Order 自底向上：投影 → 客户区 → 玻璃框
      (Downsample → Blur H → Blur V → fp_crystal_glass，仅覆盖玻璃区) → 按钮 + 标题文字
   4. 顶栏与下拉菜单：同样实时模糊合成
   5. VBlank 原子写 NV_CRTC_START_REG 翻页
   ```

5. **自检与故障隔离**：离屏渲染 + CPU 回读校验通过才上报 `PDV_GFX_CAP_DWM_BLUR`；运行期 PFIFO/PGRAPH 异常 → `nv43_3d_fault()`，保留 2D / Scanout / 光标，WM 下一帧降级至 Basic（立即补算壁纸模糊缓存）并弹出通知。

### 7.5 VMware SVGA II 与 VMware SVGA 3D 的精确区分及 3D 加速后端（`drivers/pdv/vmwgfx/`）

VMware 虚拟机无论是否启用 3D 加速，PCI 设备号均为 `0x15AD:0x0405`；QEMU `-vga vmware` 与 VirtualBox（未开 3D）也复用同一 PCI ID。因此**禁止按 PCI ID 一概称作 SVGA II 或假设支持 3D**，必须按硬件能力与自检结果严格分级：

#### 1. SVGA II 与 SVGA 3D 区分规则

| 判定条件 | 识别名称（`vmware_svga_get_name()`） | DWM 能力上报 | 运行层级 |
| :--- | :--- | :--- | :--- |
| 无 `SVGA_CAP_3D`、或 FIFO 未就绪、或 `3D_HWVERSION` < `SVGA3D_HWVERSION_WS65_B1`（无 SM2.0+ 可编程着色器） | **`VMware SVGA II`**（Fusion 环境下标注 `(Fusion)`） | `0`（仅 2D FIFO / WC 帧缓冲） | Tier 1（Neko Basic） |
| 具备 `SVGA_CAP_3D` + FIFO 就绪 + `3D_HWVERSION >= WS65_B1`（优先读取 `SVGA_FIFO_3D_HWVERSION_REVISED` / `SVGA_FIFO_3D_HWVERSION`）+ 离屏 3D 自检 **PASS** | **`VMware SVGA 3D`**（GBObjects 模式下可附加 `(GBObjects)` / `(Fusion)`） | `PDV_GFX_CAP_DWM_COMPOSITE \| PDV_GFX_CAP_DWM_BLUR \| PDV_GFX_CAP_DWM_PAGEFLIP` | Tier 2（Neko Crystal） |
| 具备 `SVGA_CAP_3D` 但 3D 自检失败或运行中 FIFO 超时故障 | **`VMware SVGA II (3D Fallback)`** | 清零，保留 2D/STDU 显示正常 | 热降级至 Tier 1 并通知 |

- 同步修正 `vmwgfx.c` 中 `g_name` 与 `g_status`：`sysinfo`、控制面板"显卡信息"与 Crystal 不可用提示框均能准确显示当前是 `VMware SVGA II` 还是 `VMware SVGA 3D`。
- 协议合规：所有 SVGA3D 寄存器、FIFO 命令与结构体定义均采用 VMware 公开的 **MIT 许可** SVGA3D 硬件规范（洁净室实现，严禁引入 GPL 代码）。

#### 2. SVGA 3D `pdv_dwm_ops_t` 加速实现（`drivers/pdv/vmwgfx/svga3d.inc`）

复用与 NV43 完全相同的 `pdv_dwm_ops_t` 接口，同时兼容 **Legacy SVGA3D（GMR2 + `SVGA_3D_CMD_*`）** 与 **GBObjects 模式（`SVGA_CAP_GBOBJECTS` + MOB + STDU，驱动现有已初始化 OTable/STDU 框架）**：

1. **离屏表面管理**：
   - `surf_create()` / `surf_destroy()`：为 Back RT、1/2 分辨率 Blur Ping-Pong A/B、壁纸、UI 图集及最多 32 个窗口分配 `SVGA3D_X8R8G8B8` / `SVGA3D_A8R8G8B8` 表面（Legacy 走 `SVGA_3D_CMD_SURFACE_DEFINE`，GBObjects 走 `SVGA_3D_CMD_DEFINE_GB_SURFACE` + `BIND_GB_SURFACE`）。
   - `surf_upload_rect()`：仅将窗口 `present_dirty` 脏矩形通过 GMR2 `SVGA_3D_CMD_SURFACE_DMA`（`SVGA3D_WRITE_HOST_VRAM`）或 GBObjects MOB `UPDATE_GB_IMAGE` 增量上传至宿主机 GPU，避免整帧拷贝。
2. **四个预汇编 DX9 Pixel Shader 2.0/3.0 微码（`drivers/pdv/vmwgfx/svga3d_shaders.h`）**：
   - 通过 `SVGA_3D_CMD_SHADER_DEFINE`（`SVGA3D_SHADERTYPE_PS`）在初始化时一次性加载 4 个极简常量 `uint32_t[]` 字节码着色器（共 < 2 KiB，内核零着色器编译器）：
     - `ps_solid`（纯色填充）
     - `ps_tex_tint`（线性纹理采样 + 着色）
     - `ps_blur_separable`（5-tap 双线性等效 9-tap 分离高斯模糊，支持水平/垂直 Uniform 切换）
     - `ps_crystal_glass`（模糊背板 + 玻璃着色 + 竖向晶体高光 + 圆角遮罩）
   - 配合一个直通 Vertex Shader（`SVGA3D_SHADERTYPE_VS`）与动态顶点缓冲提交屏幕空间四边形。
3. **无撕裂呈现与同步**：
   - 帧末在 Legacy 路径执行 `SVGA_3D_CMD_PRESENT`（或 `BLIT_SURFACE_TO_SCREEN`），在 GBObjects/STDU 路径执行 `SVGA_3D_CMD_UPDATE_GB_SCREENTARGET`；插入 FIFO Fence（`SVGA_FIFO_FENCE`）并有界等待上一帧完成，确保 60 FPS 无撕裂且不堆积命令队列。
4. **严格的 3D 自检与故障隔离**：
   - `svga3d_selftest()` 在离屏 32×32 RT 上依次执行：纯色清屏 → 纹理贴图 → 1 次模糊 Pass → `SURFACE_DMA`（`READ_HOST_VRAM`）/ `READBACK_GB_IMAGE` 读回像素校验。
   - 校验通过后才上报 `PDV_GFX_CAP_DWM_BLUR` 并将设备名升级为 `VMware SVGA 3D`；任何 FIFO 超时或校验失败均执行 `svga3d_fault()`，安全回退为 `VMware SVGA II` 2D 模式并触发 WM 热降级至 Neko Basic。

---

## 八、默认壁纸 Neko Aurora（已完成，可直接使用）

> **状态：已完成**。默认壁纸已生成并处理完毕，存放于 [`system/wallpapers/neko_aurora.png`](system/wallpapers/neko_aurora.png)，执行阶段**无需重新生成**，直接纳入 ISO 打包并在内置主题中引用即可。

### 8.1 资产信息

| 项 | 状态 / 规格 |
| :--- | :--- |
| 当前状态 | **已完成，可直接使用**（无需再次生成） |
| 路径 | `system/wallpapers/neko_aurora.png`，纳入 ISO 打包 |
| 分辨率 | **1920×1200**（16:10），由 2560×1600 原图对称微量裁切（去顶部细边至 2400×1500）后 Lanczos 缩放至精确尺寸 |
| 格式与体积 | **PNG**，24-bit RGB，无 Alpha、无 EXIF，约 **2.18 MiB**（满足 ≤ 4 MiB 要求） |
| 色调 | **淡粉 + 淡蓝为主**，明亮柔和，保证深色顶栏/标题文字可读 |
| 纹理区分 | 借鉴 Vista 极光的流动光带气质，**不复刻**其绿色/蓝绿色、深色背景与竖直光丝纹理 |

### 8.2 主提示词（存档参考）

```text
A wide 16:10 desktop wallpaper, 1920x1200, abstract digital aurora artwork.
Soft flowing ribbons of light sweeping diagonally from the lower left to the upper right,
rendered as smooth translucent silk-like veils and gentle crystalline light folds,
in a pastel palette dominated by pale sakura pink (#F6C6D8), baby blue (#BFD9F5)
and lavender mist (#DCD3F2), blending into a bright pearl-white and very light
sky-blue background.
Subtle fine prismatic shimmer along the ribbon edges, tiny scattered soft bokeh
sparkles like frost glitter, a faint glassy refraction feel, dreamy and airy.
Light comes from the upper left; the top 10% of the image stays calm and bright
with low detail so a translucent menu bar remains readable; the center has the
most luminous convergence of pink and blue light; the lower right fades into
soft gradient haze.
Clean, elegant, modern operating system default wallpaper, ultra smooth gradients,
no banding, extremely high detail, sharp focus where light folds overlap.
No text, no logos, no watermark, no characters, no animals, no landscape, no horizon,
no stars field, no hard geometric shapes.
```

### 8.3 负面约束

```text
Windows Vista aurora, green aurora, teal aurora, dark navy or black background,
vertical light streaks, northern lights over mountains, night sky, high contrast,
neon saturation, harsh lines, noise, grain, JPEG artifacts, color banding,
text, watermark, signature, frame, border, people, cat
```

### 8.4 评审要点

- 构图：左下 → 右上斜向丝绸光带，明亮珍珠白 / 极浅天蓝底，区别于 Vista 的竖向光丝 + 深色底。
- 纹理：丝绸褶皱 + 晶体折射 + 细碎霜状光点，呼应 Neko Crystal。
- 可用性：顶部 10% 低细节高亮度；Basic 下离线模糊后顶栏/标题栏应为柔和粉蓝渐变、无色带（必要时加 1 LSB 有序抖动）。

---

## 九、署名与许可证清理

| 位置 | 现状 | 修改后 |
| :--- | :--- | :--- |
| `LICENSE` | `Copyright (c) 2026 harry33333333 / Pixel Neko OS Contributors` | `Copyright (c) 2026 Virtual_Desktop`（MIT 正文不变） |
| `apps/about/about.c` | 第 58 行：`(C) 2026 Tairitsu_tty / XNZM` | **第一层主界面**：`Author: Virtual_Desktop` + 下一行 `Released under the MIT License`（中文界面：`作者：Virtual_Desktop` / `基于 MIT 许可证发布`）；**不展示**游戏作者或第三方详情。<br>**第二层入口**：窗口底部左侧新增独立按钮 **「鸣谢…」**（英文：**`Credits...`**，与右侧「确定 / OK」并列；不使用"法律声明"字样），点击后切换/弹出二级页面展示贡献者与开源致谢（见下方说明）。 |
| `kernel/splash.c:579` | `(C) 2026 Tairitsu_tty / XNZM` | `Virtual_Desktop · MIT License` |
| `apps/cmd/cmd.c:1051-1052` | `(C) Pixel Neko OS Project.` | `MIT License · Virtual_Desktop.` |
| `.pth` 内置主题 | — | `author=Virtual_Desktop` |
| `README.md` | 作者 / 版权相关描述 | 作者仅列 Virtual_Desktop，并注明 MIT |

说明：

- **`LICENSE` 中保留一行 `Copyright (c)`**：这一行是 MIT 许可证本身的组成部分（指明由谁授予许可），不是"版权所有、保留一切权利"的声明；删掉它反而会让许可证文本不完整。系统界面、启动画面、终端横幅中的版权字样全部去除，改为作者署名 + MIT 声明。
- **「关于本机」第二层「鸣谢 / Credits」页面内容**：
  - 入口位于「关于本机」底部左侧的 **「鸣谢…」/ `Credits...`** 按钮（不显示在第一层文字中，按钮文案不使用"法律声明"字样），点击后进入二级视图/子窗口（带「返回 / Back」或「关闭 / Close」按钮），分区列出：
    1. **系统与工具链**：`Virtual_Desktop`（Pixel Neko OS 内核、桌面环境、SDK 与 PXE 工具链）。
    2. **内置游戏贡献**：`Tairitsu_tty`（基于 Pixel Neko OS 工具链开发的内置游戏：`2048`、飞行棋 `aerochess`、五子棋 `gomoku`、扫雷 `minesweeper`、黑白棋 `othello`、纸牌接龙 `solitaire` 等）。
    3. **第三方开源组件**：FreeType、picolibc、mimalloc、libcpuid、Limine 等（完整许可文本见 `docs/THIRD_PARTY_NOTICES.md`）。
- **第三方版权声明必须保留**：libcpuid（`apps/cpuz/`，含 `cpuz.c` 中的致谢输出）、Limine、picolibc（`sdk/libc/`）、FreeType、mimalloc 等上游文件头与 `docs/THIRD_PARTY_NOTICES.md` 中的版权行由各自 MIT/BSD/FTL 许可证强制要求保留，不在清理范围内。
- 执行时全仓搜索 `Tairitsu`、`XNZM`、`harry33333333`、`(C)`、`Copyright`、`版权` 复核：第一层系统界面、启动画面、终端横幅与许可证文件仅保留 `Virtual_Desktop` 与第三方必需声明；`Tairitsu_tty` 仅保留在「关于本机」第二层「鸣谢 / Credits」的内置游戏贡献条目中。

---

## 十、分阶段实施路线图与验收标准

> Phase 1（TrueType ClearType 字体引擎）已于 `v26A420a/b` 完成，以下阶段编号沿用；全部完成后统一发布 `v26A450a`。

| 阶段 | 核心目标 | 关键文件 | 验收标准（QEMU + VMware SVGA 3D + 6600LE 实机） |
| :--- | :--- | :--- | :--- |
| **Phase 2**<br>署名清理 + 度量抽象 + 桌面背景 | 第九节署名清理与「关于本机」二级「鸣谢 / Credits」入口；抽出 `wm_theme_metrics_t` 消除几何魔数；删除点阵图案、新增纯色；`PIXEL.pse` v3 骨架；直接接入已完成的 Neko Aurora 默认壁纸。 | `LICENSE`、`apps/about/about.c`、`kernel/splash.c`、`apps/cmd/cmd.c`、`include/wm_theme.h`、`wm/theme.c`、`wm/wm.c`、`wm/wallpaper.c`、`kernel/ui_settings.c`、`sdk/include/pxe/abi.h`、`system/wallpapers/neko_aurora.png` | 1. Classic 像素级还原现有界面（无壁纸为灰色纯色），交互无回归。<br>2. 旧应用调用 `pxe_desktop_set_pattern()` 不崩溃。<br>3. 全仓复核第一层署名仅剩 Virtual_Desktop 与第三方声明；「关于本机」点击「鸣谢…」可查看 `Tairitsu_tty` 内置游戏贡献与开源致谢。 |
| **Phase 3**<br>Tier 1 — Neko Basic | 透明玻璃顶栏（24px）与标题栏（23px）、玻璃按钮重绘、Win8 式透明取样（§4.4）、离线模糊缓存、玻璃脏区传播与遮挡剔除修正、`libpxe` 现代控件。 | `wm/theme_neko.c`、`wm/theme_assets.c`、`wm/compositor_cpu.c`、`wm/wallpaper.c`、`wm/wm.c`、`sdk/libpxe/gfx.c` | 1. 默认进入 Neko Basic。<br>2. 标题栏在壁纸上方呈模糊着色，在其他窗口上方真实透出下层窗口（无模糊）。<br>3. 1280×1024 拖动 ≥ 60 FPS 无闪烁；下层窗口刷新时上层玻璃同步更新。 |
| **Phase 4**<br>主题体系 + 个性化页 + 系统声音 | `.pth` 解析/序列化；`SYS_THEME_CTL` 预览/提交/还原与进程退出兜底；`scripts/test_kernel_abi.c` 锁定 `pxe_theme_desc_t` 布局；主题目录扫描、内置主题自恢复与只读介质（LiveCD/ISO9660）守卫；个性化页全部交互（§5.6）；`pth=cpanel.pxe` 双击应用；旧配置迁移；`sys_sound.c` 开机音（进入桌面后）、关机/重启音（`g_shutting_down` 隔离 + 预载多格式兼容 PCM）、蜂鸣器/静音方案；`gen_system_sounds.py` 与两个 WAV。 | `sdk/libpxe/theme.c`、`sdk/include/pxe/abi.h`、`scripts/test_kernel_abi.c`、`arch/x86_64/syscall.c`、`wm/theme.c`、`kernel/ui_settings.c`、`kernel/sys_sound.c`、`kernel/ui_power.c`、`kernel/process/scheduler.c`、`kernel/splash.c`、`kernel/ui_compat.c`、`apps/cpanel/cpanel_theme.c`、`apps/cpanel/cpanel.c`、`apps/files/files.c`、`system/assoc.ini`、`system/themes/*.pth`、`system/sounds/*.wav`、`scripts/gen_system_sounds.py` | 1. 三个内置主题可切换并持久化；修改后另存为含 48 个中文字符的 `.pth` 不截断并正常出现在列表中；`test_kernel_abi` 通过。<br>2. 有未保存修改时关闭控制面板/切页/选其他主题均被拦截；选择放弃后外观完全还原；任务管理器强杀控制面板后外观自动还原；预览未保存时关机仍播已提交关机音。<br>3. Files 双击带空格/中文括号的 `.pth` 立即应用；ISO9660 LiveCD 启动无写盘报错。<br>4. 选择 Crystal 在 QEMU 上以 Basic 显示并弹出提示。<br>5. 开机进入桌面后播放 WAV；关机在 `g_shutting_down` 隔离下播完 WAV（含 48 kHz / 单声道 / 8-bit 自定义 WAV）再断电；蜂鸣器方案保持原时机；无声卡时自动回退蜂鸣器。<br>6. v2 无壁纸旧配置升级后显示灰色纯色。 |
| **Phase 5**<br>DDK DWM 接口 + NV43 / VMware SVGA 3D 基础管线 | `pdv_dwm_ops_t`；**NV43**：VRAM 表面分配器、`NV40_3D` 初始化、线性 NPOT 纹理、VBlank 翻页与 3D 自检；**VMware SVGA 3D**：严格区分 SVGA II / SVGA 3D 设备名与能力、实现 SVGA3D 离屏表面/脏矩形 DMA 上传/Fence 呈现与 3D 回读自检。 | `sdk/ddk/include/pdv/ddk.h`、`drivers/video/gfx_accel.c`、`drivers/pdv/nvg7x/nvg7x.c`、`drivers/pdv/nvg7x/nv43_3d.inc`、`drivers/pdv/vmwgfx/vmwgfx.c`、`drivers/pdv/vmwgfx/svga3d.inc` | 1. 6600LE 日志 `[NV43] 3D DWM self-test PASS`；VMware 启用 3D 时上报 `VMware SVGA 3D` 且 `[SVGA3D] self-test PASS`，关闭 3D 或 QEMU `-vga vmware` 时上报 `VMware SVGA II` 且自动走 Tier 1。<br>2. 两种 GPU 均能纯 GPU 纹理合成无撕裂渲染桌面与所有窗口。<br>3. 注入 3D 超时故障，均能无感降级至 Neko Basic 并弹出通知。 |
| **Phase 6**<br>Tier 2 — Neko Crystal（NV43 + SVGA 3D） | NV40 FP30 与 SVGA3D PS 2.0/3.0 两套预汇编分离高斯模糊 + `crystal_glass` 着色器；实时模糊玻璃框/顶栏/菜单；圆角遮罩、投影、晶体高光。 | `drivers/pdv/nvg7x/nv43_shaders.h`、`drivers/pdv/nvg7x/nv43_3d.inc`、`drivers/pdv/vmwgfx/svga3d_shaders.h`、`drivers/pdv/vmwgfx/svga3d.inc`、`wm/compositor_gpu.c`、`wm/theme_neko.c` | 1. **6600LE 实机**与 **VMware SVGA 3D 虚拟机**上拖动窗口经过其他窗口 / `vplayer` 时均呈 60 FPS 实时动态模糊。<br>2. Basic ↔ Crystal 切换客户区坐标与命中区零变化。 |
| **Phase 7**<br>打磨与发布 `v26A450a` | 窗口开合 / 按钮悬停动画；全链路切换、分辨率热切换、Direct Scanout 进出、长时间烤机测试；版本号与文档。 | `Makefile`（`PIXEL_NEKO_BUILD_NUMBER ?= 450`、`PIXEL_NEKO_BUILD_SUFFIX ?= a`）、`include/version.h`（生成）、`scripts/build_number.txt`、`README.md`、`docs/THIRD_PARTY_NOTICES.md` | 1. 系统内显示版本 `26A450a`。<br>2. 无 VRAM / PMM 泄漏、无 PGRAPH 挂起。<br>3. 全仓不再出现旧主题名。 |

---

## 十一、关键风险与防御策略

1. **几何魔数遗漏**：*策略*：Phase 2 先用 Classic 度量替换全部常量并截图比对零差异，再引入 Neko 度量。
2. **Win8 式真实透明的合成开销**：玻璃框下方任意变化都需重绘玻璃。*策略*：玻璃区面积小（标题栏 + 2px 边框），span 切分结果缓存；视频窗口位于玻璃框下方时限制玻璃重绘频率 ≤ 视频帧率。
3. **主题会话残留**：*策略*：预览值永不写盘；进程退出钩子自动还原；同一时刻仅允许一个会话。
4. **`.pth` 恶意或损坏输入**：*策略*：文件 ≤ 16 KiB、逐行长度上限、路径长度与字符校验在 libpxe 完成；内核再次校验 `pxe_theme_desc_t` 的 `size/version`、枚举范围与字符串终止符。
5. **关机音阻塞与并发竞态**：*策略*：进入 `sys_shutdown()` / `sys_reboot()` 立即置 `g_shutting_down = 1` 禁止切回用户态与 WM 线程，仅保留硬件 IRQ 续填 DMA；6 秒硬超时；关机音按源格式预载/归一化进内存（预览会话不覆盖），落盘后不访问磁盘；声卡异常时立即改用蜂鸣器。
6. **只读介质（ISO9660 LiveCD / 安装器）写盘失败**：*策略*：内置主题自恢复、旧配置迁移与控制面板保存操作均先检测 `settings_get_boot_mode()` 与卷只读标记，只读介质直接走内存内置副本。
7. **默认壁纸内存**：1920×1200 解码 9.2 MiB + 模糊缓存。*策略*：屏幕更小时仅保留按屏幕分辨率预缩放的副本；PMM 不足时跳过模糊缓存。
8. **浅色壁纸可读性**：*策略*：着色最低 35%，覆盖窗口区域 ≥ 70%；文字深色 + 白色柔光。
9. **NV43 / VMware SVGA 3D 硬件与版本差异**：*策略*：两套后端均坚持"离屏回读自检通过才宣称能力"；NV43 监控 `PFIFO/PGRAPH` 中断与超时，VMware 兼容 Legacy SVGA3D 与 GBObjects 两种路径并严格校验 `3D_HWVERSION` 与 FIFO Fence 超时，任一异常即热降级至 Neko Basic。
10. **老应用兼容**：*策略*：ABI 只追加；`PAL8` / `RGB565` 合成时转换；全屏应用绕过玻璃合成。
