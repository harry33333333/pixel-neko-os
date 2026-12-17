# Pixel Neko OS 第三方许可证文本目录

本目录随 ISO 打包进 `system/licenses/`，供用户在离线系统中查阅
（后续可通过 `neko://about` 打开）。每个文件都在 `MANIFEST.tsv` 中登记了
组件、SPDX 标识、上游地址与固定版本。

## 策略

- 浏览器 v3 与 SDK 运行时只使用宽松许可证：MIT、BSD-2/3-Clause、
  Apache-2.0、Apache-2.0 WITH LLVM-exception、ISC、zlib、curl、
  0BSD/CC0/Unlicense，以及字体的 SIL OFL 1.1。
- 不引入 GPL / LGPL / AGPL / MPL / SSPL / CC-BY-SA 许可的代码。
  唯一的上游双许可例外是 Mbed TLS：上游文件头为
  `Apache-2.0 OR GPL-2.0-or-later`，本项目明确仅按 Apache-2.0 使用；
  `apps/browser/third_party/mbedtls/LICENSE` 只保留 Apache-2.0 全文，
  并已在 `docs/THIRD_PARTY_LICENSES.md` 中记录。
- 许可证文件名不做裁剪，保留上游原始版权声明与全文。
  `system/licenses` 下的文件由 `scripts/license_scan.py` 与
  `MANIFEST.tsv` 逐项核对。
- 主许可证文件采用 `neko://about` 许可证查看器使用的文件名（如
  `Lexbor.txt`、`MbedTLS.txt`、`libcxx.txt`、`NotoSansSC.txt`），便于
  离线页面直接打开；额外的声明、专利授权与第二许可证保持描述性文件名
  （如 `Lexbor-NOTICE.txt`、`libwebp-PATENTS.txt`、
  `picolibc-COPYING.NEWLIB.txt`、`LLVM-libcxxabi-LICENSE.txt`）。

## 需要特别说明的文件

- `picolibc.txt`（上游 `COPYING.picolibc`）：这是上游 picolibc 1.8.10 的
  Debian copyright 索引（237 KiB），逐文件列出许可证。索引中仍保留
  上游已删除文件的条目：
  `scripts/GeneratePicolibcCrossFile.sh`（AGPL-3.0）与
  `test/printf-tests.c`、`test/testcases.c`（GPL-2.0-or-later）。
  这些文件**没有**被引入本项目（见 `sdk/libc/README.md` 的裁剪清单），
  我们保留索引原文用于完整署名。
- `picolibc-COPYING.NEWLIB.txt`：newlib 的逐文件许可证索引；其中两个
  LGPL 条目只适用于未引入的 Linux 目标文件。
- `stb.txt`：MIT 与 Unlicense 双许可；项目按二者任选其一使用。
- `libcxx.txt`、`LLVM-libcxxabi-LICENSE.txt`、`LLVM-libunwind-LICENSE.txt`：
  Apache-2.0 WITH LLVM-exception；文件末尾还包含 LLVM 旧版 UIUC/MIT
  双许可说明，均属宽松许可。
- `plutovg-FTL.TXT`：plutovg 上游 `source/` 中可选的 FreeType 派生字体
  光栅文件（`plutovg-ft-*.c/.h`）使用 FreeType License（FTL）。FTL 是
  宽松、非 copyleft 许可；维护者已批准将其作为计划中“不引入 FreeType”
  规则的明确例外保留，并在 `docs/THIRD_PARTY_LICENSES.md` 的 plutovg 行登记。
- `wpt-LICENSE.md`、`fontTools-LICENSE.txt`：仅用于 CI 测试与宿主构建，
  不进入目标系统镜像，为审计完整性一并收录。
- 既有系统组件的许可证（OpenH264、miniaac 等）继续由
  `docs/THIRD_PARTY_LICENSES.md` 登记，并分别以 `H264LIC.TXT`、`MAACLIC.TXT`
  打包在 `system/` 根目录；本目录聚焦 26A410a 新增的浏览器/SDK/字体组件。

## 维护

1. 新增组件时，把上游许可证文件复制为本目录下的独立文件；
2. 在 `MANIFEST.tsv` 追加一行（6 个制表符分隔字段）；
3. 更新 `docs/THIRD_PARTY_LICENSES.md` 对应表格行；
4. 运行 `python scripts/license_scan.py` 确认没有违禁许可证且清单一致。

`scripts/license_scan.py` 的 ALLOWLIST 仅包含本目录与 picolibc 中
“提及已删除文件”的许可证/说明文档，不豁免任何源码文件。
