# Pixel Neko OS 鸣谢与贡献者 / Credits & Contributors

本文档记录 Pixel Neko OS 的作者、贡献者及第三方开源致谢。
在系统中可通过 **「关于本机」→「鸣谢…」**（English：**About → Credits...**）查看同内容的内置二级页面。

系统本身以 **MIT License** 发布，详见根目录 [`LICENSE`](../LICENSE)。

---

## 1. 系统作者 / System Author

| 贡献者 | 说明 |
| :--- | :--- |
| **Virtual_Desktop** | Pixel Neko OS 作者：内核、桌面环境（窗口管理器、合成器、壁纸与国际化）、SDK 与 PXE 工具链。 |

## 2. 内置游戏与早期网络栈贡献 / Built-in Games & Early Networking

| 贡献者 | 说明 |
| :--- | :--- |
| **[TairitsuTeK](https://github.com/TairitsuTeK)**（`Tairitsu_tty`） | 基于 Pixel Neko OS 工具链开发的内置游戏：`2048`、飞行棋 `aerochess`、五子棋 `gomoku`、扫雷 `minesweeper`、黑白棋 `othello`、纸牌接龙 `solitaire` 等；以及早期网络栈部分初始代码。 |

上述内置游戏位于 `games/`（`2048`、`aerochess`、`gomoku`、`minesweeper`、`othello`、`solitaire` 六款），`puzzle`（数字推盘）位于 `apps/puzzle/`；均以 MIT 协议随项目分发。

## 3. 第三方开源组件 / Third-Party Open Source Components

本项目感谢以下第三方开源项目（仅列主要组件，完整清单、固定版本/Commit 与许可证全文见 [`docs/THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 以及随 ISO 分发的 `system/licenses/`）：

| 组件 | 用途 | 许可证 |
| :--- | :--- | :--- |
| [FreeType 2](https://github.com/freetype/freetype) | ClearType 级 TrueType 字体渲染（内核与 `libpxe`） | FreeType License (FTL) |
| [picolibc](https://github.com/picolibc/picolibc) | Ring 3 / POSIX 运行时 C 库 | BSD-3-Clause / newlib 逐文件宽松许可 |
| [mimalloc](https://github.com/microsoft/mimalloc) | Neko Browse 运行时内存分配器 | MIT |
| [libcpuid](https://github.com/anrieff/libcpuid) | `cpuz` 处理器检测工具（裁剪版） | BSD-2-Clause |
| [Limine](https://github.com/limine-bootloader/limine) | x86-64 UEFI / Legacy BIOS 引导加载程序 | BSD-2-Clause |
| [uACPI](https://github.com/uACPI/uACPI) | ACPI 命名空间与 S5 关机 | MIT |
| [LLVM libc++ / libc++abi / libunwind](https://github.com/llvm/llvm-project) | C++ 标准库运行时 | Apache-2.0 WITH LLVM-exception |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) | 浏览器 TLS 1.2/1.3 | Apache-2.0 |
| [QuickJS-NG](https://github.com/quickjs-ng/quickjs) | 浏览器 JavaScript 引擎 | MIT |
| [Lexbor](https://github.com/lexbor/lexbor) / [litehtml](https://github.com/litehtml/litehtml) | 浏览器 HTML/CSS 解析与布局 | Apache-2.0 / BSD-3-Clause |
| [curl](https://github.com/curl/curl) / [nghttp2](https://github.com/nghttp2/nghttp2) | HTTP/HTTPS 与 HTTP/2 | curl License / MIT |
| [Brotli](https://github.com/google/brotli) / [miniz](https://github.com/richgel999/miniz) / [libwebp](https://github.com/webmproject/libwebp) / [woff2](https://github.com/google/woff2) | 图像与压缩解码 | MIT / BSD-3-Clause |
| [plutovg](https://github.com/sammycage/plutovg) / [plutosvg](https://github.com/sammycage/plutosvg) | 矢量图形与 SVG 渲染 | MIT（含 FTL 派生文件） |
| [OpenH264](https://github.com/cisco/openh264) / [minimp4](https://github.com/lieff/minimp4) / [miniaac](https://buffering.party/software/miniaac/) / [minimp3](https://github.com/lieff/minimp3) | 视频播放器与音频解码 | BSD-2-Clause / CC0-1.0 / 0BSD / CC0 |
| [Noto Sans / Noto Sans SC / Noto Sans Mono](https://github.com/googlefonts/noto-fonts)（含 Noto Sans SC、Noto Sans Mono） | 系统 TrueType 字体 | SIL Open Font License 1.1 |
| [GNU Unifont](https://unifoundry.com/unifont/) / [Zpix](https://github.com/SolidZORO/zpix-pixel-font) | 点阵字库字形来源 | SIL Open Font License 1.1 |

## 4. 其他致谢 / Other Acknowledgements

- **数据与规范参考**：CCADB（`system/CAROOTS.PEM` 根证书信任库，CDLA-Permissive-2.0）；x86-64 硬件寄存器与显示时序参考资料（X.Org `xf86-video-mach64` / `xf86-video-nv`、Envytools）详见 `docs/THIRD_PARTY_NOTICES.md` 第 4 节。
- **宿主编译与镜像工具**：GCC / Clang、NASM、xorriso、FFmpeg、fontTools 等仅作为构建期工具使用，不进入目标内核映像。

---

## English Summary

- **System Author**: **Virtual_Desktop** — Pixel Neko OS kernel, desktop environment, SDK and PXE toolchain.
- **Built-in Games & Early Network Stack**: **[TairitsuTeK](https://github.com/TairitsuTeK)** (`Tairitsu_tty`) — built-in games developed on the Pixel Neko OS toolchain (`2048`, `aerochess`, `gomoku`, `minesweeper`, `othello`, `solitaire`, etc.) and part of the early network stack initial code.
- **Third-Party Open Source**: FreeType, picolibc, mimalloc, libcpuid, Limine and others. See [`docs/THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and `system/licenses/` for complete license texts.
- Pixel Neko OS is released under the **MIT License** (Copyright (c) 2026 Virtual_Desktop); see [`LICENSE`](../LICENSE).
