## Pixel Neko OS v26A410a — Snow Neko

本版在 v26A400b 的基础上引入 **Neko Browse v3**：浏览器内核从自研 v2 引擎切换为
Lexbor + litehtml + QuickJS-NG + libcurl/nghttp2 + Mbed TLS 的现代组件架构，
并同步落地 SDK 级 Ring 3 POSIX 运行时、内核虚拟内存/网络/时间基础设施、矢量
中文字体与第三方许可证合规设施（beta 分支预发布版）。

### 系统基础与 SDK（Phase A）

- 新增 `PXE_RUNTIME=posix`：picolibc 1.8.10（newlib 4.3.0）+ LLVM libc++/
  libc++abi 19.1.7 + PXE glue、pthread、BSD socket；默认 `classic` 运行时与
  既有应用行为不变。
- 新增内核系统调用 `VM_MAP (93)` / `VM_UNMAP (94)` / `VM_PROTECT (95)`：
  匿名私有映射、缺页懒分配、按需归还物理页；`.pxi` 新增 `heap_max`
  （默认 1 GiB，上限 4 GiB）。`browser.pxi` 升级为 `version = "3.0.0"`、
  `heap_max = 4G`、`heap_init_size = 16M`、`stack_size = 1M`。
- 引入 mimalloc v3.7.2（MIT，`system/licenses/mimalloc.txt`）作为浏览器
  分配器，经 VM_MAP 获取 arena；提供统计/裁剪接口与 C++ new/delete 覆盖。
- 网络：socket 上限 64 → 256、每进程 128 配额；新增 `SOCK_POLL_MULTI (96)`、
  `SOCK_WAKER (97)`、`SOCK_OPT (100)`；TCP 可调接收缓冲（最大 256 KiB）、
  NewReno 快重传/快恢复、keepalive、连接超时；DNS 缓存扩到 256 条（含负缓存
  与多 A/CNAME）。
- 时间：内核 SNTP 客户端（`kernel/time/sntp.c`，默认
  `ntp.aliyun.com`、`ntp.tencent.com`、`cn.pool.ntp.org`，6 小时刷新）与
  `pxe_get_unix_time_ms()`；TLS 证书校验与 Cookie `Expires` 使用校时后的 UTC。
  控制面板“显示与系统”页新增时区与 NTP 设置，时区默认 `Asia/Shanghai`，
  `system\net.ini` 增加 `[ntp]` 配置。
- 字体资产：新增 Noto Sans SC Regular/Bold 静态子集（SIL OFL 1.1，覆盖
  《通用规范汉字表》8105 字 + GB2312 7445 字 + 常用标点/符号/全角 ASCII，
  约 3.0 MB/字重，保留 hinting 与常用 OpenType 特性），新增 Noto Sans Bold
  与 Noto Sans Mono Regular（另有已入库的 Noto Sans Regular）；新增
  `system/fonts/fonts.ini` 字体族别名表。
- 新增局部呈现接口 `pxe_win_present_rect()`（WM 已具备脏矩形局部 present）；
  剪贴板单次容量扩至 64 KiB；控制面板支持 SNTP 状态与校时配置。

### 网络传输、Cookie 与存储（Phase B）

- CookieJar 重写为 RFC 6265bis：支持注册域哈希分桶、4000/180/4096 上限与
  过期优先 + LRU 淘汰、SameSite Strict/Lax/None、`__Secure-`/`__Host-` 前缀、
  自研精简公共后缀表、按导航/fetch/表单场景生成 Cookie 头、第三方 Cookie
  禁止开关、`document.cookie` 共享锁、按站点管理/删除与版本化 TSV 持久化
  （`system\browser\cookies.txt`，原子写入 + 2 秒防抖自动保存 + 退出保存）。
- 新增 HTTP 缓存：内存 LRU 64 MiB + 磁盘缓存 512 MiB
  （`system\browser\cache\`），支持 `Cache-Control`/`Expires` 新鲜度、
  `stale-while-revalidate`、ETag/Last-Modified 校验与 304 元数据刷新、在途
  请求合并；`Vary` 尚未实现。
- 新增站点存储：按来源隔离的 localStorage（每来源 5 MiB 配额，版本化 TSV +
  原子写入）、每标签页内存 sessionStorage 与 IndexedDB 可用性钩子。
- 新增 origin/site 计算、Referrer-Policy（默认
  `strict-origin-when-cross-origin`）、混合内容策略、CORS 简单/预检检查、
  HSTS 内置 + 动态表与持久化、每标签页限流/熔断、UA/Accept/Language 头管理
  等安全与策略服务；默认 UA 为 Chromium 兼容 + `NekoBrowse/3.0` 标记，可在
  设置中切换为纯 `NekoBrowse/3.0`，且不做任何反爬/验证码绕过。
- 引入 libcurl 8.24.0 + nghttp2 1.71.0（TLS 后端 Mbed TLS 3.6.8，启用 ALPN
  `h2`）：新增 `transport_curl.c` 异步 multi 传输层、HTTP/2、gzip/deflate
  （miniz 适配）与 Brotli 解压、HTTP/SOCKS5h 代理、证书信息与错误处理；
  重定向交由浏览器层处理。`bnet_fetch` 已按活动后端路由到 curl，同时保留
  legacy 后端作为回退。

### HTML/DOM、样式布局与绘制（Phase C/D）

- Lexbor 2.7.0 成为 HTML 解析、DOM、编码、URL 与选择器的唯一真源；
  litehtml（master `827f3b0`，去除 Gumbo 解析器并做 picolibc/PXE 可移植性
  修改）负责 CSS 级联、样式与布局，通过 Lexbor DOM 适配器建树。
- 接入 PlutoVG（2D 矢量/渐变/裁剪）与 PlutoSVG（SVG 图片/内联 SVG）、
  libwebp 1.5.0 解码器、Google woff2 1.0.3 解码器（配合已入库 Brotli）、
  libunibreak 6.1 断行/字素簇，以及 stb_image/stb_truetype 作为
  PNG/JPEG/GIF 与字体光栅化后备。
- 渲染层新增文档适配、litehtml 构建器与容器、显示列表、字体服务（加载
  `system/fonts/fonts.ini` 与矢量字体，支持粗体）、图片缓存
  （WebP/JPEG/PNG/GIF）、SVG 与 WOFF2 桥接、滚动、命中测试与表单支持。
- 每标签页渲染线程、事件循环与 JS 桥已接入浏览器构建；渲染器主机测试
  覆盖 20 个精简页面变体（百度/Bing/bilibili/知乎风格、表单、CSS 能力、
  滚动、GBK/GB18030/UTF-8 BOM 编码）、44 项交互断言与 tab_thread 冒烟。

### JavaScript 平台（Phase E）

- 启用 QuickJS-NG 0.18.0，新增 QuickJS 宿主与内存统计、IDL 绑定生成器
  （`scripts/gen_bindings.py` + `apps/browser/js/idl/*.nidl`）及生成的
  DOM/HTML/Document/Web API 绑定、Event/EventTarget、Fetch/XHR、定时器与
  任务队列、MutationObserver/IntersectionObserver、模块加载器与字节码缓存。
- 运行时垫片（`base.js`、`intl.js`、fake-indexeddb 6.2.9）通过
  `precompile_runtime.py` 压缩后嵌入（miniz 启动时解压），fake-indexeddb 以
  单个经典 IIFE 包提供内存版 IndexedDB API，避免站点特性检测失败。
- 每标签页独立 QuickJS realm 与 JS 堆上限；脚本看门狗与慢脚本处理；fetch/XHR
  经平台桥复用浏览器网络层（重定向/Cookie/CORS/缓存），支持 POST 等非 GET
  请求、localStorage/sessionStorage、加密随机数与 document.cookie。

### 浏览器外壳与 UI（Phase F）

- 重写浏览器外壳为独立 UI 线程 + 每标签页渲染线程模型（固定 16 个标签槽、
  SPSC 消息环、不可变帧所有权），支持 16 标签页、前进/后退/刷新/强制刷新/
  停止、地址栏与搜索建议（百度/Bing）、书签与历史持久化、下载管理、查找栏、
  缩放、页面上下文菜单、复制/粘贴（100 KB UTF-8 宿主测试）与 IME 光标定位。
- 新增原生页面：`neko://home`、`neko://settings`（搜索引擎、UA 模式、
  JS/图片开关、第三方 Cookie、默认缩放、JS 堆上限、清除浏览数据、按站点
  Cookie 管理）、`neko://about`（组件与许可证列表，可从
  `system\licenses\` 打开许可证全文）、`neko://console`、
  `neko://net-internals`，以及 DNS/超时/证书/连接错误页与渲染线程崩溃隔离页。
- 新增内存压力策略：每标签页上报内存占用，低于软/硬阈值时按 LRU 丢弃或关闭
  非活动标签，并在需要时退出；`system\browser\settings.ini` 持久化全部浏览器
  设置。
- `apps/browser/Makefile` 已从 v2 引擎切换到 v3 源列表并生成通过 8 MiB PXE
  限制的最终 `browser.pxe`；旧 v2 引擎与兼容 libc 头文件已从仓库移除。

### 兼容性专项（Phase G）

- 面向百度、Bing 中国、bilibili、知乎的 HTML/CSS/JS 能力（DOM/HTML 解析、
  CSS Flexbox/Grid/变量/计算值、Cookie 与持久化、`fetch`/XHR、懒加载、
  `<picture>` 跳过 avif 回退 WebP/JPEG 等）按 `next_browser_plan.md` 逐项
  补齐；标准 Chromium 兼容 UA、完整证书校验、验证页原样呈现不做绕过。
- 已提供上述站点的精简复现页与主机渲染/交互回归；真实线上站点的最终像素级
  实测与网络环境验收因 CI 无 GUI/外网条件未在本轮自动验证，相关兼容性限制
  已在 `apps/browser/README.md`、`apps/browser/renderer/README.md` 与
  `docs/BROWSER.md` 中明确记录。

### 测试与质量保障（Phase H）

- 新增/扩展宿主测试：`tests/browser/`（URL、CookieJar RFC 6265bis、安全策略
  HSTS/CORS、存储、HTTP 缓存、传输后端路由模拟）、`tests/mimalloc/`（分配器
  API 与 PXE 后端模拟）、`scripts/test_kernel_a2a6.sh`（内核 ABI/DNS 解析/
  时间/VM/mkpxe）、渲染器宿主自检（`scripts/tests/build_renderer_host.sh` →
  `renderer_selftest` 及交互/tab_thread 测试）与精简复现页。
- 资产与合规工具：`scripts/subset_fonts.py`（固定上游 commit/哈希、fontTools
  子集化、`--check` 离线校验字体名称/覆盖/哈希）、`scripts/license_scan.py`
  （扫描 `apps/*/third_party`、`sdk/libc`、`sdk/libcxx`、`drivers/acpi/uacpi`、
  `apps/cpuz/libcpuid`、`system/licenses`、`system/fonts`，拒绝
  GPL/LGPL/AGPL/MPL/SSPL/CC-BY-SA/EUPL，并核对 `docs/THIRD_PARTY_LICENSES.md` 与
  `system/licenses/MANIFEST.tsv`）、`scripts/wpt_run.py` +
  `tests/browser/wpt_manifest.txt` + `tests/browser/wpt_baseline.json`。
- WPT 子集固定为 commit `494eb53`：稀疏检出后筛出 830 个纯 testharness 用例，
  静态渲染冒烟达到 830/830 可加载并出图（仅为静态渲染基线，不代表
  testharness 断言通过率；纯 testharness 断言通过率因尚无带 JS 的主机运行器
  而记录为 `null`）。
- CI 接入：内核 A2-A6 宿主测试、浏览器网络/存储/缓存/后端路由测试、UI 外壳
  测试、渲染器/tab_thread 宿主自检、mimalloc 测试、许可扫描、字体校验、
  WPT 清单/基线检查与 QEMU 网络冒烟（e1000/rtl8139）在构建后执行。

### 版本、文档与合规（Phase I）

- 版本号更新为 **v26A410a**（`scripts/build_number.txt` 410、
  `include/version.h` 26A410a），Neko Browse 版本 3.0.0。
- `docs/THIRD_PARTY_LICENSES.md` 新增 §1.5，登记 26A410a 的浏览器第三方组件、
  SDK 运行时与字体（上游地址、固定 commit/tag、保留文件、许可证类型、裁剪
  说明）；新增 `system/licenses/`（`MANIFEST.tsv` 逐项登记许可证文本，含
  Mbed TLS、Brotli、miniz、stb、Lexbor、QuickJS-NG、litehtml、plutovg/
  plutosvg、libwebp、woff2、libunibreak、libcurl、nghttp2、picolibc、LLVM
  libc++/libc++abi/libunwind、mimalloc、fake-indexeddb、Noto 字体、WPT 与
  fontTools 等），随 ISO 的 `system/licenses/` 与离线安装 payload 分发。
- 继续不引入 GPL/LGPL/AGPL/MPL/SSPL/CC-BY-SA 代码：唯一的上游双许可组件
  Mbed TLS 明确选择 Apache-2.0；picolibc 的 GPL 测试文件与 AGPL 辅助脚本在
  入库前删除（其许可证索引原文保留并记录）；plutovg 可选的 FreeType 派生
  文件按维护者批准作为 FreeType License（FTL，宽松非 copyleft）例外登记。
  新增许可证扫描与字体校验脚本作为发布门禁。
- 文档：新增 `apps/browser/README.md`（v3 架构、线程模型、IPC、原生页面与
  宿主测试说明）、`apps/browser/renderer/README.md`、`apps/browser/net/
  README_curl_build.md`、`docs/phase-a2-a6-kernel-abi.md`；`README.md` 与
  `docs/BROWSER.md` 的浏览器章节更新为 v3。

发布资产包括 BIOS/UEFI 混合 ISO（`system/fonts/` 与 `system/licenses/` 已随
Live 系统与离线安装 payload 打包）、SHA-256 校验文件和源码快照。
