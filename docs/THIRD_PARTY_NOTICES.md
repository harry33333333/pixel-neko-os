# Pixel Neko OS 第三方开源许可证与版权记录

本项目严格区分内核本体代码、外部第三方源码、仅作设计与规范参考的实现、
引导加载程序以及宿主构建工具。

## 1. 第三方源码与参考实现

### 1.1 随项目分发的第三方源码
| 源文件路径 (本项目) | 上游项目 | 上游分支 / Commit | 原始文件路径 | 原始版权声明 | 许可证类型 | 修改概要 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `drivers/acpi/uacpi/*` | uACPI | `master (2024+)` | `source/*` | (c) 2023-2024 uACPI Authors | MIT | 轻量 ACPI 命名空间遍历与 _S5 提取 |
| `apps/cpuz/libcpuid/*` | libcpuid | `master (0.8.2 snapshot, 2026-11-17)` | `libcpuid/*` | Copyright 2008 Veselin Georgiev and contributors | BSD-2-Clause | 裁剪 Windows/Linux 驱动、MSR 与 ARM 后端；增加 freestanding PXE libc shim、静态线程错误变量和无亲和性 Ring 0 构建 |
| `apps/vplayer/third_party/minimp4/*` | minimp4 | `master` | `minimp4.h` | Public Domain / CC0 1.0 | CC0-1.0 | 用于 Ring 3 视频播放器 MP4/MOV 解封装与 64 位偏移索引解析 |
| `apps/vplayer/third_party/openh264/*` | Cisco OpenH264 | `master` | `codec/{api,common,decoder}/*` | Copyright (c) 2013, Cisco Systems | BSD-2-Clause | 裁剪仅保留 H.264 解码器与 x86-64 NASM SIMD 汇编，通过 freestanding PXE libc/pthread/C++ shim 运行于 Ring 3 |
| `apps/vplayer/third_party/miniaac/maac.h` | [miniaac 1.0.1](https://buffering.party/software/miniaac/) | [vgmstream r2168, `d9875b1fff307e4759dfb85e49e3d5e6fb196f7c`](https://github.com/vgmstream/vgmstream/blob/d9875b1fff307e4759dfb85e49e3d5e6fb196f7c/src/coding/libs/maac.h) | `src/coding/libs/maac.h` | John Regan | 0BSD | 上游头文件未修改，仅引入此文件。支持单声道和双声道 AAC-LC；许可证同时打包到 `system/MAACLIC.TXT`。 |
| `apps/browser/third_party/mbedtls/*` | [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) | `v3.6.8` LTS（[`82e6999`](https://github.com/Mbed-TLS/mbedtls/commit/82e69999f91126589a28b70dd75b69fbcabe2711), 2026-11-12） | `library/*.{c,h}`, `include/mbedtls/*.h`, `include/psa/*.h` | Copyright The Mbed TLS Contributors | **Apache-2.0**（上游为 `Apache-2.0 OR GPL-2.0-or-later` 双许可，本项目显式仅选用 Apache-2.0；本目录 `LICENSE` 仅保留 Apache-2.0 全文） | 仅保留 TLS 1.2/1.3、X.509 与 PSA Crypto 运行库源码及头文件；裁剪 3rdparty、tests、programs、scripts、docs 与构建文件 |
| `apps/browser/third_party/miniz/*` | [miniz](https://github.com/richgel999/miniz) | `3.1.2`（[`77d0dce`](https://github.com/richgel999/miniz/commit/77d0dce8627735138c51770d1799a1ef48f2117d), 2026-07-01；官方发布 zip 合并版） | `miniz.c`, `miniz.h`, `LICENSE` | Copyright 2013-2014 RAD Game Tools and Valve Software; Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC | MIT | 原样使用上游 3.1.2 发布 zip 的单文件合并版，提供 deflate/inflate/gzip 解压 |
| `apps/browser/third_party/stb/*` | [stb](https://github.com/nothings/stb) | `master`（[`2186693`](https://github.com/nothings/stb/commit/21866938dc8288aec83f31bb02e655a0d3847cd7), 2026-12-11） | `stb_truetype.h`, `stb_image.h` | Copyright (c) 2017 Sean Barrett | MIT / Unlicense（双许可，任选其一） | 仅引入 TrueType 光栅化与图像解码两个单头文件，未修改 |
| `apps/browser/third_party/brotli/c/{common,dec,include/brotli}/*` | [Brotli](https://github.com/google/brotli) | `v1.2.1`（[`db24a98`](https://github.com/google/brotli/commit/db24a98aed38a16de78cc05ca15cdd8dc2a0d92d), 2026-10-21） | `c/common/*.{c,h}`, `c/dec/*.{c,h}`, `c/include/brotli/*.h` | Copyright (c) 2009, 2010, 2013-2016 by the Brotli Authors | MIT | 仅保留 Brotli 解码器及其 common/include 依赖；裁剪编码器、CLI、测试与语言绑定 |
| `apps/browser/third_party/lexbor/*` | [Lexbor](https://github.com/lexbor/lexbor) | `v2.7.0`（[`de30a79`](https://github.com/lexbor/lexbor/commit/de30a79397f8db1c22bce2fd5a792d84fd065762)） | `source/lexbor/{core,css,dom,encoding,engine,html,ns,ports,punycode,selectors,style,tag,unicode,url,utils}/*`, `LICENSE`, `NOTICE` | Copyright 2018-2026 Alexander Borisov | Apache-2.0 | 仅保留 Lexbor 2.x 源码树；该版本公共头文件与实现位于同一目录（无独立 `include/lexbor`）；裁剪 examples、benchmarks、test、utils、packaging、images |
| `apps/browser/third_party/quickjs/*` | [QuickJS-NG](https://github.com/quickjs-ng/quickjs) | `v0.18.0`（[`d7215b0`](https://github.com/quickjs-ng/quickjs/commit/d7215b0ad3fc2c562e8317fd9bca058fd4863804), 2026-11-01） | `quickjs.c`, `quickjs.h`, `dtoa.{c,h}`, `libregexp*`, `libunicode*`, `cutils.h` 及必需内部头文件 | Copyright (c) 2017-2026 Fabrice Bellard; Copyright (c) 2017-2024 Charlie Gordon; Copyright (c) 2023-2026 Ben Noordhuis; Copyright (c) 2023-2026 Saúl Ibarra Corretgé | MIT | 仅保留嵌入式 JS 引擎核心及必需内部头文件；裁剪 qjs/qjsc/quickjs-libc、测试与文档。上游 v0.18.0 已无 `cutils.c` 与 `VERSION`，`VERSION` 文件为本项目写入的供应商标记 `0.18.0` |
| `system/fonts/NotoSans-Regular.ttf` | [Noto Sans](https://github.com/googlefonts/noto-fonts) | `main`（[`ffebf8c`](https://github.com/googlefonts/noto-fonts/commit/ffebf8c1ee449e544955a7e813c54f9b73848eac), 2026-12-14 快照） | `hinted/ttf/NotoSans/NotoSans-Regular.ttf` | Copyright 2018 The Noto Project Authors | SIL Open Font License 1.1（全文见 `system/fonts/NotoSans-OFL.txt`） | 原样使用 Noto Sans Regular 用于 Neko Browse v2 的 TrueType 英文渲染；中文仍回退内核共享 CJK 点阵字体 |

### 1.2 FreeBSD 设计与规范参考（非第三方源码）

本项目的 `usb_core.c`、`usb_hub.c`、`usb_hid.c`、`usb_ehci.c` 和
`usb_xhci.c` 在接口与时序设计上参考了 FreeBSD 13.2、USB 规范及
xHCI/EHCI 规范。实现为本项目面向 freestanding 内核独立编写，无上游
FreeBSD 源代码衍生；这些文件不应作为 FreeBSD 移植代码或 BSD-2-Clause
衍生组件分发。

### 1.3 浏览器根证书信任库（CCADB 公开数据，非第三方源码）

`system/CAROOTS.PEM` 由 `scripts/gen_caroot.py` 从 Common CA Database
（CCADB，`https://ccadb.org`）公开报告生成，内容为纯 PEM 根证书串联。
生成规则：CCADB `Certificate Record Type = Root Certificate`、至少被
Apple / Google Chrome / Microsoft / Mozilla 任一根计划标记为 `Included`、
具有 `Server Authentication` 信任位、生成日处于 `Valid From` 与
`Valid To` 之间，且 CCADB `AllCertificatePEMsCSVFormat` 提供对应 PEM。
当前快照（2026-12-14）共 206 张根证书，323,474 字节，覆盖 ISRG Root X1/X2、
DigiCert、GlobalSign、Google Trust Services (GTS)、Amazon、Sectigo、Microsoft
等主流根 CA。

- 数据来源：CCADB `AllCertificateRecordsCSVFormatV5` 与
  `AllCertificatePEMsCSVFormat`（`https://ccadb.my.salesforce-sites.com/ccadb/`）。
- 许可证：CCADB 当前官方数据使用条款
  （`https://www.ccadb.org/rootstores/usage`）规定数据以
  **CDLA-Permissive-2.0**（Community Data License Agreement – Permissive 2.0）
  发布，允许使用、修改与再分发；CCADB 要求再分发或用于衍生作品时署名
  Common CA Database (CCADB)，该协议要求共享数据时随附协议文本（全文见下）。
  `network_plan.md` 原先登记的 CC0 / Public Domain 已与当前官方条款不符，
  此处以 CCADB 官方条款为准；该许可为宽松数据许可，不属于 GPL/LGPL。
- 署名：Data derived from the Common CA Database (CCADB), https://ccadb.org.

CDLA-Permissive-2.0 全文：

```text
Community Data License Agreement - Permissive - Version 2.0

This is the Community Data License Agreement - Permissive, Version 2.0 (the "agreement"). Data Provider(s) and Data Recipient(s) agree as follows:

1. Provision of the Data

1.1. A Data Recipient may use, modify, and share the Data made available by Data Provider(s) under this agreement if that Data Recipient follows the terms of this agreement.

1.2. This agreement does not impose any restriction on a Data Recipient's use, modification, or sharing of any portions of the Data that are in the public domain or that may be used, modified, or shared under any other legal exception or limitation.

2. Conditions for Sharing Data

2.1. A Data Recipient may share Data, with or without modifications, so long as the Data Recipient makes available the text of this agreement with the shared Data.

3. No Restrictions on Results

3.1. This agreement does not impose any restriction or obligations with respect to the use, modification, or sharing of Results.

4. No Warranty; Limitation of Liability

4.1. All Data Recipients receive the Data subject to the following terms:

THE DATA IS PROVIDED ON AN "AS IS" BASIS, WITHOUT REPRESENTATIONS, WARRANTIES OR CONDITIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED INCLUDING, WITHOUT LIMITATION, ANY WARRANTIES OR CONDITIONS OF TITLE, NON-INFRINGEMENT, MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.

NO DATA PROVIDER SHALL HAVE ANY LIABILITY FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING WITHOUT LIMITATION LOST PROFITS), HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE DATA OR RESULTS, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGES.

5. Definitions

5.1. "Data" means the material received by a Data Recipient under this agreement.

5.2. "Data Provider" means any person who is the source of Data provided under this agreement and in reliance on a Data Recipient's agreement to its terms.

5.3. "Data Recipient" means any person who receives Data directly or indirectly from a Data Provider and agrees to the terms of this agreement.

5.4. "Results" means any outcome obtained by computational analysis of Data, including for example machine learning models and models' insights.
```

### 1.4 OpenBSD / FreeBSD `urtw(4)` 规范参考（非第三方源码）

本项目 `net/wifi/` 的 Realtek RTL8187L + RTL8225/z2 驱动在寄存器定义、
射频校准与收发时序设计上参考了 OpenBSD 与 FreeBSD 的 `urtw(4)` 驱动
（OpenBSD 为 ISC 许可，FreeBSD 为 BSD-2-Clause 许可）。相关实现为面向
freestanding 内核独立编写的 C11 驱动，**未复制、未移植、未链接**任何上游
源码；这些文件不应作为 OpenBSD/FreeBSD 移植代码或 ISC/BSD-2-Clause
衍生组件分发。本项目不参考、不引入 GPLv2 许可的 Linux `rtl8187` 驱动源码。

参考来源：

- `https://github.com/openbsd/src/blob/master/sys/dev/usb/if_urtw.c`
- `https://github.com/openbsd/src/blob/master/sys/dev/usb/if_urtwreg.h`
- `https://github.com/freebsd/freebsd-src/blob/main/sys/dev/usb/wlan/if_urtw.c`
- `https://github.com/freebsd/freebsd-src/blob/main/sys/dev/usb/wlan/if_urtwreg.h`
- `https://github.com/freebsd/freebsd-src/blob/main/sys/dev/usb/wlan/if_urtwvar.h`

### 1.5 Neko Browse v3 与 SDK 运行时（26A410a 新增）

以下组件自 26A410a 起进入 `apps/browser/third_party/`、`sdk/libc/`、
`sdk/libcxx/` 与 `system/fonts/`。完整许可证文本收录在 `system/licenses/`
（由 `system/licenses/MANIFEST.tsv` 逐项登记）并随 ISO 分发；
`scripts/license_scan.py` 负责核对目录、许可证文件与禁用许可证。

| 源文件路径 (本项目) | 上游项目 | 上游分支 / Commit | 原始文件路径 | 原始版权声明 | 许可证类型 | 修改概要 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `apps/browser/third_party/litehtml/*` | [litehtml](https://github.com/litehtml/litehtml) | `master`（[`827f3b0`](https://github.com/litehtml/litehtml/commit/827f3b0799907ff2fbcf96b853a091e18e938313)，2026-12-14） | `include/**`, `src/**`, `LICENSE`, `README.md` | Copyright (c) 2013, Yuri Kobets (tordex) | BSD-3-Clause | 仅保留样式/布局引擎源码与头文件；移除自带 gumbo 解析器、CMake、测试和文档；为 picolibc/PXE 做可移植性小改（不依赖 locale 的数值格式化、URL 处理等）。许可证全文见 `system/licenses/litehtml.txt`。 |
| `apps/browser/third_party/plutovg/*` | [plutovg](https://github.com/sammycage/plutovg) | `v1.3.3`（[`bbd91f0`](https://github.com/sammycage/plutovg/commit/bbd91f0d06a71491691b36330f29dffa4af87ccf)） | `include/**`, `source/**`, `LICENSE`, `README.md` | Copyright (c) 2020-2026 Samuel Ugochukwu；FreeType 派生部分见 `source/FTL.TXT` | MIT（库本体）；`source/plutovg-ft-{math,raster,stroker}.c`、`plutovg-ft-{math,raster,stroker,types}.h` 与 `source/FTL.TXT` 为 **FreeType License（FTL）** | 仅保留库源码、头与许可证/README。FTL 派生文件为上游可选字体光栅器，经维护者 2026-12-15 批准保留并登记为宽松非 copyleft 例外（不属于 GPL/LGPL/MPL）；许可证全文见 `system/licenses/plutovg-FTL.TXT` 与 `plutovg.txt`。`plutovg-stb-*.h` 属 stb 的 MIT/Unlicense 双许可。 |
| `apps/browser/third_party/plutosvg/*` | [plutosvg](https://github.com/sammycage/plutosvg) | `v0.0.8`（[`fd8a080`](https://github.com/sammycage/plutosvg/commit/fd8a080b3d0bccc41f1ae708d3785e7f08398a58)） | `source/**`, `LICENSE`, `README.md` | Copyright (c) 2020-2026 Samuel Ugochukwu | MIT | 仅保留库源码、头与许可证/README；复用已入库的 plutovg，移除示例与构建文件。 |
| `apps/browser/third_party/libwebp/*` | [libwebp](https://github.com/webmproject/libwebp) | `v1.5.0`（[`a4d7a71`](https://github.com/webmproject/libwebp/commit/a4d7a715337ded4451fec90ff8ce79728e04126c)） | `src/**`, `COPYING`, `README.md`（`PATENTS` 另收于 `system/licenses/`） | Copyright (c) 2010, Google Inc. All rights reserved. | BSD-3-Clause（附 PATENTS 专利授权） | 仅保留解码器源码与许可证/README；移除编码工具、示例、测试、构建系统与语言绑定。上游 `PATENTS` 未放入 vendor 目录，副本为 `system/licenses/libwebp-PATENTS.txt`。 |
| `apps/browser/third_party/woff2/*` | [woff2](https://github.com/google/woff2) | `v1.0.3`（[`4edca8e`](https://github.com/google/woff2/commit/4edca8e204ce91eb79a0d4064a3801c075bb971e)） | `include/woff2/*.h`, `src/**`, `LICENSE`, `README.md` | Copyright (c) 2013-2017 by the WOFF2 Authors. | MIT | 仅保留解码器及公共头；移除编码工具、测试和 Brotli 子模块（复用已入库的 Brotli）；保留源码未修改。 |
| `apps/browser/third_party/libunibreak/*` | [libunibreak](https://github.com/adah1972/libunibreak) | `libunibreak_6_1`（[`304585d`](https://github.com/adah1972/libunibreak/commit/304585d8e2d63187507368d612c3d5fff1486368)） | `include/**`, `src/**`, `LICENCE`, `README.md` | Copyright (C) Wu Yongwei; Copyright (C) Tom Hacohen; Copyright (C) Petr Filipsky; Copyright (C) Andreas Röver | Zlib | 仅保留断行/字素簇库源码、头文件与许可证；移除测试、文档和 autotools 构建文件。 |
| `apps/browser/third_party/curl/*` | [libcurl](https://github.com/curl/curl) | `8.24.0` 官方发布 tarball（SHA-256 `879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4`，2026-12-09） | `include/curl/*.h`, `lib/**`, `COPYING`, `RELEASE-NOTES`, `README.neko.md` | Copyright (c) 1996 - 2026, Daniel Stenberg, and many contributors | curl License（MIT 风格）；`inet_ntop.c`、`inet_pton.c`、`vssh.c` 另有 ISC 声明 | 仅保留公共头、lib 源码、curl 许可证与发布说明；移除 tests、docs、src 工具与构建系统。浏览器只用 `apps/browser/net/curl_config.h` 选定的源文件，`lib/vssh` 不参与编译；本目录文件未修改。 |
| `apps/browser/third_party/nghttp2/*` | [nghttp2](https://github.com/nghttp2/nghttp2) | `v1.71.0` 官方发布 tarball（SHA-256 `0cdd35ecec77919b4b7b245f87fe8d2216e3d62da854eb0838c594ff058042fc`，2026-11-02） | `lib/**`, `COPYING`, `README.neko.md` | Copyright (c) 2012, 2014, 2015, 2016 Tatsuhiro Tsujikawa; Copyright (c) 2012, 2014, 2015, 2016 nghttp2 contributors | MIT | 仅保留库源码与公共头；`lib/includes/nghttp2/nghttp2ver.h` 由上游模板按 1.71.0 生成；移除 tests、examples、src、third-party、doc 与构建文件。 |
| `sdk/libc/picolibc/*` | [picolibc](https://github.com/picolibc/picolibc) | `1.8.10` 官方 release tarball（newlib 4.3.0） | `cmake/**`, `newlib/**`, `picocrt/**`, `scripts/**`（已移除 AGPL 脚本）, `semihost/**`, `CMakeLists.txt`, `meson.build`, `meson_options.txt`, `cross.tmpl`, `picolibc.*.in`, `README.md`, `COPYING.picolibc`, `COPYING.NEWLIB` | Copyright 2019 Keith Packard; Copyright 2020 The Newlib Project（逐文件见许可证索引） | BSD-3-Clause 及 newlib 逐文件宽松许可 | 裁剪 `test/`（含 GPL 测试文件）、`COPYING.GPL2`、AGPL 辅助脚本 `scripts/GeneratePicolibcCrossFile.sh`、find-copyright/make-copyrights、hello-world、zephyr、.github、doc 等；保留的许可证索引原文提及被删除的违禁文件（见 `sdk/libc/README.md`）。PXE 系统调用桩 `sdk/libc/pxe/` 为本项目自有代码。 |
| `sdk/libcxx/llvm/libcxx/*`, `sdk/libcxx/llvm/libcxxabi/*`, `sdk/libcxx/llvm/libunwind/*` | [LLVM libc++ / libc++abi / libunwind](https://github.com/llvm/llvm-project) | `llvmorg-19.1.7` | 各组件 `include/**`, `src/**`, `LICENSE.TXT`（libcxx 另含 `CREDITS.TXT`） | The LLVM Project（版权与贡献者见 `CREDITS.TXT` 与源文件头） | Apache-2.0 WITH LLVM-exception（`LICENSE.TXT` 另含旧版 UIUC/MIT 双许可说明） | 裁剪 tests、benchmarks、docs、examples；保留 C++ 标准库、ABI 与栈展开实现以及许可证。`sdk/libcxx/pxe/`、`sdk/libcxx/include/` 为项目自有适配层。 |
| `apps/browser/third_party/mimalloc/*` | [mimalloc](https://github.com/microsoft/mimalloc) | `v3.7.2`（[`d152301`](https://github.com/microsoft/mimalloc/commit/d152301e379fd5040408a9a1f60b4b0db9811ab4)，2026-11-30） | `include/**`, `src/**`, `LICENSE`, `readme.md`, `SECURITY.md`, `README.neko.md`, `neko-pxe.patch` | Copyright (c) 2018-2025 Microsoft Corporation, Daan Leijen；本地新增/修改文件见 `README.neko.md` | MIT | 仅保留库头文件、源码与许可证/README/SECURITY；裁剪 docs、test、bin、contrib、cmake、CMakeLists 等。`MI_MALLOC_VERSION 30702`。**本地修改**：新增 `src/prim/pxe/prim.c`（PXE VM_MAP 虚拟内存后端），对 `src/prim/prim.c`、`src/prim/prim-tls.c` 做小型 PXE 适配补丁；`neko-pxe.patch` 汇总三处本地源码改动，`README.neko.md` 记录来源与差异（本地新增/修改文件按项目自有代码处理）。许可证全文见 `system/licenses/mimalloc.txt`。 |
| `system/fonts/NotoSansSC-Regular.ttf`, `system/fonts/NotoSansSC-Bold.ttf`, `system/fonts/NotoSansSC-OFL.txt`, `system/fonts/gb8105-chars.txt` | [Noto Sans SC](https://github.com/google/fonts/tree/main/ofl/notosanssc) | Google Fonts `main`（[`a85815a`](https://github.com/google/fonts/commit/a85815a42757630ce188fdad368c2dfc444d4773)，`NotoSansSC[wght].ttf` 2.004-H2） | `ofl/notosanssc/NotoSansSC[wght].ttf`, `ofl/notosanssc/OFL.txt` | Copyright 2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source' | SIL OFL 1.1（完整全文见 `system/fonts/NotoSansSC-OFL.txt` 与 `system/licenses/NotoSansSC.txt`） | 由 `scripts/subset_fonts.py` 用 fontTools 先裁剪可变字体再实例化为静态 wght=400/700：覆盖《通用规范汉字表》8105 字 + GB2312 + 常用标点/符号/全角 ASCII；字体名保留为 Noto Sans SC Regular/Bold。`gb8105-chars.txt` 为裁剪所用字表（取自 iDvel 字表仓库 commit `4414089`），随字体一并提供以便审计。 |
| `system/fonts/NotoSans-Bold.ttf` | [Noto Sans](https://github.com/googlefonts/noto-fonts) | `main`（[`c971829`](https://github.com/googlefonts/noto-fonts/commit/c971829a87e7920f960e7277c3dafd9bedd3c601)，2022-06-07；与既有 NotoSans-Regular.ttf 同一来源） | `hinted/ttf/NotoSans/NotoSans-Bold.ttf` | Copyright 2018 The Noto Project Authors | SIL OFL 1.1（全文见 `system/fonts/NotoSans-OFL.txt`） | 原样使用上游 hinted 静态 Bold（版本 2.008），未修改；补足 26A410a 的西文粗体。 |
| `system/fonts/NotoSansMono-Regular.ttf`, `system/fonts/NotoSansMono-OFL.txt` | [Noto Sans Mono](https://github.com/googlefonts/noto-fonts) | 字体：`main`（[`326a408`](https://github.com/googlefonts/noto-fonts/commit/326a408bd3657d082c9af9ebd63e9e1bed599d10)，2022-03-22）；OFL 文本：[google/fonts `097bc1b`](https://github.com/google/fonts/commit/097bc1b8c04c3224087c2ae95f7a923859b778cf) | `hinted/ttf/NotoSansMono/NotoSansMono-Regular.ttf`；`ofl/notosansmono/OFL.txt` | 字体：Copyright 2022 The Noto Project Authors；OFL 文本：Copyright 2022 The Noto Project Authors | SIL OFL 1.1（全文见 `system/fonts/NotoSansMono-OFL.txt` 与 `system/licenses/`） | 原样使用上游 hinted 静态 Regular（版本 2.007），未修改；为 `monospace / Consolas / Menlo` 等族名提供回退字体。 |
| `apps/browser/third_party/fake-indexeddb/*` | [fake-indexeddb](https://github.com/dumbmatter/fakeIndexedDB) | npm `fake-indexeddb@6.2.9`（tarball shasum `137b8c54d76f61ecbc45d8703cbf0ffa753ab056`） | `LICENSE`, `package.json`, `auto/index.js`, `build/cjs/**`（另含本项目生成的 `dist/neko-fake-indexeddb.js`、构建/校验脚本与说明） | Copyright Jeremy Scheff and contributors（上游 LICENSE 为 Apache-2.0 全文） | Apache-2.0 | 保留 npm 包中的 `auto/index.js` 与 `build/cjs/**`，用 `tools/build_bundle.mjs` 合并为单个经典 IIFE 脚本 `dist/neko-fake-indexeddb.js` 供 QuickJS 运行时预编译成字节码；上游 JS 未修改。许可证另见 `system/licenses/fake-indexeddb-LICENSE.txt`。 |
| `third_party/freetype/*` | [FreeType 2](https://github.com/freetype/freetype) | `VER-2-13-3`（[`42608f7`](https://github.com/freetype/freetype/commit/42608f77f20749dd6ddc9e0536788eaad70ea4b5)） | `include/**`, `src/{base,truetype,sfnt,smooth,autofit}/*`, `docs/FTL.TXT`（以 `FTL.TXT` 保留） | Copyright (C) 1996-2024 by David Turner, Robert Wilhelm, and Werner Lemberg | **FreeType License (FTL)**（上游为 FTL / GPLv2 双许可，本项目显式仅选用宽松非 copyleft 的 FTL 并已移除 `GPLv2.TXT`；全文见 `third_party/freetype/FTL.TXT` 与 `system/licenses/freetype-FTL.txt`） | 仅保留 TrueType、SFNT、Smooth AA/LCD（5-tap FIR）与 Auto-fitter 核心纯整数定点模块；新增 `neko/` freestanding 适配配置，用于 Ring 0 内核与 Ring 3 `libpxe` 的 ClearType 级 TrueType 字体渲染。 |

## 2. 引导与公共库组件
- **Limine Bootloader v8.x**：BSD-2-Clause。二进制打包进 Hybrid ISO 的 EFI/BOOT 与 boot/limine 目录，保留 LICENSE 于光盘文档中。
- **minimp3**：CC0 / MIT 许可证。保留于 `drivers/audio/minimp3.h`。
- **GNU Unifont (v16.0.02)**：SIL Open Font License 1.1 / GPLv2+ with Font Exception 双重许可。本项目仅依据 **SIL OFL 1.1** 使用其 16×16 点阵字形生成 `system/FONT_CJK.FNT` 与 `include/cjk_font_core.h`。
- **Zpix (最像素, v3.3.0)**：SIL Open Font License 1.1 (`https://github.com/SolidZORO/zpix-pixel-font`)。用于生成 12×12 小号中文点阵字形至 `system/FONT_CJK.FNT` 与 `include/cjk_font_core.h`。
- **Rime 核心引擎设计参考 (librime)**：BSD-3-Clause 许可（Copyright (c) 2014, RIME Developers，`https://github.com/rime/librime`）。`wm/ime.c` 与 `scripts/gen_ime_dict.py` 的拼音音节分词图（DAG）与维特比整句组词模型参考自 librime 设计（独立 C11 freestanding 实现，未直接编译链接上游 C++ 源码）。
- **Rime 朙月拼音基础词库与八股文频率模型 (`rime-luna-pinyin`, `rime-essay`)**：LGPL-3.0 许可（RIME Developers，`https://github.com/rime/rime-luna-pinyin`、`https://github.com/rime/rime-essay`）。由 `scripts/gen_ime_dict.py` 预编译为系统外部数据词库文件 `system/IME.PNY` 及 `include/ime_core.h`。
- **OpenCC 繁简转换映射表 (`TSCharacters.txt`, `TSPhrases.txt`)**：Apache-2.0 许可（BYVoid/OpenCC，`https://github.com/BYVoid/OpenCC`）。构建期用于将朙月拼音与八股文数据统一转换并筛选为匹配 `FONT_CJK.FNT` 的简体中文词条。
- **Noto Sans / Noto Sans SC / Noto Sans Mono**：SIL Open Font License 1.1。授权来源与固定 commit 见 §1.5 与 `system/licenses/`；26A410a 起 Noto Sans SC Regular/Bold 以矢量 TrueType 子集随 `system/fonts/` 分发。

## 3. 宿主编译与镜像生成工具（不打入目标内核映像）
- **GCC / Clang**：GPLv3 / Apache 2.0 with LLVM Exception。仅作为交叉构建工具，生成的目标代码不具传染性。
- **NASM**：BSD-2-Clause。
- **xorriso**：GPLv3。仅用于宿主制作 ISO 镜像，工具源码不进入系统运行时。
- **FFmpeg**：仅由 Actions 在宿主生成 AAC-LC 测试音频，不进入目标代码或发布镜像。
- **fontTools 4.x**：MIT 许可（`https://github.com/fonttools/fonttools`），仅作为宿主构建工具由 `scripts/subset_fonts.py` 调用，不进入目标镜像。
- **web-platform-tests 子集**：BSD-3-Clause 许可。仅由 `scripts/wpt_run.py` 在 CI 宿主上运行，测试用例不提交进仓库也不进入 ISO；许可证文本见 `system/licenses/wpt-LICENSE.md`。

## 4. Display timing reference implementations

The ATI Mach64 CRTC/PLL and NVIDIA G7x PCRTC/VPLL register sequences were
implemented against the X.Org `xf86-video-mach64` and `xf86-video-nv` reference
drivers. The NV43 2D engine and ARGB cursor also reference `xf86-video-nv`
for chip initialization and [Envytools](https://github.com/envytools/envytools)
(MIT) for register and method definitions. The Pixel Neko implementations are
freestanding and do not link either X.Org driver or Envytools.

- `xf86-video-mach64`: Copyright 1997-2004 Marc Aurele La France; Copyright
  1999-2000 ATI Technologies Inc., Precision Insight, Inc. and VA Linux
  Systems Inc.

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files, to deal in the
  Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
  IN THE SOFTWARE.

- `xf86-video-nv`: Copyright 1993-2003, 2007-2010 NVIDIA Corporation and
  contributors.

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files, to deal in the
  Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
  IN THE SOFTWARE.

Reference sources:

- `https://github.com/X11Libre/xf86-video-mach64`
- `https://github.com/X11Libre/xf86-video-nv`

### 4.1 Atheros AR9280 initialization tables

The AR9280 MAC/baseband/RF modal and common initialization tables used by
`drivers/pdv/ar9280/ar9280_initvals.h`, and the register programming sequence in
`drivers/pdv/ar9280/ar9280.c`, are derived from the OpenBSD `athn(4)` driver
(`sys/dev/ic/ar9280reg.h`, `sys/dev/ic/ar9280.c`, `sys/dev/ic/ar5008.c` and
`sys/dev/ic/athn.c`):

- Copyright (c) 2009 Damien Bergamini <damien.bergamini@free.fr>
- Copyright (c) 2008-2009 Atheros Communications Inc.

  Permission to use, copy, modify, and/or distribute this software for any
  purpose with or without fee is hereby granted, provided that the above
  copyright notice and this permission notice appear in all copies.

  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

Reference source: `https://github.com/openbsd/src/tree/master/sys/dev/ic`.
Only the permissively licensed initialization data and hardware programming
sequence are used; the Pixel Neko PDV is freestanding and does not link any
OpenBSD kernel code.

## 5. 硬件洁净室参考（无第三方代码）

本项目 26A450a 引入的 Tier 2（Neko Crystal）GPU 实时模糊合成后端完全为洁净室实现，未复制、未移植、未链接任何上游驱动源码，尤其不包含任何 GPL / LGPL 代码：

- **NVIDIA NV40 / NV43 3D 管线**（`drivers/pdv/nvg7x/nv43_3d.inc`、`drivers/pdv/nvg7x/nv43_shaders.h`）：NV40 寄存器与 FIFO 方法编号、NV40 FP30 微码指令编码、顶点/纹理格式及线性 NPOT 纹理约束等硬件接口信息，参考 [Envytools](https://github.com/envytools/envytools)（MIT 许可）公开的逆向硬件文档规范、X.Org `xf86-video-nv`（MIT）的既有 2D/显示时序参考（见第 4 节），并用 Mesa NV30/NV40 状态代码（MIT）交叉核对了合法方法白名单。4 段 FP30 预汇编微码（`fp_solid`、`fp_tex_tint`、`fp_blur_separable`、`fp_crystal_glass`）、64×64 圆角/高光图集、4-Pass 可分离高斯模糊流水线与离屏回读自检均为本项目独立编写的纯整数代码。
- **VMware SVGA3D**（`drivers/pdv/vmwgfx/svga3d.inc`、`drivers/pdv/vmwgfx/svga3d_shaders.h`）：依据 VMware 公开的 **MIT 许可** SVGA3D 硬件规范（Legacy `SVGA_3D_CMD_*` 接口与 GBObjects / MOB / STDU 接口、DX9 SM2.0 着色器字节码格式）独立实现；5 段 DX9 SM2.0 字节码着色器（1 个直通顶点着色器 + 4 个像素着色器）由本项目以整数 token 手工构造，未使用外部着色器编译器产物或第三方源码。
- **能力门控与故障隔离**：上述两个后端仅在各自的离屏 3D 自检（含真实模糊 Pass + `crystal_glass` 合成回读）全部通过后，才向合成器上报 `PDV_GFX_CAP_DWM_BLUR` 并启用 `Neko Crystal` / `VMware SVGA 3D` 名称；任何 FIFO 超时、校验失败或中断故障都会清零全部 3D DWM 能力并安全回退至 2D（`VMware SVGA II (3D Fallback)` 或 NV43 2D/光标路径）与 Tier 1 `Neko Basic`。
- **v26A452a–v26A454b 的合成器、驱动与播放器修复**（SVGA3D 整数像素中心、NV43 NV40_3D scissor 裁剪 / RAMHT DMA 句柄 / 全 MRT 表面 pitch 与静态寄存器初始化 / FP30 目的寄存器 / VP COL1 映射 / 2D 故障恢复与 SMP 序列化、Tier 2 光标 / 标题栏 z 序 / 顶栏图标 / 音量面板 / 关机提示 / 虚线边框、窗口缩放预览、AR9280 PDV 与 EEPROM/NF 校准、控制面板异步 Wi-Fi 扫描轮询、Wi-Fi 状态持锁快照死锁修复、AR9280 TX/速率/MAC 定时与软件 CCMP/GTK、Wi-Fi 连接状态位与 ICMP ping 验证、Wi-Fi 扫描缓存/WPA1-RSN 解析顺序修复、RSN PRF 缓冲区越界 / KEK 推导修复、NV43 3D DMA_FENCE 槽位与 DMA 对象修正、AR9280 EEPROM TX 功率校准 / CCMP 成对与组密钥重放窗口拆分 / 组播 BSSID 过滤、NV43 3D 的 RAMHT `NV01_NULL_CLASS` handle 0 注册与 `DMA_FENCE` 绑定、NV43 3D `TRANSFORM_TIMEOUT` 高 16 位 VP 寄存器数修正、NV43 3D `TEX_FORMAT` 必备 bit15 / 0x8000 修正、NV43 3D `TEX_FILTER` 必备 bit13 / 0x2000 修正、NV43 PGRAPH 3D 上下文默认寄存器初始化 / 引擎复位前 PFIFO+PGRAPH 静默 / FP30 `COND_TR` 与 `NONE_SRC` 修正 / `RENDER_ENABLE`·`ENGINE`·`DEPTH_CONTROL`·属性路由与 `FP_REG_CONTROL` 初始化 / 分辨率切换 `blur_ready` 保持、NV43 FP30 小端原生字序修正 / 256B FP 地址对齐 / 窗口空间直通 `ENGINE=0x103` 与 `VIEWPORT_SCALE_W=1.0f` / 顶点缓存失效 `0x1710`·`0x1718` 与 NV40 静态寄存器对齐、NV43 硬件 PGRAPH `ctxprog` 同步 `USER_LOAD` 初始化非 MMIO 3D 管线 RAM `0x800001` 与 3 组顶点着色器 SRAM `0x800041` / `0x40008C=0xE0DE8055` / `0x0032E0=0x2000` / `NV43_3D_INST` 修正为 `{0x00004097,0,0,0,0}` / 移除未定义方法 `0x1FEC`·`0x1D84` / FP 绑定 `TEX_CACHE_CTL` 刷新 / FP30 末尾 `END` 指令 / BAR1 回读排空与自检 RT 哨兵诊断、NV43 3D 实机拖影与撕裂修复：禁止 Tier 2 激活时 `ui_compat.c` 将陈旧 CPU `backbuffer` 覆写到 LFB/VRAM `0x0`、`NV_CRTC_CONFIG_REG` 启用 VSYNC 锁存并清除 `HSYNC_START`、先写 `NV_CRTC_START_REG` 再等 `PCRTC_INTR_0` 硬件 VBlank 锁存后交换前后缓冲、硬件光标激活时抑制 GPU 双重软件光标重影、销毁 `back_rt` 切回 Basic 时恢复扫描基址 `0x0`、补齐 `surf_upload_rect` BAR1 回读排空与模糊边缘 pad 及去除背景三倍重绘、修复 v26A454a6 `ui_update_hardware_cursor()` 误加 `wm_gpu_compositor_is_active()` 早退导致开启 3D 后硬件光标冻结的回归、v26A454b 修复 Tier 2 合成器 VBlank 双重节拍降帧、NV43 持久 BAR1 WC 顶点/表面映射与 64 位上传及 `PCRTC_INTR_0`+VGA `0x3DA` 双信号 VBlank 锁存、顶栏/标题栏叠加层签名缓存与 2px 边框精简、以及 `vplayer`/OpenH264 异步 `ppDst` 栈覆写 `#PF` 修复与信号量/线程 join 同步修复）同样为项目自有实现或在既有 BSD-2-Clause OpenH264 模块内的缺陷修正，未引入新的第三方代码或素材；AR9280 初始化表与 TX 功率校准算法来源见 §4.1，NV4x null 对象、PGRAPH 3D `ctxprog` 与上下文寄存器、FP30 编码、TEX_FORMAT/TEX_FILTER 编码与 RAMHT 布局参考见第 5 节。

## 6. 项目自有资产（MIT 许可）

以下资产均为项目自有原创产物，不含第三方受版权保护的素材，随项目以 **MIT License**（`Copyright (c) 2026 Virtual_Desktop`）发布：

- **默认壁纸 `system/wallpapers/neko_aurora.png`**：1920×1200、24-bit RGB PNG（2,288,225 字节），粉蓝丝绸极光与晶体折射光点主题，用于 `Neko Crystal` / `Neko Basic` 内置主题的默认桌面背景。
- **系统开关机音效 `system/sounds/startup.wav`（529,244 字节，约 3.0 秒）与 `system/sounds/shutdown.wav`（352,844 字节，约 2.0 秒）**：由仓库内脚本 `scripts/gen_system_sounds.py` 生成。该脚本仅依赖 Python 标准库（`math` / `struct` / `wave` 等），通过程序化加法合成、ADSR 包络整形与小规模立体声延迟混响计算全部采样（44.1 kHz、16-bit 有符号 PCM、立体声，单文件 ≤ 700 KiB），无任何第三方音频素材；生成脚本与生成产物以 MIT 协议随项目发布，可随时复现（`python3 scripts/gen_system_sounds.py --check`）。
- **内置主题文件 `system/themes/Neko Crystal.pth`、`system/themes/Neko Basic.pth`、`system/themes/Classic.pth`**：项目自有 UTF-8 INI 主题描述文件（`author=Virtual_Desktop`），并以内核/libpxe 内置副本形式供只读介质（LiveCD / ISO9660 / 安装器）使用。

> 第三方字体资产（`system/fonts/NotoSans*.ttf`，SIL OFL 1.1）与第三方开源组件见本文件 §1；均不属于本节自有资产。
