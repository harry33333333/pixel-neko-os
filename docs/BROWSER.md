# Neko Browse v3

Neko Browse 是 Pixel Neko OS 的 Ring 3 图形浏览器，26A410a 起全面切换到 v3
引擎。旧的自研 HTML/CSS/JS 引擎已在 v3 验收后移除。v3 由
[Lexbor](https://github.com/lexbor/lexbor)（HTML 解析与 DOM）、
[litehtml](https://github.com/litehtml/litehtml)（CSS 布局与绘制）、
[QuickJS-NG](https://github.com/quickjs-ng/quickjs)（JavaScript）、
[libcurl](https://curl.se/libcurl/) + [nghttp2](https://nghttp2.org/) +
Mbed TLS（HTTP/1.1、HTTP/2、TLS 1.2/1.3）组成，浏览器外壳、标签页、
地址栏、设置页、Cookie 管理、缓存、本地存储和下载管理都是本项目自研代码。

## 使用

在桌面双击 **Neko Browse**，或从命令行通过 PXE 应用启动参数传入 URL。地址栏
支持完整 URL、`http://`/`https://`、`file:///C:/...`、`neko://` 原生页面；
不带 scheme 的输入按域名猜测，否则使用百度搜索。常用快捷键：

| 快捷键 | 动作 |
| :--- | :--- |
| `Ctrl+L` / `Alt+D` | 聚焦地址栏 |
| `Ctrl+T` / `Ctrl+W` / `Ctrl+Tab` | 新建、关闭、切换标签 |
| `F5` / `Ctrl+F5` | 刷新 / 强制刷新（绕过缓存） |
| `Esc` / `F3` / `Ctrl+G` | 停止加载 / 查找下一个 / 下一个匹配 |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | 页面缩放 |
| `Ctrl+C` / `Ctrl+V` / `Ctrl+A` | 复制、粘贴、全选 |
| `F11` | 全屏切换 |
| `Ctrl+H` | 历史记录面板 |

原生页面包括 `neko://home`、`neko://settings`、`neko://about`（第三方许可
查看）、`neko://console`、`neko://net-internals`。标签可被丢弃或关闭以应对
内存压力；每页有独立的 JS 堆上限，低内存时优先丢弃后台标签。

## 架构

* **UI 线程** 拥有窗口、标签状态、输入处理、地址栏、原生页面和合成，永不
  执行页面脚本。
* **每标签渲染线程** 运行一个 `neko_renderer`（Lexbor DOM + litehtml 镜像）
  和一个 `neko_js`（QuickJS 运行时/上下文）。UI 与渲染线程通过有界 SPSC
  消息队列交换输入、帧、导航、控制台、网络记录、查找结果和剪贴板数据。
* **网络层** 为每次请求执行一跳传输；重定向、Cookie、Referer、CORS、HSTS、
  缓存、限流和混合内容策略由浏览器层控制。libcurl multi 在专用线程中驱动
  连接/HTTP2 多路复用，主文档和子资源通过平台桥同步等待结果。
* **DOM 单一真源** 是 Lexbor 树；litehtml 是布局/绘制镜像。JS DOM 修改会
  标记镜像并在下一帧增量同步；布局几何查询由渲染器提供给 JS。
* **存储**：CookieJar（RFC 6265bis，`system\browser\cookies.txt`）、HTTP
  缓存（内存 + `system\browser\cache`）、localStorage（按源 5 MiB 配额）、
  每标签 sessionStorage、HSTS 持久化、查询历史/书签设置。
* **分配器**：v3 浏览器使用 SDK POSIX 运行时（picolibc + libc++）和
  mimalloc（`PXE_ALLOC=mimalloc`），VM 页面按需映射/回收。

## 支持范围

* HTML：Lexbor 5/HTML 解析、实体、模板、常见语义元素、`<form>` 控件、
  `<picture>`/`srcset`、基础 SVG、GBK/GB18030/UTF-8 编码嗅探与 BOM。
* CSS：litehtml master 的块/行内/表格/flex/grid、浮动、定位、媒体查询、
  `@supports`/`@layer`、CSS 变量、`calc()`/`min()`/`max()`、边框/背景/
  渐变、变换/透明度、选择器伪类、表单样式、SVG paint；字体来自
  `system/fonts`（Noto Sans SC Regular/Bold、Noto Sans、Noto Sans Mono），
  支持 TTF/OTF 与 WOFF2。
* JavaScript：QuickJS-NG 0.18，DOM/HTML/Event/Window/History/Location/
  Navigator/Storage/Console/Performance/Crypto/Canvas 常用接口、
  fetch/XHR（经 `bnet_fetch`，重定向/Cookie/CORS/缓存与浏览器共享）、
  MutationObserver/IntersectionObserver/ResizeObserver、模块与动态 import、
  Promise/async、定时器/rAF、字节码缓存、运行时 shim（含
  fake-indexeddb 兼容层）。脚本超时由看门狗转为慢脚本提示。
* 网络：HTTP/1.1 与 HTTP/2、TLS 1.2/1.3（Mbed TLS + 系统 CA 根、
  证书错误/继续访问）、gzip/deflate/Brotli、HTTP/HTTPS/SOCKS5h 代理、
  HSTS、CORS、Referrer-Policy、混合内容拦截、`CAROOTS.PEM` 证书验证。
* 安全/设置：JavaScript、图片、Cookie、第三方 Cookie 阻止、UA 模式
  （Chromium 兼容 + NekoBrowse/3.0 或纯 NekoBrowse/3.0）、搜索引擎、缩放、
  JS 堆上限；清理 Cookie/缓存/存储/历史；按站点删除 Cookie。
* 时间：Cookie/缓存/TLS/JS 使用内核 NTP 校正后的 UTC；控制面板可设置时区
  与 NTP 服务器；`pxe_get_rtc_time()` 返回本地时间。

## 开发与验证

构建（仓库根目录）：

```sh
make -C apps/browser CC=clang CXX=clang++ LD=ld.lld AR=ar
# 或完整镜像
make -j"$(nproc)" iso
```

浏览器使用 `PXE_RUNTIME=posix`、`PXE_ALLOC=mimalloc`、`PXE_RTTI=0`；
为保持 ISO 镜像与运行期内存占用精简（PXE 单文件上限已扩大至 256 MiB 并支持 64 KiB 流式分段加载），C/C++ 代码使用
`-Os -ffunction-sections -fdata-sections`（QuickJS 单独 `-Oz`），链接使用
`--gc-sections --icf=safe`，运行时 JS shim 以 zlib 压缩后嵌入并在启动时用
miniz 解压。

主机端测试（不需要 QEMU）：

```sh
make -C tests/browser run          # URL/Cookie/Cache/Storage/CORS/HSTS/后端路由
make -C tests/mimalloc run         # mimalloc 分配器与 PXE 后端模拟
scripts/tests/run_renderer_selftest.sh  # 20 个精简页面 + 交互 + tab_thread
bash tests/browser/js/run_all.sh --clean  # QuickJS/DOM/事件循环 JS 平台测试
python3 scripts/license_scan.py
python3 scripts/subset_fonts.py --check --strict-hash
```

精简回归页位于 `tests/browser/reduced/`，主机渲染器测试截图输出到
`build/renderer_host/out/`。WPT 清单固定在
`tests/browser/wpt_manifest.txt`，`scripts/wpt_run.py` 可生成/检查基线；
当前 JS testharness 断言基线尚未建立，静态渲染基线为 830/830。

## 已知限制

* litehtml 不支持 `-webkit-line-clamp` 两行省略、`position: sticky` 滚动
  固定、`<select>` 弹出层绘制、CSS `:has()`、WOFF1、跨 SVG `<use>`；
  box-shadow/mask/mix-blend/旋转文字与圆角裁剪为近似实现。
* 脚本在主文档解析完成后统一执行，尚未接入解析阻塞式脚本暂停；JS
  `fetch` 的异步路径退回同步桥；JS 输入事件目前只携带事件类型。
* JS `alert`/`confirm`/`prompt` 在没有可选模态桥时走控制台/默认值回退。
* 表单 POST 导航暂时不能通过 `BMSG_URL` 传递；`BIN_STOP` 不能中断正在
  同步等待的文档请求；查看源代码以 `text/plain` 显示原始字节。
* 原生页面没有局部行裁剪；不支持高 DPI、favicon、标签拖拽/会话恢复。
* 未进行真实站点像素级兼容性承诺；以精简复现页、WPT 清单和主机测试作为
  回归主线。

## 许可

第三方组件及许可证见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)
和 `system/licenses/`；所需许可证文本随 ISO 一起分发。所有新增组件均为
MIT/BSD/ISC/Apache-2.0（含 LLVM exception）/zlib/0BSD 等宽松许可；字体为
SIL OFL 1.1（沿用仓库先例）；plutovg 中 4 个 FreeType 派生文件按已批准的
FTL 例外登记。没有 GPL/LGPL/AGPL/MPL 代码。
