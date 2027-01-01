# Pixel Neko OS 显卡 / 声卡 / 网卡 `*.pdv` 驱动开发指南（PDV v1.0 / `v26A475a`）

在当前 `beta` / `main` 分支（**`v26A475a`**）中，Pixel Neko OS 采用**原生自包含可加载驱动体系（`*.pdv`, Pixel Driver v1.0）**。所有可插拔硬件驱动（显卡、音频、磁盘控制器、网络等）均以独立模块封装，并在内核启动阶段或运行时按硬件匹配表动态重定位加载。

本文档重点说明 Pixel Neko OS 的 PDV 驱动架构，包括：
1. **显卡 `*.pdv` 规范**：EDID/GOP/VBE 动态分辨率、色深（`8/16/24/32-bit`）、真实显存（VRAM）精确探测（含 `16–32 MB` 显存支持 `1920x1080@32-bit` 的单缓冲计算说明、VMware SVGA II `SVGA_REG_MEMORY_SIZE` / SVGA3D Screen Target `STDU` 与 2D `BAR1` 阈值修正）与软件 LFB 的 `8/16-bit` 回退规范；
2. **声卡 `*.pdv` 规范**：`PDV_CLASS_AUDIO` / `pdv_audio_driver_t` 接口契约、`64 KB` 双半区 DMA 环形缓冲、PCI IRQ 中断续传（`pci_register_irq` + `audio_handle_dma_half_irq`）、暂停/恢复时序同步与无卡顿轮询约束。
3. **GPU DWM 合成后端（v26A450a+）**：`pdv_display_driver_t.get_dwm_ops` 返回的 `pdv_dwm_ops_t`（表面管理、四边形绘制、实时 Crystal 玻璃/模糊、帧呈现）——Neko Crystal Tier 2 GPU 合成器的驱动侧契约，详见 §2.4；
4. **网络（`PDV_CLASS_NETWORK`，v26A452a+）**：`pdv_netif_t` / `pdv_wifi_dev_t` 注册契约，详见 §5.5。

---

## 一、 核心架构与规范（`v26A475a`）

### 1.1 `*.pdv` 打包与按需自动加载（`PDEVICE\`）

- **二进制封装（`PDV1`）**：由 [scripts/mkpdv.py](../scripts/mkpdv.py) 根据声明式清单（`*.pdi`）与可重定位 ELF64 目标文件（`ET_REL`）封装生成，格式定义见 [sdk/ddk/include/pdv/format.h](../sdk/ddk/include/pdv/format.h)：
  - 128 字节 `pdv_header_t`（魔数 `"PDV1"`、`format_version = 0x0100U`、`min_ddk_version = 0x0100U`、`driver_class`、`flags`、IEEE 802.3 CRC32 校验）。
  - 若干条 16 字节 `pdv_match_rule_t` 匹配规则（支持 `PDV_MATCH_PCI_ID`、`PDV_MATCH_PCI_SUBSYS`、`PDV_MATCH_PCI_CLASS`、`PDV_MATCH_PCI_VEN_CLASS`、`PDV_MATCH_ISA_PNP`、`PDV_MATCH_ANY`）。
  - 按 4096 字节页对齐嵌入的 `ELF64 ET_REL` 载荷。
- **部署路径**：
  - Live CD：`<CD>:\PDEVICE\*.pdv`
  - 已安装系统：`<SYS>:\PDEVICE\*.pdv`
- **加载流程与幂等去重**：内核在 [kernel/pdv.c](../kernel/pdv.c) 中扫描 PCI 设备并匹配 `PDEVICE\` 下的 `.pdv` 文件，校验 CRC32 与 `ddk_version` 后将其动态重定位映射到高半区内核地址空间执行 `pdv_driver_entry()`；进入桌面后亦可通过 **系统信息（`sysinfo.pxe`）** 手动加载 `.pdv` 或重新扫描 `PDEVICE\` 目录。自 `v26A222a` 起，内核加载器按模块名与基文件名自动跳过已激活模块，显示/音频与通用驱动注册表亦按驱动名去重，多次执行 **Rescan `PDEVICE\`** 不会产生重复条目。

### 1.2 DDK 隔离原则（`pdv_kernel_api_t`）

- `.pdv` 模块编译为 freestanding ELF64 可重定位对象（`-mcmodel=kernel -mno-red-zone -mgeneral-regs-only -fno-omit-frame-pointer -fno-pie -fno-pic`），**严禁直接引用或链接内核私有全局变量与未导出符号**。自 `v26A475a` 起强制保留帧指针（`-fno-omit-frame-pointer`），以便内核崩溃诊断屏可安全回溯 `.pdv` 内部调用栈；显卡驱动还可在 `pdv_display_driver_t` 表尾实现可选无锁回调 `void (*panic_restore_scanout)(void)`，用于在 3D 加速开启时触发 Kernel Panic 后紧急恢复线性帧缓冲扫描输出（参考 `nvg7x` 与 `vmwgfx` 实现）。
- 与内核的全部交互必须通过入口函数收到的 `const pdv_kernel_api_t* kapi`（定义于 [sdk/ddk/include/pdv/ddk.h](../sdk/ddk/include/pdv/ddk.h)，内核装配表位于 [kernel/pdv.c](../kernel/pdv.c)）完成：
  - **日志与内存**：`log_printf`、`kzalloc`、`kfree`、`dma_alloc`、`dma_free`、`dma_sync_for_cpu`、`dma_sync_for_device`、`isadma_*`
  - **MMIO 与端口 I/O**：`mmio_map_uc`、`mmio_map_wc`、`inb`/`outb`、`inw`/`outw`、`inl`/`outl`（以及 DDK 内联函数 `pdv_mmio_read8/16/32`、`pdv_mmio_write8/16/32`、`pdv_outb/inb/outw/inw/outl/inl`）
  - **PCI 总线与中断**：`pci_get_device_count`、`pci_get_device`、`pci_find_by_id`、`pci_find_class`、`pci_config_read`、`pci_config_write`、`pci_enable_io`、`pci_enable_memory`、`pci_enable_bus_master`、`pci_get_bar_size`、`pci_get_bar_address`、`pci_find_capability`、`pci_register_irq`
  - **时序与定时器**：`sleep_ms`、`delay_ms`、`timer_get_ticks`、`boot_screen_tick`
  - **帧缓冲与子系统注册**：`fb_get_surface`、`fb_set_surface`、`fb_get_desktop_mode`、`fb_get_lfb`、`fb_flush`、`display_get_mode_count`、`display_get_mode`、`display_get_mode_timing`、`display_has_edid`、`display_get_mode_source`、`register_display_driver`、`register_audio_driver`、`audio_set_probe_status`、`audio_handle_dma_half_irq`、`block_register`、`block_unregister`、`block_set_capacity`、`register_driver_descriptor`
  - 注：`fb_apply_ati_cap` 仅作历史 ABI 兼容保留（内核现为空实现），显卡显存容量与分辨率裁决已完全交由显卡驱动本身负责。
  - **追加的能力接口**（均在 `pdv_kernel_api_t` 表尾，只增不重排）：`display_get_mode_timing_ex`、`monotonic_ns`；网络 `register_netif`、`unregister_netif`、`net_receive`、`wifi_register_device`、`wifi_unregister_device`、`wifi_receive`（见 §5.5）。
  - DDK 版本常量仍为 `PDV_DDK_VERSION_1_0 (0x0100)`；判断新成员是否存在请以**同一仓库当前 `ddk.h`**为准（成员只在尾部追加）。

### 1.3 显示模式、色深、显存与回退强制规范

自 **`v26A220a`** 起，**分辨率列表与色深支持不再硬编码于内核（`gfx_accel.c`）或应用（`cpanel.pxe`）中，而由激活的显卡驱动 `pdv_display_driver_t` 动态提供**。所有显卡驱动与图形消费者均须遵守以下约束：

| 规则维度 | 规范要求 |
| :--- | :--- |
| **最低分辨率** | 严格从 **`640x480`** 起步（`PDV_DISPLAY_MIN_WIDTH = 640`, `PDV_DISPLAY_MIN_HEIGHT = 480`）。`320x200` 及所有低于 `640x480` 的模式已彻底废弃。 |
| **最高分辨率** | **不以 Limine 启动扫描输出尺寸作为上限**。驱动必须读取 `display_get_mode_count()` / `display_get_mode()` 提供的 EDID 或 GOP/VBE 模式目录，再结合芯片能力和真实显存裁剪；物理显示器未声明且固件未提供的模式不得上报。 |
| **允许色深** | **仅限 `8`、`16`、`24`、`32` 位色**（对应掩码 `PDV_BPP_MASK_8`、`PDV_BPP_MASK_16`、`PDV_BPP_MASK_24`、`PDV_BPP_MASK_32`，标准组合掩码 `PDV_BPP_MASK_ALL_STD`）。**不得**暴露或接受 `15`-bit 模式。 |
| **无有效驱动回退** | 若无任何 `.pdv` 显卡驱动激活（如 `nopdv=1` 或未知显卡），内核使用同一 EDID/GOP/VBE 模式目录，并限制为软件 LFB 支持的 `8/16-bit`；若 EDID 和固件模式表都不可用，才退回保守的 `800x600` / `1024x768`。 |
| **显存容量校验** | 显卡驱动必须真实、准确探测物理/虚拟 VRAM 与 PCI Aperture 尺寸，`can_set_mode()` / `supports_bpp()` / `get_mode()` 必须对超出可用显存的模式返回拒绝，严禁让超出显存的分辨率/色深组合通过探测。 |

---

## 二、 显示驱动核心接口（`pdv_display_driver_t`）

定义位于 [sdk/ddk/include/pdv/ddk.h](../sdk/ddk/include/pdv/ddk.h)：

### 2.1 模式描述与辅助定义

```c
#define PDV_DISPLAY_MIN_WIDTH   640
#define PDV_DISPLAY_MIN_HEIGHT  480
#define PDV_FALLBACK_MAX_WIDTH  1024
#define PDV_FALLBACK_MAX_HEIGHT 768
#define PDV_FALLBACK_MAX_BPP    16

#define PDV_BPP_MASK_8          (1u << 0)
#define PDV_BPP_MASK_16         (1u << 1)
#define PDV_BPP_MASK_24         (1u << 2)
#define PDV_BPP_MASK_32         (1u << 3)
#define PDV_BPP_MASK_ALL_STD    (PDV_BPP_MASK_8 | PDV_BPP_MASK_16 | PDV_BPP_MASK_24 | PDV_BPP_MASK_32)

static inline uint8_t pdv_bpp_to_mask(int bpp);

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t  bpp_mask;   /* PDV_BPP_MASK_* 的按位或，限定该分辨率允许的色深 */
    uint8_t  preferred;  /* 1 表示当前硬件/引导原生或首选模式 */
    uint16_t refresh_hz; /* 0 = legacy default 60 Hz */
} pdv_display_mode_t;
```

高刷新率模式还需要完整时序：`pdv_display_timing_t { h_display, h_total, h_sync_start, h_sync_end,
v_display, v_total, v_sync_start, v_sync_end, pixel_clock_khz, refresh_hz, h_sync_positive,
v_sync_positive, flags, reserved[3] }`。引导固件的模式目录可通过 `kapi->display_get_mode_count()`
/ `display_get_mode()` / `display_get_mode_timing()` / `display_get_mode_timing_ex()` 查询（详见 `ddk.h`）。

### 2.2 `pdv_display_driver_t` 回调表

```c
typedef struct {
    const char*    name;
    int            priority;             /* 优先级（如 90~100；多驱动匹配时取高者） */
    int            requires_hw_mode_set; /* 1=驱动可编程切换硬件时序; 0=仅接管引导帧缓冲 LFB */
    int            (*probe)(void);
    int            (*start)(void);
    void           (*stop)(void);
    const char*    (*get_name)(void);
    const char*    (*get_status)(void);
    int            (*is_active)(void);
    int            (*is_2d_active)(void);
    unsigned int   (*get_vram_size)(void);
    int            (*can_set_mode)(int w, int h, int bpp);
    int            (*supports_bpp)(int w, int h, int bpp);
    int            (*set_mode)(int w, int h, int bpp);
    void           (*fill_rect)(int x, int y, int w, int h, unsigned int color);
    void           (*screen_blt)(int sx, int sy, int dx, int dy, int w, int h);
    void           (*present_rect)(int x, int y, int w, int h);
    void           (*sync)(void);
    int            (*has_hw_cursor)(void);
    int            (*set_cursor)(int x, int y, int visible);

    /* v26A220a 新增：动态显示能力枚举（不实现时由内核按 fallback/合成逻辑兜底，但强烈建议实现） */
    int            (*get_mode_count)(void);
    int            (*get_mode)(int index, pdv_display_mode_t* out_mode); /* 成功返回 1，越界返回 0 */
    int            (*get_max_width)(void);
    int            (*get_max_height)(void);
    /* —— 以下为尾部追加的可选扩展（NULL = 不支持）—— */
    int            (*can_set_mode_ex)(int w, int h, int bpp, int refresh_hz);
    int            (*set_mode_ex)(int w, int h, int bpp, int refresh_hz,
                                  const pdv_display_timing_t* timing);
    int            (*get_current_refresh_hz)(void);
    void           (*wait_vblank)(void);              /* 等待下一场消隐 */
    int            (*enable_vblank_irq)(void (*cb)(void));
    int            (*flip_scanout)(uint64_t fb_offset_bytes); /* 显存偏移页翻转 */
    const pdv_dwm_ops_t* (*get_dwm_ops)(void);         /* GPU DWM 合成模块，见 §2.4 */
} pdv_display_driver_t;
```

`pdv_display_mode_t.refresh_hz`（0 = 默认 60Hz）、`_ex` 模式设置、`get_current_refresh_hz`、
`wait_vblank`/`enable_vblank_irq`/`flip_scanout` 以及 `get_dwm_ops` 都是**尾部追加**字段：
旧驱动把它们留 0 即可，内核会按能力自动回退（不支持高刷/翻转时使用普通 `set_mode` + LFB；
`get_dwm_ops == NULL` 时不参与 Neko Crystal GPU 合成）。

### 2.3 内核侧协调流程（`gfx_accel.c`）

1. `gfx_accel_init()` 按 `priority` 从高到低尝试已注册驱动的 `probe()`。若成功，设该驱动为当前有效显卡驱动；若失败或未注册，则停留在回退模式（`gfx_accel_has_valid_driver() == 0`）。
2. 启动时 `display_modes.c` 缓存 Limine 的 EDID 与模式表，解析 EDID 1.3/1.4 Established Timings、Standard Timings、DTD 和常见 CEA-861 HDMI VIC；驱动通过新增 DDK 接口读取该目录。VMware/QEMU/VBox 会标记为虚拟显示并保留固件模式表全集，不应用物理 EDID 限制。
3. 当驱动提供 `get_mode_count()` 与 `get_mode()` 时，内核采集驱动上报的模式表，过滤掉 `< 640x480` 或无合法 `8/16/24/32` 掩码的项，同时叠加系统物理内存预算检查（`ui_can_allocate_resolution(w, h, bpp)`）。
4. 应用层（如控制面板 `cpanel.pxe`、系统信息 `sysinfo.pxe`）通过系统调用 `NEKO_SYSCALL_GET_DISP_CAPS` / `pxe_display_get_caps()` 获取**与当前驱动实时一致**的分辨率列表、每模式允许的 `bpp_mask`、VRAM 容量、最大分辨率上限与驱动激活状态。
5. 在 `8-bit`（256 色）模式下，内核已统一 `6x6x6 + 16` 色系统调色板映射；若显卡具备硬件 CLUT/DAC（如 VMware `SVGA_PALETTE_BASE`），驱动需在 `set_mode(..., 8)` 时写入调色板；若仅工作在引导帧缓冲上（如 `boot_framebuffer` 软件转译路径），内核负责将系统 8-bit 索引缓冲精确 blit 至目标像素格式。

---

### 2.4 GPU DWM 合成后端（`pdv_dwm_ops_t`，v26A450a / Neko Crystal Tier 2）

现代显卡驱动可以在 `pdv_display_driver_t.get_dwm_ops` 返回一张 `pdv_dwm_ops_t` 函数表，
把窗口合成从 CPU 交给 GPU（Neko Crystal 的实时模糊玻璃由这条路径完成）。
**不支持 GPU 合成的驱动只需让 `get_dwm_ops == NULL`**，内核会自动使用 CPU 合成器
（Neko Basic / Classic），不影响显示器驱动本身。

```c
typedef uint32_t pdv_gpu_surf_t;      /* 0 = invalid handle */
typedef struct {
    uint32_t       (*get_caps)(void);
    pdv_gpu_surf_t (*surf_create)(int w, int h, uint32_t format);
    void           (*surf_destroy)(pdv_gpu_surf_t surf);
    int            (*surf_upload_rect)(pdv_gpu_surf_t surf, int dx, int dy,
                                       const void* src_pixels, int src_pitch,
                                       int w, int h);
    int            (*frame_begin)(void);
    void           (*draw_quad_solid)(int x, int y, int w, int h, uint32_t argb);
    void           (*draw_quad_tex)(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                                    int dx, int dy, int dw, int dh,
                                    uint32_t tint_argb, uint32_t flags);
    void           (*draw_crystal_glass)(int x, int y, int w, int h,
                                         int corner_radius, uint32_t tint_argb,
                                         uint8_t blur_radius, uint8_t highlight_alpha);
    int            (*frame_present)(int wait_vblank);
    int            (*has_faulted)(void);
} pdv_dwm_ops_t;

#define PDV_GFX_CAP_DWM_COMPOSITE  (1u << 0)
#define PDV_GFX_CAP_DWM_BLUR       (1u << 1)  /* Neko Crystal 必须同时具备 COMPOSITE|BLUR */
#define PDV_GFX_CAP_DWM_PAGEFLIP   (1u << 2)
#define PDV_DWM_FMT_XRGB8888       0u
#define PDV_DWM_FMT_ARGB8888       1u
#define PDV_DWM_FLAG_ALPHA_BLEND   (1u << 0)
#define PDV_DWM_FLAG_BILINEAR      (1u << 1)
```

**契约要点**

1. **能力自检**：`get_caps()` 只有在驱动完成硬件初始化、GPU 管线自检**全部通过**之后才返回
   `PDV_GFX_CAP_DWM_COMPOSITE|BLUR|PAGEFLIP`；自检失败必须返回 0 并调用 `has_faulted()` 置位
   粘滞故障（粘滞故障后内核会热退到 Neko Basic，不再尝试 Tier 2）。不要只因为“硬件支持”
   就上报 BLUR。Neko Crystal 要求界面为 32bpp 且 caps 同时含 `COMPOSITE` 与 `BLUR`。
2. **表面**：`surf_create(w, h, format)` / `surf_destroy()`，`format` 只有 `XRGB8888`、`ARGB8888`
   两种（32-bit，内存布局 0xAARRGGBB 小端）。按 WM 的约定，**模式尺寸的第一次 `surf_create`
   应返回驱动内部的 Back RT / 主扫描表面句柄**（NV43 和 SVGA3D 都如此）；之后的小表面为
   离屏渲染目标 / 纹理。窗口、模糊 A/B、atlas、UI 覆盖层、光标等都由 WM 通过这些句柄管理；
   句柄容量（SVGA3D 为 64 个）含所有窗口表面。
3. **上传**：`surf_upload_rect(surf, dx, dy, pixels, src_pitch_bytes, w, h)` 从 CPU 内存
   上传 32bpp 像素到表面子矩形；`src_pitch` 单位是字节。成功后调用 `frame_begin()` 再绘制。
4. **坐标系**：`draw_quad_solid(x, y, w, h, argb)` 与 `draw_quad_tex(...)` 的 `dx,dy,dw,dh`
   都是**屏幕像素坐标**（左上原点，右/下开区间）。源 `sx,sy,sw,sh` 是纹理像素矩形。
   **SVGA3D/D3D9 使用整数像素中心**；NV43 的 GPU 管线也必须与之对齐（本项目在
   v26A452a 修正了 SVGA3D 的半像素偏移、v26A452b 修正了 NV43 的 scissor 裁剪）。
   `tint_argb` 与源像素逐通道相乘；`flags & PDV_DWM_FLAG_ALPHA_BLEND` 时启用
   SRC_ALPHA/INV_SRC_ALPHA 混合，`BILINEAR` 允许双线性采样（否则最近邻）。
5. **`draw_crystal_glass(x,y,w,h,corner_radius,tint_argb,blur_radius,highlight_alpha)`**：
   实时 4-pass 玻璃：对当前 RT 的该矩形区域做**半分辨率模糊**、按 `corner_radius`
   做圆角遮罩（0 = 直角，边缘像素用 64×64 atlas），与 `tint_argb` 混合，并加
   `highlight_alpha` 的顶部高光。必须把矩形裁剪到当前 RT；半透明面板与顶栏都依赖它。
   没有此能力时不要声明 `PDV_GFX_CAP_DWM_BLUR`。
   **`corner_radius` 是屏幕像素单位**：Neko Crystal 传入 8（8px 圆角），Neko Basic 的 CPU
   路径为 5px。若遮罩 atlas 的角块是 16×16 texel 并映射到 `corner_radius × corner_radius`
   像素的四边形，则四分之一圆的 texel 半径必须是 16（2×cr），否则遮罩会被缩小 1/2
   （本项目 v26A452e 前 SVGA3D 把 8-texel 圆映射到 8px 四边形只剩约 4px 圆角；NV43 的
   8×8 cap atlas 也需按 8px 半径生成）。`corner_radius=0` 的方形顶栏/菜单则使用全不透明
   的 TOPSMID/方形区域。驱动自检请同时覆盖“最外角透明 + 圆角内部不透明 + 直角模式”。
   **窗口阴影（v26A452f 起）**由 WM 自己用逐窗口 ARGB 阴影表面按 z 序绘制（每个窗口在
   `draw_crystal_glass` 之前先 `draw_quad_tex` 自己的阴影面）；DWM 后端只需正确实现
   `draw_quad_tex` + `PDV_DWM_FLAG_ALPHA_BLEND`，不需要也不应再维护全屏阴影底图。
6. **帧循环**：`frame_begin()` 开始一帧（绑定本轮渲染目标、清状态）；
   全部 draw 完成后 `frame_present(wait_vblank)` 提交并呈现到扫描输出（**该调用返回后
   屏幕必须显示本帧的 Back RT**；SVGA3D 用 STDU/GB screen target，NV43 用 Back RT 扫描外
   加 flip）。`has_faulted()` 是粘滞位：任何超时/FIFO/PGRAPH 错误都应置位并立即停止合成
   （内核收到后会 `wm_gpu_compositor_is_ready()==0` 并热降级，销毁所有 surface 并回 CPU 合成）。
7. **光标**：Tier 2 的软件光标（12×17 ARGB 表面）由 WM 自己在最后一层 `draw_quad_tex`，
   DWM 后端**不需要**实现硬件光标（显示驱动自身的 `has_hw_cursor/set_cursor` 仍然照旧有效）。
8. **资源生命周期**：`wm_gpu_compositor_service()`/热降级会调用 `surf_destroy` 释放全部句柄，
   重新启用时会重新 `surf_create`；驱动必须能在任意时刻销毁并重建（mode change 也会重置）。
9. **线程**：DWM 回调只在 Ring 0 的 WM 上下文里同步调用，驱动内部不要阻塞等待长超时
   （一帧内自旋的等待应当有界，失败设置 `has_faulted()` 而不是死循环）。

参考实现：[`drivers/pdv/vmwgfx/svga3d.inc`](../drivers/pdv/vmwgfx/svga3d.inc)（SVGA3D，GBObjects +
STDU）与 [`drivers/pdv/nvg7x/nv43_3d.inc`](../drivers/pdv/nvg7x/nv43_3d.inc)（NV40_3D FP30/PS2.0）。

---

## 三、 从零编写一个新的显卡驱动

以开发 `drivers/pdv/mygpu/` 为例，只需准备清单文件 `mygpu.pdi` 与源码 `mygpu.c`（以及可选的独立 `Makefile`）。

### 步骤 1：编写硬件匹配清单（`mygpu.pdi`）

```ini
[driver]
name        = mygpu
provider    = Your Name / Vendor
class       = DISPLAY
version     = 1.0.0
ddk_version = 0x0100
start       = BOOT
safe_mode   = false

[match]
# 方式 A：精确匹配 PCI Vendor ID 与 Device ID
pci = ven=0x8086, dev=0x0166

# 方式 B：支持同系列多个设备 ID
pci = ven=0x8086, dev=0x0152

# 方式 C：按厂商 + PCI 显示类通配 (0x03 为 Display Controller)
# pci = ven=0x8086, class=0x03, subclass=*
```

> 安全提示：保持 `safe_mode = false`，这样当新驱动调试异常时，用户可在 Limine 启动菜单选择 `Safe Mode (Skip PDEVICE Drivers)`（传递 `nopdv=1`）跳过所有 `.pdv` 加载并进入 `800x600x16` 回退桌面。

### 步骤 2：编写驱动源码（`mygpu.c`）

```c
#include <pdv/ddk.h>

static const pdv_kernel_api_t* g_kapi = NULL;
static const pdv_pci_device_t* g_pci_dev = NULL;
static int g_active = 0;

static unsigned int g_vram_bytes = 0;
static volatile unsigned char* g_mmio_base = NULL;
static volatile unsigned char* g_fb_virt = NULL;
static uint64_t g_fb_phys = 0;

static int g_max_w = 1920, g_max_h = 1200;
static int g_cur_w = 1024, g_cur_h = 768, g_cur_bpp = 32;

#define MAX_MYGPU_MODES 24
static pdv_display_mode_t g_modes[MAX_MYGPU_MODES];
static int g_mode_count = 0;

#define klog(fmt, ...) g_kapi->log_printf("[MYGPU] " fmt "\n", ##__VA_ARGS__)

static int mygpu_supports_bpp(int w, int h, int bpp) {
    if (!g_active && g_vram_bytes == 0) return 0;
    if (w < PDV_DISPLAY_MIN_WIDTH || h < PDV_DISPLAY_MIN_HEIGHT) return 0;
    if (w > g_max_w || h > g_max_h) return 0;
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return 0;
    uint64_t need = (uint64_t)w * (uint64_t)h * (uint64_t)(bpp / 8);
    return (need <= (uint64_t)g_vram_bytes) ? 1 : 0;
}

static uint8_t mygpu_calc_bpp_mask(int w, int h) {
    uint8_t mask = 0;
    const int bpps[4] = { 8, 16, 24, 32 };
    for (int i = 0; i < 4; i++) {
        if (mygpu_supports_bpp(w, h, bpps[i])) {
            mask |= pdv_bpp_to_mask(bpps[i]);
        }
    }
    return mask;
}

static void mygpu_rebuild_modes(void) {
    static const uint16_t k_cand_w[] = {
        640, 800, 1024, 1152, 1280, 1280, 1280, 1280,
        1366, 1400, 1440, 1600, 1600, 1680, 1920, 1920, 2560
    };
    static const uint16_t k_cand_h[] = {
        480, 600, 768, 864, 720, 800, 960, 1024,
        768, 1050, 900, 900, 1200, 1050, 1080, 1200, 1440
    };
    int n = (int)(sizeof(k_cand_w) / sizeof(k_cand_w[0]));
    g_mode_count = 0;
    for (int i = 0; i < n && g_mode_count < MAX_MYGPU_MODES; i++) {
        int w = k_cand_w[i];
        int h = k_cand_h[i];
        if (w < PDV_DISPLAY_MIN_WIDTH || h < PDV_DISPLAY_MIN_HEIGHT) continue;
        if (w > g_max_w || h > g_max_h) continue;
        uint8_t mask = mygpu_calc_bpp_mask(w, h);
        if (mask == 0) continue;
        g_modes[g_mode_count].width     = (uint16_t)w;
        g_modes[g_mode_count].height    = (uint16_t)h;
        g_modes[g_mode_count].bpp_mask  = mask;
        g_modes[g_mode_count].preferred = (w == g_cur_w && h == g_cur_h) ? 1 : 0;
        g_modes[g_mode_count].reserved  = 0;
        g_mode_count++;
    }
}

static int mygpu_probe(void) {
    g_active = 0;
    for (int i = 0; i < g_kapi->pci_get_device_count(); i++) {
        const pdv_pci_device_t* dev = g_kapi->pci_get_device(i);
        if (!dev || dev->vendor != 0x8086 || dev->class_code != 0x03) continue;

        g_kapi->pci_enable_memory(dev);
        g_kapi->pci_enable_bus_master(dev);
        g_pci_dev = dev;

        if (dev->bar[0].valid && !dev->bar[0].is_io) {
            g_mmio_base = (volatile unsigned char*)g_kapi->mmio_map_uc(
                dev->bar[0].address, dev->bar[0].size);
        }
        if (dev->bar[1].valid && !dev->bar[1].is_io) {
            g_fb_phys = dev->bar[1].address;
            g_vram_bytes = (unsigned int)dev->bar[1].size;
            g_fb_virt = (volatile unsigned char*)g_kapi->mmio_map_wc(
                g_fb_phys, g_vram_bytes);
        }
        if (!g_fb_virt || g_vram_bytes < 640U * 480U) continue;

        /* TODO: 从硬件寄存器读取实际 VRAM、MAX_WIDTH、MAX_HEIGHT 并设置 g_max_w/g_max_h */
        pdv_fb_surface_t surf;
        g_kapi->fb_get_surface(&surf);
        g_cur_w   = (surf.width  >= PDV_DISPLAY_MIN_WIDTH)  ? (int)surf.width  : 1024;
        g_cur_h   = (surf.height >= PDV_DISPLAY_MIN_HEIGHT) ? (int)surf.height : 768;
        g_cur_bpp = (surf.bpp == 8 || surf.bpp == 16 || surf.bpp == 24 || surf.bpp == 32) ? (int)surf.bpp : 32;

        mygpu_rebuild_modes();
        if (g_mode_count == 0) continue;

        g_active = 1;
        klog("Ready: %04x:%04x VRAM=%u KB Modes=%d Max=%dx%d",
             dev->vendor, dev->device, g_vram_bytes / 1024U, g_mode_count, g_max_w, g_max_h);
        return 1;
    }
    return 0;
}

static int mygpu_can_set_mode(int w, int h, int bpp) {
    if (!g_active) return 0;
    return mygpu_supports_bpp(w, h, bpp);
}

static int mygpu_set_mode(int w, int h, int bpp) {
    if (!mygpu_can_set_mode(w, h, bpp)) return 0;

    /* 1. 下发硬件寄存器/FIFO 设置宽、高、色深、Pitch 与 8-bit 调色板 */
    g_cur_w = w;
    g_cur_h = h;
    g_cur_bpp = bpp;

    /* 2. 更新内核全局帧缓冲描述 */
    pdv_fb_surface_t surf;
    g_kapi->fb_get_surface(&surf);
    surf.framebuffer_phys = g_fb_phys;
    surf.framebuffer_virt = (void*)g_fb_virt;
    surf.width  = (uint32_t)w;
    surf.height = (uint32_t)h;
    surf.bpp    = (uint32_t)bpp;
    surf.pitch  = (uint32_t)(w * (bpp / 8));
    surf.format = (bpp == 8)  ? PDV_PIXEL_FORMAT_PAL8
                : (bpp == 16) ? PDV_PIXEL_FORMAT_RGB565
                              : PDV_PIXEL_FORMAT_RGB888;
    g_kapi->fb_set_surface(&surf, (unsigned char*)g_fb_virt);
    return 1;
}

static int mygpu_get_mode_count(void) { return g_active ? g_mode_count : 0; }
static int mygpu_get_mode(int index, pdv_display_mode_t* out) {
    if (!g_active || !out || index < 0 || index >= g_mode_count) return 0;
    *out = g_modes[index];
    return 1;
}
static int mygpu_get_max_width(void)  { return g_active ? g_max_w : 0; }
static int mygpu_get_max_height(void) { return g_active ? g_max_h : 0; }

static void mygpu_sync(void) { g_kapi->fb_flush(); }

static const pdv_display_driver_t g_mygpu_drv = {
    .name                 = "My Custom GPU Driver",
    .priority             = 90,
    .requires_hw_mode_set = 1,
    .probe                = mygpu_probe,
    .start                = 0,
    .stop                 = 0,
    .get_name             = 0,
    .get_status           = 0,
    .is_active            = 0,
    .is_2d_active         = 0,
    .get_vram_size        = 0,
    .can_set_mode         = mygpu_can_set_mode,
    .supports_bpp         = mygpu_supports_bpp,
    .set_mode             = mygpu_set_mode,
    .fill_rect            = 0,
    .screen_blt           = 0,
    .present_rect         = 0,
    .sync                 = mygpu_sync,
    .has_hw_cursor        = 0,
    .set_cursor           = 0,
    .get_mode_count       = mygpu_get_mode_count,
    .get_mode             = mygpu_get_mode,
    .get_max_width        = mygpu_get_max_width,
    .get_max_height       = mygpu_get_max_height,
};

int pdv_driver_entry(const pdv_kernel_api_t* kapi) {
    if (!kapi || kapi->ddk_version < PDV_DDK_VERSION_1_0) return -1;
    g_kapi = kapi;
    return kapi->register_display_driver(&g_mygpu_drv);
}
```

---

## 四、 显存探测与主流显卡实现参考

### 4.1 真实显存探测的关键陷阱（以 ATI Mach64 / 3D Rage II+DVD 为例）

老式 PCI 显卡（如 ATI Mach64 / 3D Rage II / II+DVD，`2MB` / `4MB` 等）在 PCI BAR 上往往固定声明一个 `8MB` 或 `16MB` 的线性帧缓冲窗口（Aperture），不能直接拿 `bar[0].size` 当作实际物理显存！参考 [drivers/pdv/mach64/mach64.c](../drivers/pdv/mach64/mach64.c)：

1. **优先读取配置寄存器**：同时通过 BAR2（MMIO `+0x000`/`+0x400`）或 PCI I/O BAR 读取 `MEM_CNTL (0x00B0)` 低 3 位硬件内存表（`512KB / 1MB / 2MB / 4MB / 6MB / 8MB / 12MB / 16MB`）以及 `CNFG_CNTL (0x00DC)` 的 Aperture 大小（`4MB` / `8MB`）。
2. **禁止使用 WC 或单一整兆偏移回环探测**：
   - 在 4MB 小端+大端双窗口卡上，`bar0 + 0x400000 (4MB)` 可能命中小端帧缓冲的大端镜像（Big-Endian Mirror Alias），若在此处盲写/回读，2MB 卡容易误判为 4MB 或 8MB！
   - 正确做法：使用 **Uncached（`kapi->mmio_map_uc`）** 仅映射检测所需的单个 4KB 页，在 `0x081000`（512K）、`0x101000`（1M）、`0x201000`（2M）、`0x301000`（3M）、`0x401000`（4M）、`0x601000`（6M）等带页内偏移且绝不跨越 `CNFG_CNTL` Aperture 上限的地址写入双魔数与字节序敏感校验字并 `volatile` 读回、立即恢复原值，从而精确区分 `2MB` 与 `4MB` 等配置。
3. **基于有效显存生成动态模式表**：将算出的真实 VRAM 与引导表面尺寸共同作为约束，只在驱动内部暴露真正放得下的分辨率 + 色深组合（例如 2MB 卡上仅允许能完整容纳单屏 LFB 的组合，杜绝花屏/越界写）。

### 4.2 全功能虚拟显卡（参考 [drivers/pdv/vmwgfx/vmwgfx.c](../drivers/pdv/vmwgfx/vmwgfx.c)）

- **避免 `SVGA_REG_FB_SIZE` 误锁显存上限（`v26A222a` 修复）**：`SVGA_REG_FB_SIZE (16)` 返回的是**当前激活扫描输出缓冲**字节数（例如 `800x600@16bpp` 时仅为约 `940 KB`），并非显卡总可用显存或孔径上限！**切勿**将 `SVGA_REG_FB_SIZE` 纳入探测期的 `svga_effective_fb_limit()`（`min(eff_vram, bar1)` 即可）。
- **精准识别 VMware SVGA II / SVGA3D 显存与能力上限**：
  1. 先向 `SVGA_REG_GUEST_ID (23)` 写入 `GUEST_OS_OTHER (0x5010U)`，再读取 `SVGA_REG_CAPABILITIES (17)`。
  2. 读取 `SVGA_REG_VRAM_SIZE (15)`（`raw_vram`）与 `BAR1.size`；若能力位包含 `SVGA_CAP_GMR (0x00100000U)` / `SVGA_CAP_GMR2 (0x00400000U)` / `SVGA_CAP_GBOBJECTS (0x08000000U)`，继续读取 `SVGA_REG_MEMORY_SIZE (47)`。在 2D 模式下若 `BAR1` 拥有充足孔径（如 `128 MiB`）而 `raw_vram` 被报告为 `4096 KB`，则以 `min(mem_sz, BAR1)` 或实际 `BAR1` 可用范围放宽 2D 模式容量判断，不再被 `raw_vram = 4096 KB` 限制死在 `1152x864`。
  3. 当有效显存分别达到 `4 MiB` / `16 MiB` / `32 MiB` 且硬件报告的 `MAX_WIDTH x MAX_HEIGHT` 仍停留在低值（如 `1176x885`）时，允许探测上限按显存梯度解锁至 `1920x1200` / `2560x1600` / `3840x2160`，同时在 `set_mode()` 写寄存器后严密回读校验 `SVGA_REG_ENABLE != 0`、`SVGA_REG_WIDTH == width`、`SVGA_REG_HEIGHT == height`、`SVGA_REG_FB_SIZE >= cand_pitch * height` 及 `cand_off + fb_need <= BAR1`，若宿主机拒绝或截断则安全回滚。
  4. **SVGA3D Screen Target（`STDU`）与 Guest-Backed Objects（`v26A225e`）**：在启用 3D Screen Target（`SVGA_CAP_GBOBJECTS` + `SVGA_CAP_DX` 等）的高分辨率模式时，使用扁平连续 DMA 内存搭配 `SVGA3dCmdDefineGBMob`（`ptDepth = 0`）、`SVGA3dCmdSetOTableBase`、`SVGA3dCmdDefineGBSurface`、`SVGA3dCmdDefineGBScreenTarget`、`SVGA3dCmdBindGBScreenTarget` 与 `SVGA3dCmdUpdateGBImage` 序列完成像素提交，确保超过 `1152x864` 切换到 `1280x720@32` 等高分辨率时正常亮屏输出。
- **切勿硬编码上限拦截启动分辨率**：Limine 菜单或保存配置可能以高于 `1024` 的宽度引导。`probe()` 与 `set_mode()` 中不得人为截断宽度，须下发真实 SVGA 寄存器切换（写 `ENABLE=0` -> `WIDTH/HEIGHT/BITS_PER_PIXEL/DEPTH` -> `ENABLE=1` -> 重读 `BYTES_PER_LINE/FB_START/FB_OFFSET/FB_SIZE` 与更新 `fb_set_surface`）。
- **8-bit 支持**：检查 `SVGA_CAP_8BIT_EMULATION` 能力位，写 `SVGA_PALETTE_BASE (1024)` 起 256 项颜色查找表（`16` 色标准 VGA + `6x6x6` 颜色立方）。

### 4.3 仅优化帧缓冲类显卡（参考 [drivers/pdv/nvg7x/nvg7x.c](../drivers/pdv/nvg7x/nvg7x.c)）

- 设置 `.requires_hw_mode_set = 0`。
- 通过显存 BAR / 设备 ID 表确定精确显存（如 `128MB` / `256MB`），使用 `kapi->mmio_map_wc()` 将显存重映射为 Write-Combining 显著加速写入。
- 在 `get_mode()`、`can_set_mode()`、`get_max_width()`、`get_max_height()` 中使用 EDID/固件模式目录并仅按芯片能力与 VRAM 过滤，不得再用 `g_boot_w/g_boot_h` 截断更高显示模式；`supports_bpp()` 允许 `8/16/24/32`。

### 4.4 显存容量需求与 `16–32 MB` 支持 `1080p @ 32-bit` 说明

Pixel Neko OS 的合成器后备缓冲、窗口离屏表面与工作台图层均分配在**系统主存（PMM）**，显卡显存（LFB / Aperture）仅需容纳**单帧扫描输出画面**（`need = width * height * (bpp / 8)`，见 [drivers/video/gfx_accel.c](../drivers/video/gfx_accel.c)）：

| 分辨率 | 8-bit (`1 B/px`) | 16-bit (`2 B/px`) | 24-bit (`3 B/px`) | 32-bit (`4 B/px`) | 最低显存建议 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `640x480` | `300 KiB` | `600 KiB` | `900 KiB` | `1.17 MiB` | `2 MiB` |
| `800x600` | `469 KiB` | `938 KiB` | `1.37 MiB` | `1.83 MiB` | `2 MiB` |
| `1024x768` | `768 KiB` | `1.50 MiB` | `2.25 MiB` | `3.00 MiB` | `2–4 MiB` |
| `1280x1024` | `1.25 MiB` | `2.50 MiB` | `3.75 MiB` | `5.00 MiB` | `8 MiB`（`16b` 仅需 `4 MiB`） |
| `1920x1080` (`1080p`) | `1.98 MiB` | `3.96 MiB` | `5.93 MiB` | **`7.91 MiB`** (`8,294,400 B`) | **`16–32 MiB`** 充裕支持 |

因此，**`16–32 MB` 显存（即便预留双缓冲/页对齐余量）在理论上与驱动实现上均可轻松支持 `1920x1080 @ 32-bit`**；仅 `4 MB`（`4,194,304 B`）显存上限下只能支持到 `1920x1080 @ 16-bit`（`4,147,200 B`）或 `1024x768 @ 32-bit`（`3,145,728 B`）。

---

## 五、 声卡（`Audio`）`*.pdv` 驱动开发规范（`PDV_CLASS_AUDIO`）

除显示与存储控制器外，声卡驱动同样以标准 **`*.pdv`** 模块形式构建并在 `PDEVICE\` 下按需加载（当前内置驱动包括 `hdaudio`、`ac97`、`ct4810`、`cmi8738`）。

### 5.1 `.pdi` 清单规范与类别声明

声卡驱动清单中必须将 `class` 设为 `AUDIO`（对应 [sdk/ddk/include/pdv/format.h](../sdk/ddk/include/pdv/format.h) 中的 `PDV_CLASS_AUDIO = 2U`），并按 PCI 类别或 Vendor/Device ID 编写匹配规则。参考 [drivers/pdv/hdaudio/hdaudio.pdi](../drivers/pdv/hdaudio/hdaudio.pdi)：

```ini
[driver]
name        = hdaudio
provider    = Pixel Neko OS
class       = AUDIO
version     = 1.0.0
ddk_version = 0x0100
start       = BOOT
safe_mode   = false

[match]
pci = class=0x04, subclass=0x03
pci = ven=0x15ad, dev=0x1977
```

- **常用 PCI 音频类编码**：`class=0x04, subclass=0x03`（High Definition Audio）、`class=0x04, subclass=0x01`（Multimedia Audio，如 AC'97 / Ensoniq / C-Media）。
- **`safe_mode = false`**：加入 `nopdv=1` 时内核不会加载声卡 `.pdv`。

### 5.2 核心接口：`pdv_audio_driver_t`（[sdk/ddk/include/pdv/ddk.h](../sdk/ddk/include/pdv/ddk.h)）

```c
typedef struct {
    const char*  name;
    int          priority;
    int          (*probe)(void);
    const char*  (*get_name)(void);
    int          (*is_present)(void);
    void         (*set_format)(int rate, int bits, int stereo);
    void         (*start_dma)(void);
    void         (*stop_dma)(void);
    void         (*pause_dma)(int pause);
    void         (*set_volume)(int master, int pcm);
    int          (*poll_half_needed)(void);
    void         (*write_half)(int half, const void* data, unsigned int bytes);
    void         (*silence_half)(int half);
    unsigned int (*get_dma_frame_pos)(void);
    const void*  (*get_dma_buffer)(void);
} pdv_audio_driver_t;
```

驱动入口 `pdv_driver_entry(const pdv_kernel_api_t* kapi)` 检查 `kapi->ddk_version >= PDV_DDK_VERSION_1_0` 后调用 `kapi->register_audio_driver(&g_audio_drv)`（内核按 `drv->name` 自动去重）。可选地通过 `kapi->audio_set_probe_status(status)` 上报探测状态字符串（用于桌面诊断面板）。

### 5.3 双半区 DMA 环形缓冲与成员语义

Kernel 音频子系统（[drivers/audio/audio.c](../drivers/audio/audio.c)）采用固定大小的双半区乒乓 DMA 环：

- **缓冲规格**：`AUDIO_DMA_BUFFER_BYTES = 65536`（`64 KiB`），拆分为 **`half = 0`** 与 **`half = 1`** 各 `AUDIO_DMA_HALF_BYTES = 32768`（`32 KiB`）。在 `48 kHz / 16-bit / 立体声`（`4 B/frame`）下，每半区为 `8192` 帧，约 **`170.67 ms`** 音频窗口。
- **DMA 内存分配与缓存同步**：
  - 使用 `pdv_dma_alloc_aligned(kapi, size, alignment)`（底层调用 `kapi->dma_alloc(..., PDV_DMA_BIT_MASK(32), ...)`）申请 BDL / CORB / RIRB 与 PCM 物理连续 DMA 缓冲，并用 `pdv_dma_is_valid(&buf)` 校验。
  - 更新 DMA 描述符、命令环或写入 PCM 后必须调用 `pdv_dma_flush(kapi, &buf)`（即 `kapi->dma_sync_for_device`）；读取硬件状态环前调用 `kapi->dma_sync_for_cpu`。

| 回调 | 规范要求与实现要点 |
| :--- | :--- |
| `probe()` | 探测 PCI 设备并启用 Bus Master/MMIO/IO（`pci_enable_bus_master` 等），复位控制器、验证编解码器/DAC 存在后返回 `1`（失败返回 `0`），并停止多余 DMA 引擎。 |
| `get_name()` / `is_present()` | 返回稳定可读设备描述串（供播放器 `DEV:` 状态栏显示）及硬件就绪标志（`1` / `0`）。 |
| `set_format(rate, bits, stereo)` | 配置 DAC/流格式（主流 `44100/48000 Hz`, `16-bit`, `stereo=1/2`）并重置/清零环指针。 |
| `start_dma()` / `stop_dma()` | 清零半区状态跟踪，启动/干净停止硬件流 DMA，不得遗留阻塞等待或死锁。 |
| `pause_dma(pause)` | **`pause=1`** 时暂停流引擎并保留/静音输出；**`pause=0`** 恢复前**必须重同步半区跟踪与超时计时器**（重新根据当前 DMA 位置计算 `last_half`，清除滞留中断状态位，必要时刷新 `timer_get_ticks()` 基准），严禁恢复瞬间重复播完旧半区导致声音倒退回弹或永久停滞。 |
| `set_volume(master, pcm)` | 支持 `0..100` 百分比音量与 `0` 静音映射；如未变化应幂等跳过慢速编解码器写命令以降低总线延迟。 |
| `poll_half_needed()` | 检测硬件位置跨区（如 LPIB/PICB/CIV 或定时器节拍兜底）：若刚完成第 `0` 或第 `1` 半区播放，则返回待填充半区编号（`0` 或 `1`），否则立即返回 `-1`。**单次调用绝不可长时间自旋**。 |
| `write_half(half, data, bytes)` | 将最多 `32768` 字节 PCM 数据复制到对应半区（不足部分补零），并执行 `pdv_dma_flush()`。 |
| `silence_half(half)` | 将对应半区缓冲清零并 flush，用于暂停、Seek 与文件末尾排空（drain），消除尾音循环杂音。 |
| `get_dma_frame_pos()` / `get_dma_buffer()` | 返回当前硬件播放帧偏移与只读 DMA 缓冲虚拟基址（`65536` 字节视图，供频谱 VU 实时采样读取）。 |

### 5.4 实时性红线（防爆音、防回退、防卡死）

1. **有界短轮询**：HDA CORB/直接命令、流复位（`CRST`/`RUN`）等硬件握手里，等待循环**严禁执行数十万次慢速 `outb(0x80)` 端口延迟**，应优先使用短 CPU `pause` 自旋搭配少量有界超时重试（单次传输命令通常在微秒内完成，全路径总耗时远小于 `170 ms` 半区窗口）。
2. **8-bit 状态寄存器写保护**：修改带 W1C 状态位的混合寄存器（例如 HDA `SD_CTL` 与紧邻 `SD_STS`）时，使用精确字节访问避免误清正在触发的缓冲完成状态标志。
3. **IRQ 中断续传与启动状态机对齐（`v26A225f` ES1371/CT4810 实践）**：对于通过 PCI IRQ 触发半区中断的声卡（如 Ensoniq ES1371/CT4810，`probe()` 通过 `kapi->pci_register_irq()` 挂载 ISR）：
   - `start_dma()` 在写入 DMA 基址、缓冲区大小与半区采样计数后，必须**显式清零暂停位（如 `ES_P2_PAUSE = 0`）、置位中断使能与启动位**，确保首次启动即可直接拉起硬件 DMA 传输。
   - ISR 检测到 DAC 中断状态后，须执行**“先清零中断使能确认并消抖 -> 立即调用 `kapi->audio_handle_dma_half_irq(half_idx)` 填充待播放半区（或置位挂起标志）-> 再重新使能中断位”**的标准流程，防止播完首个半区后中断挂死。
4. **无独立硬件中断时的轮询协同**：内核在主循环及合成器节拍中多次调用 `audio_poll()`，驱动的 `poll_half_needed()` 必须非阻塞、快速返回，确保在 `170 ms` 窗口内及时交替喂入第 `0`/`1` 半区。

### 5.5 网络（`NETWORK`）`*.pdv` 固定写法（v26A452a）

自 v26A452a 起，网络驱动不再编入内核，而是与显示/声卡同级的 `PDV_CLASS_NETWORK` 模块：
`e1000.pdv`、`rtl8139.pdv`、`rtl8168.pdv`、`ar9280.pdv`。固定契约如下（定义见
[sdk/ddk/include/pdv/ddk.h](../sdk/ddk/include/pdv/ddk.h)）：

1. `.pdi` 中 `class = NETWORK`、`start = BOOT`，`[match]` 写真实 PCI ID；
2. 驱动源码只 `#include <pdv/ddk.h>`，在模块自己的 `.bss` 中放一个 `pdv_netif_t`（与内核
   `netif_t` 字节布局完全一致，由 `kernel/pdv.c` 的 `_Static_assert` 守护）；
3. 填好 `mac`、`type`（`PDV_NET_IFACE_TYPE_ETHERNET` / `PDV_NET_IFACE_TYPE_WIFI`）、
   `mtu`、`link_up`、`send`、`poll` 后调用 `kapi->register_netif(&g_netif)`（内核会分配
   `eth#` 名称并开始 DHCP）；收到帧调用 `kapi->net_receive(&g_netif, frame, len)`；
4. Wi-Fi 驱动不要自己注册 netif：填好 `pdv_wifi_dev_t` 的 `mac`、`mode = PDV_WIFI_MODE_SOFTMAC`、
   `caps.bands`（双频为 `PDV_WIFI_BAND_2G | PDV_WIFI_BAND_5G`）、`tx`、`set_channel`、`poll`、
   `driver` 后调用 `kapi->wifi_register_device()`；802.11 帧经 `kapi->wifi_receive()` 上送。
   802.11 核心会创建 `wlan#` netif 并完成扫描/关联/RSN。
5. 系统信息（`sysinfo.pxe`）的 Drivers 列表直接枚举 PDV 装载表：真实加载的网卡模块会显示
   `e1000.pdv / rtl8168.pdv / ar9280.pdv` 及其版本与页数，不再有 `(built-in)` 伪条目。

> 内核网络状态锁约定：`g_net_lock` 是 ticket 自旋锁（非递归）。已经持有该锁的快照路径
> （例如 `net_get_info()` → `snapshot_locked()`）必须调用不再次加锁的
> `wifi_get_status_locked()`；公开的 `wifi_get_status()` / `wifi_scan_*` 会自行加锁，
> 在持锁上下文中调用会自死锁（v26A453c 的 AR9280 启动卡死即由此引起，v26A453d 修复）。

`rtl8168` 使用 16 字节 TX/RX 描述符（`len/flags` 低 16 位 + `OWN/EOR/FS/LS` 高 16 位）与
RTL8168 寄存器窗口；`ar9280` 是双频 2T2R 802.11n SoftMAC 网卡。两者与 e1000/rtl8139 一样
由 `net_boot_start()` 之后的内核网络工作线程轮询，不需要中断。
v26A453e 起 `ar9280` 已具备 16 槽 128B TX 描述符轮询队列、2.4/5 GHz 速率映射和 MAC IFS/ACK
超时/USEC 时钟配置，软件 CCMP 可发送并解密 GTK 组播帧；`WIFI_STATUS` 的 `result` 状态位
（`PXE_WIFI_STATE_*`，含 `ONLINE`）用于表示真实的关联 / IPv4 / ICMP 验证进度。
v26A453f 起 MLME 扫描期间保留 BSS 缓存并原位刷新，连接优先选择兼容且 RSSI 最高的缓存 BSS；
WPA1 vendor IE 与 RSN IE 的先后顺序不再影响兼容性；不兼容目标会输出 `bss_sec`/`pmf`/`ccmp`/
`group`/`akm` 等诊断字段并限制重复扫描；WPA2-PSK 且要求 PMF 的目标会通告 MFP-capable
以尝试连接（BIP/SA Query 尚未实现）。
v26A453g 修复 `rsn_prf()` 96 字节消息缓冲区越界导致的 PTK 后 28 字节（KEK/TK）错误——这正是
`RSN: key data unwrap failed` 的根因；同时修正 RFC 3394 unwrap 的 64 位计数器处理与 RSN IE
解析边界检查，并新增 `scripts/test_rsn.c` 宿主回归测试（CI 执行）。
v26A453h 继续修复 NV43（6600LE）3D：实机 PGRAPH 在 `mthd=0x01a4`（`DMA_FENCE`）上报
`nstatus=01000000`（INVALID_STATE）/ `nsource=00000004`（PROTECTION_ERROR）。`DMA_FENCE`
槽需要 VRAM 地址 4KiB 对齐（DMA 对象 `adjust=0`）的专用 fence notifier，不能复用普通共享
VRAM DMA 对象。现按旧 Mesa NV40 驱动绑定 null handle（本驱动不使用 `FENCE_OFFSET` /
`FENCE_VALUE`）。同时把 NV4x DMA 对象 dword 3 补成与 dword 2 相同的 frame|flags（2；2D
VRAM/ring 与 3D 对象同步修正），`scripts/test_nv43.c` 已覆盖这两点；并在 `DMA_FENCE`
故障日志中输出 DMA 对象字段便于下一轮实机定位。
v26A453I 起 AR9280 从 EEPROM 校准表（`calTargetPowerCck/2G/5G`）计算并写入
`AR_PHY_POWER_TX_RATE1..4` 与 `AR_PHY_POWER_TX_SUB`，修复 24–54 Mbps 默认仅 5–6.5 dBm
导致数据帧无 ACK 的问题；TX 重试序列最后一级回退到 1 Mbps CCK（2.4 GHz）/ 6 Mbps OFDM
（5 GHz）；软件 CCMP 的成对密钥与组密钥使用独立 RX PN 重放计数，并按 AP BSSID 过滤组播帧；
数据帧初始速率改为 AP 基础速率中的最高可用值而非固定 54 Mbps。
v26A453J 修复 NV43（6600LE）3D 自检在 `DMA_FENCE` 之后仍失败的问题：实机日志显示
`PFIFO intr=00000001`（CACHE_ERROR）、`PGRAPH intr=0`，最后一条 PGRAPH 方法为
`0x01A0`（`DMA_VTXBUF1`）。`0x0180..0x01FC` 的对象参数都经 RAMHT 解析，而 `DMA_FENCE`
绑定的方法值 0 没有对应的 RAMHT 表项（2D surface 对象的哈希正好占用了 slot 0），
PFIFO 在 `0x01A4` 处先触发 NO_HASH。现在按 NV4x 线性探测规则注册真正的
NV01_NULL_CLASS（0x0030）对象，实例字为 `0x00001030` / `0xFFFFFFFF`，`DMA_FENCE` 绑定
到该 handle 0；不再绑定未使用的 `DMA_QUERY`（该槽期望 query/notifier 对象而不是通用
VRAM DMA 对象）。PFIFO 故障日志新增 `CACHE1_GET`、`PULL0/PULL1/HASH` 与失败 cache
方法/数据诊断，`scripts/test_nv43.c` 已改为模拟 RAMHT 线性探测并断言这些对象字。
v26A453k 修复 NV43（6600LE）3D 自检在 `TRANSFORM_TIMEOUT`（`0x1EF8`）上的 PGRAPH 故障：
v26A453J 实机日志确认 PFIFO `CACHE_ERROR` 已消除（`PFIFO intr=0 GET=PUT=0x514`），随后
PGRAPH 在 `mthd=1ef8` 上报 `nstatus=02000000`（`INVALID_VALUE`）/ `nsource=00000002`
（`DATA_ERROR`），`data=0000ffff`。NV40_3D 的 `0x1EF8` 低 16 位为超时计数，高 16 位为
顶点程序临时寄存器数（`REGISTER_COUNT`，需为 32 即 `0x0020` 或 48 即 `0x0030`），不能为 0。
现改为发送 `0x0020FFFF`，并在 `scripts/test_nv43.c` 中断言高 16 位为有效寄存器数。
v26A454a1 修复 NV43（6600LE）3D 自检在 `TEX_FORMAT`（`0x1A04`）上的 PGRAPH 故障：
v26A453k 实机日志确认 PFIFO `CACHE_ERROR` 与 `TRANSFORM_TIMEOUT` 均已消除，自检推进到纹理
单元初始化，随后在 `mthd=1a04` 上报 `nstatus=02000000`（`INVALID_VALUE`）/
`nsource=00000002`（`DATA_ERROR`），`data=00016529`。NV40_3D 的 `FORMAT` 字段仅占
bits `[12:8]`，bit15（`0x8000`）是独立的必备位——Envytools 未命名该位，但 Mesa 的
`nv30_texture.c` 对所有 NV40 纹理视图无条件执行 `so->fmt |= 0x00008000`，
`nv30_transfer.c` 的 NV40 blit 也执行 `texfmt |= 0x00008000`。v26A453c 在清除 NV30 专属的
日志尺寸位（bits `[31:20]`）时误将 bit15 一并删除，导致发送值 `0x00016529` 缺少该位。
现恢复 `NV43_3D_TEXFMT_UNK15`，完整格式为 `0x0001E529`（A8R8G8B8 + LINEAR + RECT +
NO_BORDER + DIMS_2D + DMA0 + MIPMAP_COUNT=1）；`scripts/test_nv43.c` 断言 bit15 必须存在、
bits `[31:20]` 必须为 0 且自检纹理格式精确等于 `0x0001E529`。
v26A454a2 修复 NV43（6600LE）3D 自检在 `TEX_FILTER`（`0x1A14`）上的 PGRAPH 故障：
v26A454a1 实机日志确认 `TEX_FORMAT` 故障已消除，自检推进到纹理过滤状态，随后在
`mthd=1a14` 上报 `nstatus=02000000`（`INVALID_VALUE`）/ `nsource=00000002`（`DATA_ERROR`），
`data=02020000`。NV40 `TEX_FILTER` 的 bit13（`0x2000`）是独立的必备位——Envytools 未命名
该位，但 Mesa 的 `nv30_texture.c` 对所有 sampler 执行
`so->filt = filter_mode(cso) | 0x00002000`，`nv30_transfer.c` 的 NV40 blit 对 LINEAR 与
NEAREST 也均置位。此前缺少 bit13 使 `MIN_LINEAR | MAG_LINEAR`（`0x02020000`）被实机拒绝。
现发送 `NV43_3D_TEXFILTER_LINEAR = 0x02022000`、`NEAREST = 0x01012000`；
`scripts/test_nv43.c` 断言 bit13 必须存在且自检线性过滤值精确等于 `0x02022000`。
v26A454a3 修复 NV43（6600LE）在 v26A454a2 放行 `TEX_FILTER` 后首次执行 3D 纹理绘制时
卡死在进入桌面前的问题，并一并清除此前被早期方法错误掩盖的 3D 静默失效项：
1. `nv43_init_engines()` 在 `PMC_ENABLE` 复位前先静默 `PFIFO_CACHES` / `PFIFO_PUSH` /
   `PFIFO_DMA_PUSH` / `PFIFO_PULL` / `PGRAPH_FIFO`，并为 NV43（`chipset == 0x43`）装入完整的
   PGRAPH 3D 上下文默认寄存器（`0x401954..0x403C18`、16 个片段纹理单元 `0x401C40..0x401E00`、
   4 个顶点纹理单元 `0x401E90..0x401EE0` 与 clip rects `0x401A44..0x401A80`），解决无 `ctxprog`
   下 3D PGRAPH 寄存器保持零值导致卡死的问题；
2. `nv43_shaders.h` 为全部 4 段 FP30 着色器补齐 `NV40_FP_COND_TR`（`w1` 的 bits `[20:18] = 7`、
   默认 swizzle `0xE4`）并把 `NV40_FP_NONE_SRC` 改为 `TEMP(0)`（`0x0001C800`），避免条件码 `FL`
   跳过全部片段着色器指令；
3. `nv43_3d.inc` 修正 `RENDER_ENABLE`（`0x1E98 = 0x01000000`）、`ENGINE`（`0x1E94 = 0x00000001`）、
   `DEPTH_CONTROL`（`0x1D78 = 0x00000110` 窗口空间模式），补齐 NV40_3D 属性路由（`0x1FC4..0x1FD4`）、
   ZCULL/SCULL 控制（`0x1EA4..0x1EAC`）、`CONST_READ_LIMITS`（`0x1D64 = 0x00D30000`）、
   `FP_REG_CONTROL`（`0x1450 = 0xF`）、多边形点画与全部 16 个片段纹理单元禁用，修正
   `VIEWPORT_SCALE_W = 0.0f`、RT 切换纹理缓存失效、自检 Stage 1 两 pass 之间 `wait_idle` 隔离，
   并修复模式切换后 `blur_ready` 被清空未恢复的缺陷。`scripts/test_nv43.c` 全部覆盖断言。
v26A454a4 修复 NV43（6600LE）实机 v26A454a3 零报错但 Stage 1 回读 `00000000` 的根因：
1. `nv43_shaders.h` 改为在小端 x86-64 上直接按原生 32 位小端字序存放全部 4 段 FP30 微码与内联
   高斯权重（`NV40_FP_WORD`，仅大端主机做 16 位半字交换，与 Mesa `nv30_fragprog.c`/`nv30_transfer.c`
   一致），彻底消除此前半字交换破坏操作码、END 位、写掩码与 `COND_TR` 的问题；
2. `nv43_3d.inc` 将 `ENGINE`（`0x1E94`）设为 NV40 窗口空间直通 VP 模式所需的 `0x00000103` 并设
   `VIEWPORT_SCALE_W = 1.0f`（对齐 Mesa `nv30_transfer.c`/`nv30_draw.c`），将 `atlas_off` 与 4 段
   FP30 偏移按 256 字节对齐（`0x000`/`0x100`/`0x200`/`0x300`，满足 `FP_ACTIVE_PROGRAM` 地址掩码
   `0xFFFFFF00`），将 `FP_REG_CONTROL`（`0x00000004`）、`ATTRIB_TEX_COORD_EX`（`0x0000006F`）、
   `CONST_READ_LIMITS`（`0x01D300D4`）、`MIPMAP_ROUNDING`（`0x00100000`）、`DEPTH_CONTROL`
   （`0x00000010`）及 `DMA_UNK190/1AC/1B0`（null）对齐 Mesa NV40 初始化，并在每次绘制前发送
   `0x1710`/`0x1714`/`0x1718`×3 顶点缓存失效；`scripts/test_nv43.c` 同步校验原始小端微码、256B 对齐与全部寄存器。
v26A454a5 修复 NV43（6600LE）实机 v26A454a4 零报错但 Stage 1 回读未渲染杂色（`ece733ff` vs `ff2a6cd0`）的根因：
1. `nvg7x.c` / `nv43_2d.inc` 映射 PRAMIN 独立 GRCTX 缓冲（BAR0 `0x00720000`、实例 `0x2000`），
   在 `nv43_init_engines()` 中为 NV43（`0x43`）生成并上传硬件 `ctxprog`，通过同步 `USER_LOAD`
   （`0x400310 |= 0x40`、`0x400304 |= 1` 并轮询 `0x400300 & 1`）一次性初始化所有非 MMIO
   3D 管线 RAM（`0x800001`）与 3 组顶点着色器内部 SRAM（`0x800041`，含 `W=1.0f` 与内部常量）；
   同时修正 `DEBUG_3`（`0x40008C = 0xE0DE8055`）、停止在 NV43 上篡改 `0x400BC4`、补齐
   `0x400710`/`0x400714` 并编程 `PFIFO_GRCTX_INSTANCE`（`0x0032E0 = 0x2000`）；
2. `nv43_3d.inc` 将 `NV43_3D_INST` 修正为标准 NV40 3D 对象布局 `{0x00004097, 0, 0, 0, 0}`，
   移除未在 NV40_3D 使用的方法 `0x1FEC` 与 `0x1D84`，在 `nv43_3d_bind_fp()` 中补齐
   `TEX_CACHE_CTL`（`2`、`1`）着色器缓存刷新，并在 BAR1 VRAM 上传后执行回读排空与 `mfence`；
3. `nv43_shaders.h` 为全部 4 段 FP30 微码追加末尾 NOP+END 指令（`{0x00000001, 0, 0, 0}`）；
   `nv43_3d_selftest()` 在 Stage 1 绘制前用哨兵 `0x5A5AA5A5` 填充 RT 并输出 `ctxprog` 诊断状态；
   `scripts/test_nv43.c` 模拟 `ctxprog`/`USER_LOAD` 并对上述全部修正做回归断言。
v26A454a6 修复 NV43（6600LE）实机 v26A454a5 3D 加速通过后的画面拖影与撕裂缺陷：
1. `kernel/ui_compat.c` 在 `wm_gpu_compositor_is_active()` 为真时禁止向 `lfb` 拷贝陈旧 CPU
   `backbuffer`、软件光标与 XOR 虚线框（NV43 Front FB 位于 VRAM `0x00000000` 即 `lfb`，
   此前每次 `need_mr` 都会把旧 `backbuffer` 覆写到活动前缓冲造成剧烈撕裂与残影）；
2. `nvg7x.c` / `nv43_3d.inc` 修正 `nvidia_wait_vblank()` 等待 VBlank 起始而非结束；
   `nv43_3d_configure()`、`nv43_3d_frame_present()` 与 `set_mode_ex()` 对 `NV_CRTC_CONFIG_REG`
   置位 `MMIO_START`（bit 0）并清除 `HSYNC_START`（bit 1），`frame_present()` 先写
   `NV_CRTC_START_REG` 再等待 `NV_PCRTC_INTR_0` bit 0 硬件 VBlank 锁存后才交换 `front_off`/`back_off`，
   销毁固定 `back_rt` 句柄时自动将扫描基址切回 `0x0`；`surf_upload_rect` 补齐 BAR1 回读排空，
   模糊半分辨率边距扩大至 `+2`；
3. `wm/compositor_gpu.c` 在硬件光标激活时抑制 GPU 软件光标与鼠标移动冗余全屏重绘，消除双光标拖影，
   同时避免背景三倍全屏重绘并支持拖出屏幕边缘窗口更新标题栏；`scripts/test_nv43.c` 补齐 `PCRTC_INTR_0`
   VBlank 锁存顺序、`NV_CRTC_CONFIG_REG` 与 `back_rt` 销毁扫描恢复回归断言。
v26A454a7 修复 v26A454a6 的 `kernel/ui_compat.c` 回归：恢复 `ui_update_hardware_cursor()` 仅判断
`g_hw_cursor_active`（移除误加的 `wm_gpu_compositor_is_active()` 早退），解决 NV43（6600LE）
点击启用 3D 加速后硬件光标停止更新且软件光标被抑制导致鼠标无法移动的问题。
v26A454b 优化 NV43 3D 帧率与显存上传：`nv43_3d.inc` 为顶点槽池（`vert_map`）与动态表面（`surf[i].map`）
缓存持久 BAR1 WC 映射避免每帧重复调用 `mmio_map_wc()`、`surf_upload_rect()` 改用 64 位 WC 写入、
`nv43_3d_wait_vblank_latch()` 同时监测 `PCRTC_INTR_0` 与 VGA `0x3DA` 上升沿缩短最坏等待；配合
`scheduler_compositor_entry()` VBlank 节拍修复与 `compositor_gpu.c` 顶栏/标题栏签名缓存显著缓解 3D 卡顿。

---

## 六、 构建配置与验证流程

### 6.1 方式 1：使用 DDK 独立构建（[sdk/ddk/pdv_driver.mk](../sdk/ddk/pdv_driver.mk)）

```makefile
DRIVER_NAME := mygpu
DRIVER_SRCS := mygpu.c
DRIVER_PDI  := mygpu.pdi
PDV_DDK_DIR := ../../../sdk/ddk
include $(PDV_DDK_DIR)/pdv_driver.mk
```

执行 `make` 后会生成 `build/mygpu.pdv`。

### 6.2 方式 2：集成进内核主构建系统

在 [Makefile](../Makefile) 的 `PDV_DRIVERS` 中追加驱动目录名（无论是显示类还是音频类 `.pdv`）：

```makefile
PDV_DRIVERS = vmwgfx mach64 nvg7x fdc ac97 ct4810 cmi8738 hdaudio \
              e1000 rtl8139 rtl8168 ar9280 mygpu
```

执行 `make all` 与 `make iso` 时会自动编译为 `build/pdevice/mygpu.pdv`，并由 [scripts/make_iso.sh](../scripts/make_iso.sh) 打包至光盘 `PDEVICE\` 以及离线安装器 `payload/PDEVICE\` 目录中。

### 6.3 桌面实测验证

1. 正常启动（不启用 `nopdv=1`），打开 **控制面板（`cpanel.pxe`）**：查看 **Active Driver**、**VRAM**、**Limits** 以及分辨率下拉列表与 `8 / 16 / 24 / 32-bit` 色深按钮启用状态是否随当前显卡实时变化（`16–32 MB` 显存下可选择 `1920x1080 @ 32-bit`）。
2. 切换不同分辨率时，确认下拉列表只出现 EDID 或固件声明的模式；VMware 由 SVGA 寄存器执行真实扫描输出切换。NVIDIA PCIe GPU（NV43/G7x/GP106 共用驱动；日志前缀统一为 `NVIDIA PCIe GPU`）、ATI Mach64 和普通 Limine LFB 在点击 Keep 后会把模式写入 Limine 配置并重启，以真实 GOP/VBE 扫描输出应用，不再把大画布缩放到旧帧缓冲。
3. 打开 **系统信息（`sysinfo.pxe`）**，确认 `VRAM` 容量、`Max WxH`、`Drv: Active/Fallback` 与 **Drivers (`.pdv`)** 列表正确，且反复点击 **Rescan `PDEVICE\`** 不会产生重复驱动条目。
4. 打开 **音乐播放器（`player.pxe`）**：验证 `.flac`/`.mp3` 连续播放时窗口无闪烁、音频无倒退回弹、执行 **Pause -> Play** 立即恢复不死机。
5. 使用 Limine 菜单的 `Safe Mode (Skip PDEVICE Drivers)`（`nopdv=1`）启动，验证无有效显卡驱动时色深仅可选 **`8-bit` / `16-bit`**（`24`/`32` 置灰禁用），分辨率列表来自 EDID/固件模式目录；目录完全缺失时才使用保守的 `800x600` / `1024x768`。
