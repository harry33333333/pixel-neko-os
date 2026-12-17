## Pixel Neko OS v26A420a — Snow Neko

本版完成 `Aero_truetype.md` **Phase 1（TrueType ClearType 平滑字体引擎）** 全部核心能力，在 Ring 0 内核与 Ring 3 `libpxe` 统一引入纯整数定点 FreeType 2（FTL 许可）字体光栅化子系统与零拷贝物理页字体共享池，为后续现代主题与三层渐进式 Aero DWM 奠定清晰锐利的文字渲染基石（beta 分支预发布版，CI 构建并通过烟雾测试后将自动发布至 `v26A420a` 预发布）。

### 变更与新增内容

- **集成裁剪版纯整数 FreeType 2.13.3（FTL 宽松许可）**
  - 引入精简后的 `third_party/freetype/`（仅保留 `truetype`、`sfnt`、`smooth`、`autofit`、`base` 与 `ftlcdfil` 模块，严格移除 `GPLv2.TXT` 与所有非许可模块），通过 `third_party/freetype/neko/` freestanding 适配层与纯整数 x86-64 `ft_setjmp_x64.asm` 直接编译进 Ring 0 内核（`-mgeneral-regs-only`，零浮点指令）与 Ring 3 `libpxe` / `libpxec`。
  - 同步更新 `docs/THIRD_PARTY_NOTICES.md`、`system/licenses/freetype-FTL.txt`、`system/licenses/MANIFEST.tsv` 与 `scripts/license_scan.py`，合规扫描零违规通过。
- **Windows ClearType 级 TrueType 平滑渲染管线（`include/font_ttf_engine.h`, `include/font_gamma_lut.h`, `wm/font_ttf.c`）**
  - **v40 ClearType 亚像素微调与 CJK 自动微调**：拉丁与等宽字体启用 `FT_LOAD_TARGET_LCD`（v40 Subpixel Hinting），CJK 字体启用 `FT_LOAD_FORCE_AUTOHINT | FT_LOAD_TARGET_LIGHT` 保持横竖笔画均衡锐利。
  - **3× 水平子像素光栅化 + 5-Tap 能量守恒 FIR 滤波**：开启 `FT_LCD_FILTER_DEFAULT` 消除 LCD 子像素彩边；支持 RGB / BGR 子像素顺序、16bpp 自动回退灰度抗锯齿、8bpp 自动回退点阵字体。
  - **Gamma 1.8 线性光纯整数查表混合**：预计算 `g_font_srgb_to_lin[256]` 与 `g_font_lin_to_srgb[4096]` 整数 LUT，实现零浮点线性光通道混合与饱满清晰的文字边缘。
  - **字距微调（Kerning）、基线对齐、回退链与 Vista 柔光光晕**：支持 `NotoSans` → `NotoSansSC` → `FONT_CJK.FNT` 无缝回退链、`fonts.ini` 自定义 `ui_sans`/`ui_mono` 覆写、2048 槽开放寻址 LRU 字形缓存（512 KiB 零碎片位图池）与 `FONT_FLAG_GLOW` 标题白光晕。
- **物理页零拷贝字体共享与 Ring 0 / Ring 3 统一 API**
  - 启动期 `font_ttf_init()` 将 `system/fonts/*.ttf` 一次性装载进共享只读物理页池（约 4.5 MiB，远低于 8 MiB 预算），全系统多进程共享零重复占用。
  - 新增系统调用 `NEKO_SYSCALL_FONT_GET_SHM`（102）将只读 TTF 共享池映射至 Ring 3 固定虚拟地址 `NEKO_TTF_FONT_R3_VA`（`0x00006F1000000000`）。
  - 内核 `include/font.h` 新增 `font_draw_text_ttf()` / `font_measure_text_ttf()` 及主题路由开关；用户态 `sdk/include/pxe/gfx.h` 与 `sdk/libpxe/gfx_ttf.c` / `runtime_r0.c` 新增 `pxe_ttf_available()`、`pxe_draw_text_ttf()`、`pxe_text_width_ttf()`，同时保持 `PAL8` 与现有经典点阵界面 100% 向后兼容。
- **版本号更新至 `v26A420a`**
  - 同步更新 `Makefile`、`scripts/build_number.txt`、`include/version.h` 与 `README.md` 至 `26A420a`。
