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

## 2. 引导与公共库组件
- **Limine Bootloader v8.x**：BSD-2-Clause。二进制打包进 Hybrid ISO 的 EFI/BOOT 与 boot/limine 目录，保留 LICENSE 于光盘文档中。
- **minimp3**：CC0 / MIT 许可证。保留于 `drivers/audio/minimp3.h`。
- **GNU Unifont (v16.0.02)**：SIL Open Font License 1.1 / GPLv2+ with Font Exception 双重许可。本项目仅依据 **SIL OFL 1.1** 使用其 16×16 点阵字形生成 `system/FONT_CJK.FNT` 与 `include/cjk_font_core.h`。
- **Zpix (最像素, v3.3.0)**：SIL Open Font License 1.1 (`https://github.com/SolidZORO/zpix-pixel-font`)。用于生成 12×12 小号中文点阵字形至 `system/FONT_CJK.FNT` 与 `include/cjk_font_core.h`。
- **Rime 核心引擎设计参考 (librime)**：BSD-3-Clause 许可（Copyright (c) 2014, RIME Developers，`https://github.com/rime/librime`）。`wm/ime.c` 与 `scripts/gen_ime_dict.py` 的拼音音节分词图（DAG）与维特比整句组词模型参考自 librime 设计（独立 C11 freestanding 实现，未直接编译链接上游 C++ 源码）。
- **Rime 朙月拼音基础词库与八股文频率模型 (`rime-luna-pinyin`, `rime-essay`)**：LGPL-3.0 许可（RIME Developers，`https://github.com/rime/rime-luna-pinyin`、`https://github.com/rime/rime-essay`）。由 `scripts/gen_ime_dict.py` 预编译为系统外部数据词库文件 `system/IME.PNY` 及 `include/ime_core.h`。
- **OpenCC 繁简转换映射表 (`TSCharacters.txt`, `TSPhrases.txt`)**：Apache-2.0 许可（BYVoid/OpenCC，`https://github.com/BYVoid/OpenCC`）。构建期用于将朙月拼音与八股文数据统一转换并筛选为匹配 `FONT_CJK.FNT` 的简体中文词条。

## 3. 宿主编译与镜像生成工具（不打入目标内核映像）
- **GCC / Clang**：GPLv3 / Apache 2.0 with LLVM Exception。仅作为交叉构建工具，生成的目标代码不具传染性。
- **NASM**：BSD-2-Clause。
- **xorriso**：GPLv3。仅用于宿主制作 ISO 镜像，工具源码不进入系统运行时。
- **FFmpeg**：仅由 Actions 在宿主生成 AAC-LC 测试音频，不进入目标代码或发布镜像。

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
