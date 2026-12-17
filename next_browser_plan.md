# Neko Browse v3：基于成熟开源组件重构浏览器内核与网页系统基础 —— 开发计划

> **文档状态**：分析与实施计划（只做规划，不含代码改动）
> **开发基线**：`origin/beta` @ `3b560bd`（v26A400b，“CI: drop unavailable Microsoft apt repo…”）
> **目标版本**：**26A410a**（`scripts/build_number.txt` = `410`，构建时 `PIXEL_NEKO_BUILD_SUFFIX=a`）
> **建议分支**：从 `origin/beta` 切出 `feat/browser-v3`，按里程碑合回 `beta`，由 beta CI 发布 pre-release
> **协议约束（硬性）**：所有新增第三方代码只能使用 **MIT、BSD-2/3-Clause、ISC、Apache-2.0（含 LLVM-exception 变体）、zlib、0BSD、CC0 / Public Domain** 等宽松非 GPL 协议；严禁 GPL / LGPL / AGPL，也**不引入 MPL-2.0** 这类弱 copyleft（因此排除 Servo/Stylo/Gecko、Mozilla PSL 数据）。字体资产沿用仓库已有先例（Noto Sans、Unifont、Zpix 均按 SIL OFL 1.1 使用），见 §2.4。
> **前置文档**：[`network_plan.md`](network_plan.md)（Phase 0–6，已在 v26A400a/b 落地）

---

## 一、现状审计（beta 分支 v26A400b）

### 1.1 Neko Browse v2 实际形态

`network_plan.md` Phase 5/6 原计划使用 **Lexbor + QuickJS-NG**，但 beta 实际落地的是**自研子集实现**，Lexbor 2.7.0 与 QuickJS-NG 0.18.0 只是作为“备选”放进了 `third_party/`，**没有编进 `browser.pxe`**（见 `apps/browser/engine/README.md` “Everything is written in-house (no Lexbor, no QuickJS…)”）。

| 模块 | 当前实现（行数） | 对国内主流网站的致命缺陷 |
| :--- | :--- | :--- |
| HTML 解析 `engine/dom.c` | 自研容错解析器（1442） | 不是 WHATWG 树构建算法：隐式 `tbody`、`<p>` 自动闭合、`<template>`、`<noscript>`、raw-text/RCDATA、错误恢复都与浏览器不一致，DOM 结构一错，后面的 CSS 选择器和 JS 都跟着错。**不做字符集转换**（只认 UTF-8），GBK/GB18030 页面会乱码。 |
| CSS `engine/style.c` | 自研解析 + 级联（2401） | 不支持 **`var()` 自定义属性**（bilibili/知乎主题全靠它）、**`calc()`**、`::before/::after`（这类选择器整条丢弃）、`:hover/:active`、`:is/:where/:has`、`@import`、`@font-face`、`@supports`；`@media` 基本不判断条件。 |
| 布局 `engine/layout.c` | 自研（2036） | **没有 CSS Grid**（bilibili 首页信息流）、没有 `z-index` 层叠上下文、没有 `sticky`、浮动不绕排文字、没有父子 margin 折叠、行内元素没有背景和边框、`vertical-align` 不生效、`rowspan` 不支持、没有 `order/align-self`、没有 `-webkit-line-clamp`/`text-overflow`。 |
| 绘制 `engine/paint.c` | 自研（591） | 背景图不支持 `repeat/position/size`（**百度 CSS Sprites 图标全部错位**），没有渐变、阴影、`opacity`、`transform`，圆角只有统一 px 值且没有抗锯齿，图片缩放用最近邻。 |
| 图片 `engine/img.c` | stb_image | 不支持 **WebP**（bilibili/知乎封面）、SVG（各站图标）、`<picture>/srcset`；没有懒加载机制（没有 `IntersectionObserver`），封面图一直不加载。 |
| 字体 `engine/font.c` | stb_truetype（Noto Sans 西文）+ 内核 16×16 CJK 点阵缩放 | 中文是放大的点阵字，没有粗体，没有 `@font-face`/图标字体；`font-family` 不认 “Microsoft YaHei / PingFang SC”。 |
| JS `js/js_runtime.c` + `js_dom.c` | 自研 JS 子集解释器（2665+1200） | **没有** `try/catch`、`switch`、`class`、原型、正则、模板字符串、Promise、`async/await`、getter/setter、ES Module、GC。现代打包产物（webpack/Vite）**第一行就会 SyntaxError**，整个 bundle 都不执行；`fetch/XHR` 是同步的，执行时间硬上限 200 ms。 |
| 网络 `net/http.c` 等 | 自研 HTTP/1.1 + Mbed TLS 3.6（1696+534） | UA 是 `NekoBrowse/2.0 (Pixel Neko OS)`，部分站点会给不认识的 UA 返回降级页或“浏览器版本过低”页；连接池 4 个槽位、没有 HTTP/2；响应体上限 8 MiB；没有 HTTP 缓存；JS 的 fetch 不走异步。 |
| Cookie `net/cookie.c` | 内存 512 条 + INI（528） | 单值上限 **512 字节**（bilibili 的 `bili_ticket` 这类 JWT Cookie 会被截断）；没有 `SameSite`、没有 `__Host-/__Secure-` 前缀、没有公共后缀保护、没有每域配额和淘汰策略；JS 的 `document.cookie` 和 HTTP Cookie 没打通到同一份规范语义。 |

### 1.2 系统基础层（内核 / SDK）的相关瓶颈

| 项目 | 现状 | 对浏览器的影响 |
| :--- | :--- | :--- |
| Ring 3 C++ 运行时 | `sdk/pxe_app.mk` 强制 `-fno-exceptions -fno-rtti`，**没有 STL** | 无法编译任何成熟的 C++ 布局引擎（litehtml、Yoga 等都依赖 STL/RTTI）。 |
| libc | 每个应用各自带 `compat/libc_shim.c`（browser 845 行、vplayer 另一份） | 移植 curl/libc++ 等需要更完整的 POSIX 子集；各应用重复造轮子。 |
| 内存 | 只有 `pxe_sbrk()`，每进程虚拟堆上限 1 GiB，没有匿名 `mmap/munmap` | 用不了现代分配器（mimalloc 需要页级映射/归还），长时间浏览碎片化严重；1 GiB 对 JS 页面偏紧。 |
| Socket | 全系统 64 个 Socket；`pxe_sock_poll(fd,…)` 一次**只能等一个 fd** | 一个 bilibili 页面会同时连十几个域名（`*.hdslb.com`、`api.bilibili.com`…），64 个全局 Socket 不够；单 fd poll 无法实现 curl multi/事件循环，只能忙等。 |
| DNS | 缓存 64 条、CNAME 链已支持 | 国内 CDN 的 CNAME 链长、A 记录多；需要返回多个地址并在连接失败时依次重试。 |
| 时间 | 只读 CMOS RTC，**没有 NTP**，没有时区 | RTC 偏差会直接导致 TLS 证书“尚未生效/已过期”；JS `Date` 的本地时间不对。 |
| 字体 | 只有西文 Noto Sans Regular + 点阵 CJK | 中文网页需要矢量中文字体（常规 + 粗体）。 |

### 1.3 结论

当前问题不是“修几个 bug”能解决的：**解析、样式、布局、JS 四层都是功能子集**，而国内主流站点（SSR + 大体积 JS bundle + 大量 CSS3）对这四层的依赖都很重。26A410a 的策略是：**用成熟、协议合规、便于移植的开源组件替换自研子集**，自研代码只保留“胶水层 + 系统适配层 + 浏览器 UI”。

---

## 二、技术选型

### 2.1 完整浏览器引擎候选评估

| 候选 | 协议 | 结论 | 理由 |
| :--- | :--- | :--- | :--- |
| **Ladybird（LibWeb/LibJS）** | BSD-2-Clause | **暂缓**（列为 27A 远期评估） | 协议合规，功能最完整；但需要 C++23 + 完整 POSIX + 多进程 IPC（WebContent/RequestServer/ImageDecoder）+ Skia/ICU/curl/OpenSSL 等一整套依赖，内存占用高、上游变化快，移植量是“年”级别。等 §4 Phase A 的 POSIX/C++ 运行时落地后再评估。 |
| Servo / Blitz（依赖 Stylo） | MPL-2.0 | ✗ 排除 | 弱 copyleft，超出许可清单。 |
| WebKit / Blink（Chromium） | LGPL（WebCore/Blink 部分） | ✗ 排除 | 含 LGPL。 |
| NetSurf 浏览器核心 | GPL-2.0 | ✗ 排除 | 浏览器主体（含布局）是 GPL；只有 libcss/libdom 等子库是 MIT。 |
| Dillo / Links / Lynx / Arachne | GPL | ✗ 排除 | — |
| Cobalt（YouTube） | BSD-3 / Apache-2.0 | ✗ 不适用 | 只支持 YouTube TV 用到的 CSS 子集（没有 float/table），新版本已转向 Chromium 体系。 |
| **litehtml** | **BSD-3-Clause** | ✅ **选用**：负责样式 + 布局 + 绘制 | 专门为嵌入设计的 HTML/CSS 渲染引擎：完整的行内格式化上下文、浮动绕排、表格、Flexbox、定位、`z-index` 层叠、margin 折叠、`:hover`、伪元素、媒体查询、渐变；通过 `document_container` 抽象绘制/字体/图片，移植面小。需要 C++17 + STL（由 Phase A 提供）。 |
| **Lexbor** | **Apache-2.0** | ✅ **选用**：负责 HTML 解析 + DOM + 字符集 + URL + 选择器 | 已在仓库里。纯 C99、无依赖；WHATWG 规范的分词与树构建、`innerHTML` 片段解析、GBK/GB18030/Big5 等编码转换、WHATWG URL 解析、Punycode、完整 CSS 选择器引擎（`:is/:where/:has/:nth-*`）；提供 DOM 变更回调钩子（`ev_insert/ev_remove/ev_set_value`）。 |
| **QuickJS-NG** | **MIT** | ✅ **选用**：JS 引擎 | 已在仓库里。ES2023+、模块、Promise/async、正则、Proxy、BigInt，支持内存上限和中断回调，支持字节码序列化（可做编译缓存）。 |
| Duktape / JerryScript / Hermes | MIT / Apache / MIT | ✗ | ES5.1 或缺 `eval`，跑不了现代 bundle。 |
| NetSurf libcss + libdom | MIT | 备选（不作为主线） | 级联计算成熟，但缺 Grid、自定义属性，还得自己写全部布局，总工作量大于 litehtml 路线。 |
| Taffy | MIT（Rust） | 只作**算法参考** | 用它规范级的 CSS Grid 算法作为 litehtml Grid 扩展的移植参考（在 NOTICE 里注明出处）；不把 Rust 工具链引入构建。 |

### 2.2 选定架构：Neko Browse v3

```mermaid
flowchart TD
    subgraph UI["UI 线程 (browser.c / ui/)"]
        Shell["标签栏 / 地址栏 / 菜单 / 设置 / 下载 / 控制台"]
        Comp["页面合成：Backing Store + 脏矩形 + 滚动 Blit"]
    end

    subgraph Tab["每标签页渲染线程 (renderer/)"]
        Loop["HTML 事件循环<br/>Task / Microtask / rAF / Timer"]
        Lexbor["Lexbor：HTML5 解析 / DOM 唯一真源<br/>编码转换 / URL / 选择器"]
        Bind["DOM / Web API 绑定（IDL 生成）"]
        QJS["QuickJS-NG：ES2023 + ESM<br/>字节码缓存 / 内存上限 / 慢脚本中断"]
        Mirror["DOM 镜像适配器<br/>Lexbor 节点 ↔ litehtml 元素"]
        LH["litehtml（扩展分支）<br/>级联 / 布局 / 层叠 / 绘制列表"]
        Cont["neko_container：document_container 实现"]
    end

    subgraph Svc["共享服务线程池"]
        Net["网络：libcurl multi + nghttp2 + Mbed TLS"]
        Jar["CookieJar（RFC 6265bis）+ HTTP 缓存 + Storage"]
        Img["图片解码：stb_image / libwebp / plutosvg"]
        Font["字体服务：stb_truetype + Noto Sans / Noto Sans SC<br/>@font-face (woff/woff2)"]
        VG["plutovg：抗锯齿矢量光栅化"]
    end

    subgraph Sys["内核 / SDK（Phase A 增强）"]
        CRT["picolibc + libc++/libc++abi/libunwind + pthread 适配"]
        VM["匿名 VM_MAP / VM_UNMAP + mimalloc"]
        Sock["256 Socket + 多 fd SOCK_POLL_MULTI + BSD socket 兼容"]
        Time["SNTP 校时 + 时区"]
    end

    Shell --> Loop
    Loop --> QJS --> Bind --> Lexbor
    Lexbor --> Mirror --> LH --> Cont
    Cont --> VG
    Cont --> Font
    Cont --> Img
    Cont --> Comp
    Loop --> Net
    Net --> Jar
    Bind --> Jar
    Net --> Sock
    Svc --> CRT
    Tab --> CRT
    Svc --> VM
    Net --> Time
```

**核心设计原则**

1. **Lexbor DOM 是唯一真源**：JS 绑定、`querySelector`、表单状态、序列化都直接操作 Lexbor 树。litehtml 只保存一份“渲染镜像”，每个 litehtml 元素持有对应的 `lxb_dom_node_t*`，Lexbor 节点的 `user` 字段反向指回 litehtml 元素。
2. **增量镜像**：Lexbor 的 DOM 变更钩子把节点标记为 dirty；每帧渲染步骤里只对 dirty 子树做镜像同步 → 重算样式 → 重新布局（初期接受整页 relayout，litehtml 对 5k 节点页面的耗时在可接受范围，Phase D 再做子树局部化）。
3. **litehtml 的 gumbo 解析器整个移除**，改用 Lexbor 适配器建树，避免两套 HTML 解析器结果不一致。
4. **每个标签页一个渲染线程**；网络、解码、字体光栅化都放在共享线程池；UI 线程只做输入分发和位图合成，页面脚本卡住时 UI 仍能响应（可关闭标签、可弹“页面无响应”）。
5. **自研代码只做胶水**：`renderer/`（事件循环、镜像、container）、`js/bindings/`（IDL 生成）、`net/`（curl 封装、CookieJar、缓存）、`ui/`。v2 的 `engine/` 和 `js/js_runtime.c` 在 v3 验收通过后删除（历史保留在 git 中）。

### 2.3 第三方组件与许可证清单（26A410a 新增/启用）

| 组件 | 版本建议 | 用途 | 许可证 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| Lexbor | 2.7.0（已入库，必要时升级小版本） | HTML5/DOM/编码/URL/选择器 | Apache-2.0 | **启用**（从“备选”变成编译进 browser） |
| QuickJS-NG | 0.18.0（已入库） | JavaScript | MIT | **启用** |
| litehtml | 上游 master 固定 commit | 样式/布局/绘制 | BSD-3-Clause | 新增（删除附带的 gumbo） |
| plutovg | 最新稳定版 | 抗锯齿路径、渐变、裁剪、2D 变换；后续 Canvas 2D 也基于它 | MIT | 新增 |
| plutosvg | 最新稳定版 | SVG 图片、内联 `<svg>`、`<use>` 雪碧图 | MIT | 新增 |
| libwebp（仅解码） | 1.5.x | WebP（含动图首帧） | BSD-3-Clause | 新增 |
| stb_image / stb_truetype | 已入库 | PNG/JPEG/GIF；TrueType/CFF 光栅化 | MIT / Public Domain | 保留 |
| google/woff2（仅解码） | 1.0.x | WOFF2 网页字体（配合已入库的 Brotli） | MIT | 新增 |
| libunibreak | 6.x | UAX #14 断行（中文标点禁则）、UAX #29 字素簇 | zlib | 新增 |
| libcurl | 8.x | HTTP/1.1 + HTTP/2、连接复用、代理、重定向、解压 | curl License（MIT 风格） | 新增 |
| nghttp2 | 1.6x | HTTP/2 帧层 | MIT | 新增 |
| Mbed TLS | 3.6 LTS（已入库） | TLS 1.2/1.3，作为 curl 的 TLS 后端；开启 ALPN `h2` | Apache-2.0 | 保留，扩展配置 |
| miniz / Brotli dec | 已入库 | gzip/deflate/br | MIT | 保留（curl 和 woff2 共用） |
| picolibc | 1.8.x | SDK 级 Ring 3 libc | BSD-2/3 等宽松协议（引入时逐文件审计，确认无 GPL 文件） | 新增 |
| LLVM libc++ / libc++abi / libunwind | 19.x+ | C++17/20 STL、RTTI、异常 | Apache-2.0 WITH LLVM-exception | 新增 |
| mimalloc | 2.x | 浏览器进程的高性能分配器 | MIT | 新增 |
| fake-indexeddb | 6.x（纯 JS，构建期预编译成字节码） | 内存版 IndexedDB，避免站点特性检测失败 | Apache-2.0 | 新增（P1） |
| web-platform-tests 子集 | 固定 commit | 仅在 CI 宿主测试中使用，不打进 ISO | BSD-3-Clause | 新增（只用于测试） |
| fontTools（宿主工具） | 4.x | 构建期裁剪中文字体子集 | MIT | 新增（宿主工具） |

**明确不引入**：Mozilla Public Suffix List 数据（MPL-2.0）→ 自己编写精简公共后缀表；FreeType（FTL/GPLv2 双许可，FTL 不在清单内）→ 继续用 stb_truetype；HarfBuzz 暂不需要（中文和西文不依赖复杂字形整形，后续需要时它是 MIT，可以再加）；libavif/dav1d 暂缓（不在 `Accept` 里声明 avif，`<picture>` 自动回退到 webp/jpg）。

### 2.4 字体资产说明

- 中文矢量字体：**Noto Sans SC**（Regular + Bold，SIL OFL 1.1）。构建期用 fontTools 裁剪到《通用规范汉字表》8105 字 + GB2312 + 常用标点/符号/全角字符，预计每个字重 3–4 MB，放到 `system/fonts/`。
- 这与仓库已有的 Noto Sans、Unifont、Zpix 的 OFL 先例一致（字体是数据资产，不链接进代码）。**如果需要严格只用 §0 列表里的协议**，那么目前没有可用于正文的同等质量中文矢量字体，只能退回内核点阵字体——请在实施前确认是否接受 OFL 字体（推荐接受）。
- 字体族别名表 `system/fonts/fonts.ini`：`Microsoft YaHei / 微软雅黑 / PingFang SC / Hiragino Sans GB / Source Han Sans / Noto Sans CJK SC / SimHei / sans-serif` → Noto Sans SC；`Arial / Helvetica / Segoe UI / -apple-system / system-ui` → Noto Sans；`monospace / Consolas / Menlo` → Noto Sans Mono（OFL，可选）。

---

## 三、目标与验收范围（26A410a）

| 站点 | 必须达到（P0） | 尽力而为（P1） | 不在范围 |
| :--- | :--- | :--- | :--- |
| **百度** `www.baidu.com` | 首页 Logo、搜索框、按钮、顶部导航排版正确；搜索 `/s?wd=` 结果页（标题、摘要、配图、分页、右侧栏）结构正确；Sprite 图标正确；`BAIDUID/BIDUPSID` 等 Cookie 正确保存，重启后仍在 | 百度热搜、搜索联想（JSONP 动态 `<script>`）、图片懒加载 | 登录、百度网盘等 |
| **Bing 中国** `cn.bing.com` | 首页每日背景图、搜索框；搜索结果页正确；`SRCHHPGUSR/_EDGE_S` 等 Cookie 生效（语言/区域设置能保持） | 搜索联想、图片/资讯标签页 | Copilot、登录 |
| **bilibili** `www.bilibili.com` | 首页顶栏（sticky）、分区导航、推荐信息流 Grid 卡片（封面 WebP 懒加载、标题两行省略、UP 主、播放量）；视频页的标题、UP 信息、简介、标签、右侧推荐列表；`buvid3/b_nut/bili_ticket` 等 Cookie 完整保存；点击卡片能跳转 | 评论区（基于 Web Components + Shadow DOM）、搜索页、专栏 | **视频播放**、弹幕、登录、直播 |
| **知乎** `www.zhihu.com` | 首页（未登录时跳到 `/signin`）登录页排版正确；问题页 `/question/*` 和专栏 `zhuanlan.zhihu.com/p/*` 的 SSR 正文、图片、作者信息可读；登录引导浮层能关闭 | 回答列表“加载更多”、评论展开 | 登录、私信、视频 |

**通用验收**：中英文混排清晰（矢量中文、粗体）；HTTPS 证书校验正常；Cookie 持久化；页面加载时 UI 不冻结；单标签页常驻内存 < 600 MiB（bilibili 首页）；QEMU（KVM，4 vCPU）下百度首页首次绘制 < 3 s、bilibili 首页 < 8 s。

> [!IMPORTANT]
> 合规边界：浏览器使用标准的“Chromium 兼容”User-Agent 字符串（业界常规兼容做法），但**不做任何反爬/反机器人绕过**：不伪造指纹、不自动处理验证码。如果站点返回“百度安全验证”之类的人机验证页，就原样显示给用户，由用户本人手动完成。

---

## 四、分阶段实施计划

### Phase A：系统基础（内核 + SDK）

**A1. Ring 3 标准 C/C++ 运行时（`sdk/libc/`, `sdk/libcxx/`, `sdk/pxe_app.mk`）**
- 引入 **picolibc** 作为 SDK 级 libc（`libpxec.a`），系统调用桩（`read/write/open/close/lseek/fstat/sbrk/gettimeofday/clock_gettime/getrandom/exit`）映射到现有 PXE ABI；`stdio` 使用 picolibc tinystdio；`locale` 只保留 C/UTF-8。
- 引入 **LLVM libc++ / libc++abi / libunwind**（静态库，Apache-2.0 WITH LLVM-exception），配置：`_LIBCPP_HAS_NO_LOCALIZATION`（或只做最小 locale）、启用 RTTI、异常可选（litehtml/curl 不依赖异常，默认 `-fno-exceptions`，异常时直接 `abort`）、线程走 pthread 适配。
- 新增 `sdk/libpxe/pthread.c`：基于 `pxe_thread_create` + futex 实现 `pthread_create/join/detach/mutex/cond/once/key/rwlock`（libc++、curl、mimalloc 都需要）。
- 新增 `sdk/libpxe/bsdsock.c`：把 browser 的 `compat/sys/socket.h` 等提升为 SDK 公共 BSD socket 兼容层：`socket/connect（非阻塞 + EINPROGRESS）/send/recv/poll/getsockopt(SO_ERROR)/setsockopt(TCP_NODELAY, SO_KEEPALIVE, SO_RCVBUF)/getaddrinfo（多地址）/freeaddrinfo/fcntl(O_NONBLOCK)/ioctl(FIONREAD)`。
- `sdk/pxe_app.mk` 增加 `PXE_RUNTIME = classic | posix`：`classic` 保持现有行为（其他应用不受影响），`posix` 链接 picolibc + libc++ 并允许 `APP_CXX_SRCS` 使用 `-std=gnu++20 -frtti`。
- `sdk/crt/crt0_r3.asm`：确认 `.init_array/.fini_array`、TLS（`%fs` 基址）初始化满足 libc++ 和 `thread_local`；如果缺 TLS，新增 `ARCH_SET_FS` 类系统调用或在线程创建时设置 `tls_base`（`pxe_thread_create` 已经有 `tls_base` 参数）。
- 浏览器 `apps/browser/compat/` 逐步收缩为“PXE 特有工具”（路径、系统目录），通用 libc 功能都迁到 SDK。

**A2. 内存（`kernel/mm/`, `arch/x86_64/syscall.c`, `include/neko_abi.h`）**
- 新增系统调用 `VM_MAP (93)` / `VM_UNMAP (94)` / `VM_PROTECT (95)`：匿名私有映射、按需缺页清零、可归还物理页；SDK 封装 `pxe_vm_map/unmap/protect`，picolibc 里提供 `mmap/munmap` 的匿名子集。
- `.pxi` 新增 `heap_max` 字段（向后兼容，默认仍为 1 GiB），浏览器设为 **4 GiB 虚拟地址空间**（物理内存按实际占用）。
- 浏览器换用 **mimalloc**（通过 `VM_MAP` 获取 arena）；QuickJS 使用独立的 `JSMallocFunctions` 统计每个标签页的用量。
- 内存压力通知：`NET_CTRL` 类 `SYS_QUERY` 返回可用物理内存，浏览器据此调整图片缓存和后台标签页丢弃策略。

**A3. 网络栈增强（`net/socket.c`, `net/tcp.c`, `net/dns.c`）**
- Socket 上限 64 → **256**（全局），新增**每进程配额 128**，进程退出自动回收（已有机制）。
- 新增 `SOCK_POLL_MULTI (96)`：一次等待最多 256 个 fd 的可读/可写/错误事件，带超时；新增 `SOCK_WAKER`（用户态可写的唤醒句柄，类似 eventfd），用于跨线程唤醒网络线程。curl multi 和渲染线程事件循环都依赖它。
- TCP：RX 缓冲按 `SO_RCVBUF` 可调（最大 256 KiB）、NewReno 快速重传/快速恢复、`TCP_NODELAY`、keepalive、主动关闭端 TIME_WAIT 端口复用；连接超时可配置。
- DNS：缓存 64 → 256 条、负缓存、并发查询数 8 → 32；`NET_CTRL_RESOLVE_ALL` 返回全部 A 记录（最多 8 个），供 `getaddrinfo` 依次尝试连接。
- 继续只支持 IPv4（目标站点都有 IPv4）；IPv6 列为后续工作。

**A4. 时间（`kernel/time/sntp.c` 新增, `kernel/core/main.c`）**
- 内核 SNTP 客户端：`net_boot_start()` 拿到 DHCP 后，依次向 `ntp.aliyun.com`、`ntp.tencent.com`、`cn.pool.ntp.org` 校时（可在 `system\net.ini` 配置），校正系统墙钟（不回写 CMOS，或可选回写），之后每 6 小时校一次。
- 新增 `pxe_get_unix_time_ms()` 和时区设置（`system\PIXEL.pse` 增加时区字段，默认 `Asia/Shanghai` UTC+8），控制面板“显示与系统”页加时区下拉框。
- TLS 证书校验和 Cookie `Expires` 统一使用校时后的 UTC。

**A5. 字体资产与字体服务（`system/fonts/`, `scripts/subset_fonts.py`）**
- 按 §2.4 打包 Noto Sans SC Regular/Bold 子集 + Noto Sans Bold（西文粗体）+ `fonts.ini` 别名表。
- `scripts/make_iso.sh` 打包字体；安装器把字体复制到系统盘。
- 可选：内核把字体文件以只读共享方式映射给多个应用（降低多应用重复加载开销），第一版可以先由浏览器自己读文件。

**A6. 窗口与输入**
- 增加局部呈现 `pxe_win_present_rect()`（如果 WM 还不支持），网页滚动和光标闪烁只提交脏矩形。
- 键盘：确保 `Ctrl+C/V/X/A/F/L/T/W/R`、`Ctrl+Shift+Tab`、`PageUp/PageDown/Home/End/Space` 都能透传给应用；鼠标中键（新标签打开）、水平滚轮（如果驱动支持）。
- 剪贴板确认支持 UTF-8 长文本（≥ 64 KiB）。

### Phase B：网络传输、Cookie 与存储（`apps/browser/net/`）

**B1. libcurl 传输层（`net/transport_curl.c` 新增，替换 `http.c` 主体）**
- 编译 libcurl 最小配置：只启用 HTTP/HTTPS，后端 `USE_MBEDTLS`、`USE_NGHTTP2`、`HAVE_BROTLI`、`HAVE_LIBZ`（用 miniz 的 zlib 兼容 API），关闭 FTP/SMTP/LDAP 等协议和 curl 自带的 Cookie 引擎（`CURL_DISABLE_COOKIES`，Cookie 由 B2 接管）。
- 一个网络线程跑 `curl_multi`（使用 `SOCK_POLL_MULTI`），所有请求带优先级：主文档 > CSS > 同步脚本 > 字体 > 首屏图片 > 其余图片 > 统计信标。
- 同一主机最多 6 个 HTTP/1.1 连接，或 1 个 HTTP/2 多路复用连接；全局连接上限 64。
- 重定向由浏览器层自己处理（这样每一跳都能正确处理 Cookie、Referer、CORS、HSTS）；最多 20 跳。
- 代理：读取 `PXE_NET_CTRL_GET_PROXY` 映射到 `CURLOPT_PROXY/NOPROXY`（HTTP CONNECT、SOCKS5h），保留现有绕过规则语义。
- TLS：CA 根证书用 `CURLOPT_CAINFO_BLOB` 从 `CAROOTS.PEM` 载入一次、所有连接共享；证书错误时显示“不安全连接”警告页（沿用 v2 的错误信息结构）；`browser_mbedtls_config.h` 开启 ALPN `h2`、TLS 1.3 session ticket 复用。
- 删除 8 MiB 响应体上限：主文档和脚本最大 64 MiB，下载走流式写盘（保留 v2 `download.c` 的逻辑，接到 curl 写回调上）。
- 请求头按资源类型区分（`Accept` 对文档/图片/CSS/脚本各不相同，图片声明 `image/webp,image/svg+xml,image/png,image/*`），带 `Accept-Language: zh-CN,zh;q=0.9,en;q=0.8`、按 Referrer-Policy（默认 `strict-origin-when-cross-origin`）生成 `Referer`、`Origin`。
- **User-Agent**：默认 `Mozilla/5.0 (X11; PixelNeko x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/<当前主流版本> Safari/537.36 NekoBrowse/3.0`；设置页可切换为“仅 NekoBrowse”；`navigator.userAgent` 与请求头保持一致。
- v2 `http.c` 在过渡期保留为编译期开关 `BNET_BACKEND=legacy`，v3 验收后删除。

**B2. CookieJar（重写 `net/cookie.c`，遵循 RFC 6265bis）**
- 数据结构：按“可注册域”分桶的哈希表；上限 **4000 条、每域 180 条、单条（名+值）4096 字节**；名称/值/域/路径都改为动态分配（去掉 512 字节定长）。
- 属性：`Domain`、`Path`（默认路径算法）、`Expires`/`Max-Age`（`Max-Age` 优先）、`Secure`、`HttpOnly`、**`SameSite=Strict/Lax/None`**（未写时按 Lax 处理；`None` 必须同时带 `Secure`）、`__Secure-` / `__Host-` 前缀规则、`Partitioned` 按普通 Cookie 处理。
- 公共后缀保护：自研 `net/psl_min.c`（本项目原创，不使用 MPL 的 PSL 数据），覆盖全部通用顶级域、国家顶级域，以及 `com.cn/net.cn/org.cn/gov.cn/edu.cn/ac.cn` 和各省 `xx.cn`、`com.hk/com.tw/co.jp/co.uk` 等常见二级后缀；拒绝把 `Domain` 设成公共后缀。
- 同站判断（SameSite 用）：基于“可注册域 + scheme”；顶层导航、子资源、`fetch/XHR`、表单 POST 分别按规范决定是否带 Cookie。
- 第三方 Cookie：默认允许 `SameSite=None; Secure` 的 Cookie（不少站点登录体系依赖它），设置页可改为“阻止第三方 Cookie”。
- 发送顺序：路径更长的在前，同路径按创建时间先后；同名 Cookie 更新时保留原创建时间。
- 淘汰：先清过期的，再按 LRU（最近访问时间）清理超配额的域。
- 持久化：`<sysdrive>:\system\browser\cookies.txt`（自定义的带版本号的制表符分隔格式，原子写：写临时文件后改名），变更后去抖 2 s 落盘、退出时强制落盘；会话 Cookie 不落盘；Live CD 只读介质时只保存在内存并在 UI 提示。
- JS 接口：`document.cookie` 的 getter/setter（排除 HttpOnly；`file:`/`data:`/不透明源返回空），与 HTTP `Set-Cookie` 共用同一个 jar 和同一把锁（`pxe_mutex_t` → pthread 适配）。
- 管理界面：设置页“Cookie 与站点数据”——按站点列出、查看条目、删除单个站点、全部清除。

**B3. HTTP 缓存（`net/cache.c` 新增）**
- 内存缓存（LRU 64 MiB）+ 磁盘缓存 `<sysdrive>:\system\browser\cache\`（上限 512 MiB，Live CD 只用内存）。
- 支持 `Cache-Control`（max-age/no-cache/no-store/immutable/stale-while-revalidate 的简化处理）、`Expires`、`ETag/If-None-Match`、`Last-Modified/If-Modified-Since`、304 复用。
- 同一 URL 正在请求时，后来的请求合并到同一个请求上；后退/前进优先用缓存。
- 收益很直接：bilibili/知乎的 JS/CSS bundle 第二次访问基本命中，同时配合 E3 的 JS 字节码缓存。

**B4. 本地存储（`net/storage.c` 新增）**
- `localStorage`：按源（origin）存储，每源 5 MiB，存到 `<sysdrive>:\system\browser\storage\<origin-hash>.ls`；`sessionStorage`：每个标签页一份，只在内存。
- IndexedDB：P1，用 fake-indexeddb（内存实现），使依赖 IDB 的特性检测通过；不持久化。

**B5. 安全与策略**
- 同源策略：`fetch/XHR` 实现 CORS（简单请求 + 预检 + `Access-Control-Allow-Credentials`），`<script>`、`<img>` 跨域照常加载。
- 混合内容：HTTPS 页面里的 HTTP 子资源，图片自动升级到 HTTPS，脚本/CSS 直接拦截。
- 动态 HSTS（记住 `Strict-Transport-Security`）+ 一小份内置 HSTS 列表（只收录目标站点相关域名）。
- 一个标签页触发的请求数和内存超限时熔断，并在状态栏提示。

### Phase C：HTML 解析与 DOM（`apps/browser/renderer/doc.c` 等）

- 字符集判定顺序：HTTP `Content-Type; charset` → BOM → `<meta charset>` / `http-equiv` 预扫描前 1024 字节 → 默认 UTF-8（`zh-CN` 环境下无法判定时回退 GB18030）；用 Lexbor encoding 转成 UTF-8。
- 用 Lexbor `lxb_html_document_parse_chunk` **边下载边解析**；`scripting flag = on`（`<noscript>` 按原始文本处理）；JS 被禁用的标签页切换为 off。
- 脚本执行语义：
  - 第一版（P0）：普通 `<script>` 在解析到时**暂停解析**，按顺序拉取并执行（解析器阻塞语义）；`defer` 在解析结束后按顺序执行；`async` 下载完立即执行；`type=module` 按 defer 语义执行。
  - `document.write`：解析过程中调用时，把内容插回分词器输入流；解析结束后调用时，按规范隐式 `document.open()`（对广告类脚本，P0 允许降级为“在当前 script 元素之后插入片段”）。
- 支持的特殊元素：`<base>`、`<meta http-equiv=refresh>`、`<link rel=stylesheet|preload|icon>`、`<template>`（`content` 片段）、`<iframe>`（P0：按尺寸显示空白框，和 `srcdoc`/同源页面一样作为子文档加载列为 P1）、`<picture>/<source>/<img srcset sizes>`（按 `type` 是否支持和视口宽度选出图片）、`<img loading=lazy>`。
- DOM 变更钩子：注册 Lexbor 的 `ev_insert/ev_remove/ev_destroy/ev_set_value`，对 litehtml 镜像和 MutationObserver 记录、选择器缓存失效做统一通知。
- 文档生命周期：`readystatechange` → `DOMContentLoaded` → 子资源加载完 → `load`；`pageshow/pagehide/visibilitychange/beforeunload`。

### Phase D：样式、布局与绘制（`third_party/litehtml/` + `apps/browser/renderer/`）

**D1. litehtml 移植与 Lexbor 适配**
- 以 `third_party/litehtml/` 形式入库，**移除附带的 gumbo**；新增 `renderer/lh_builder.cpp`：遍历 Lexbor 树，调用 litehtml 的 `document::create_element()` 构建元素树，并建立双向映射。
- 实现 `renderer/neko_container.cpp`（`litehtml::document_container`）：
  - 文字：`create_font/text_width/draw_text` → 字体服务（stb_truetype、字形缓存、粗体优先用真粗体字形，缺失时合成加粗）；
  - 图片：`load_image/get_image_size/draw_image` → 解码线程池 + 图片缓存；
  - 背景/边框/渐变/圆角：`draw_background/draw_borders/draw_*_gradient` → plutovg；
  - `import_css`（`@import`、`<link>`）→ 网络层；
  - `get_media_features`（宽度、高度、`prefers-color-scheme: light`、`resolution`）、`set_cursor`、`on_anchor_click`、`set_caption`。
- 输出改为**显示列表**（display list）：litehtml 绘制回调先录成命令，再按视口裁剪回放到 Backing Store；滚动时整块 Blit 后只补画新露出的区域。

**D2. 必须补齐/验证的 CSS 能力**（先用 Phase 0 Spike 实测上游 litehtml 的现状，已支持的只做验证，缺的在 `third_party/litehtml` 内实现，并尽量回馈上游）

| 能力 | 主要用到的站点 | 说明 |
| :--- | :--- | :--- |
| 自定义属性 `--*` 与 `var()`（含回退值、继承） | bilibili、知乎、Bing | 主题色、间距全靠它 |
| `calc()` / `min()` / `max()` / `clamp()` | 全部 | 宽度、间距计算 |
| **CSS Grid**（`grid-template-columns/rows`、`repeat(auto-fill/auto-fit, minmax())`、`fr`、`gap`、`grid-column/row` 跨行列、自动排布、`grid-area` 命名区域基础支持） | bilibili 首页信息流 | 参考 Taffy（MIT）的算法移植 |
| `position: sticky` | bilibili/知乎顶栏 | 滚动时在 container 层面重新计算偏移 |
| `display: -webkit-box` + `-webkit-line-clamp`、`text-overflow: ellipsis` | bilibili 卡片标题、知乎摘要 | 多行省略号 |
| `background-position/size/repeat`、多层背景 | 百度 Sprite 图标、Bing 背景大图 | — |
| `object-fit/object-position`、`aspect-ratio` | bilibili 封面 | — |
| `transform`（2D：translate/scale/rotate/matrix）、`opacity`、`box-shadow`（模糊近似）、`border-radius` 椭圆/各角独立 | 全部 | 只在绘制阶段生效，不影响布局 |
| `overflow: auto/scroll` 的**内部滚动容器**（滚动条、滚轮路由、JS `scrollTop/scrollTo`） | 知乎浮层、bilibili 列表 | litehtml 本身没有内部滚动，需要在 container 中维护滚动偏移 |
| 选择器：`:hover/:active/:focus/:focus-within/:focus-visible`、`:is/:where/:has/:not(列表)`、`:nth-of-type` 系列 | 全部 | 选择器匹配可复用 Lexbor 引擎，或补到 litehtml 里 |
| 伪元素 `::before/::after/::placeholder/::marker/::selection` | 全部 | — |
| `@font-face`（ttf/otf/woff/woff2，`unicode-range`）、图标字体 | 百度、知乎 | woff2 → woff2 库 + Brotli |
| `@media`、`@supports`、`@import`、`@layer`（按层顺序级联的简化实现） | 全部 | — |
| `inline-flex`、`order`、`align-self`、`align-content`、`flex-basis: content` | 全部 | — |
| 断行：中文标点禁则、`word-break/overflow-wrap/white-space` | 全部 | 接入 libunibreak |
| `pointer-events`、`cursor`、`visibility`、`content-visibility`（按 visible 处理） | 全部 | — |
| 内联 SVG（`<svg><path>`、`<use href="#symbol">` 雪碧图、`fill: currentColor`） | bilibili、知乎图标 | 把 SVG 子树序列化后交给 plutosvg；`<use>` 在同一文档内解析引用 |

**D3. 表单控件**
- 用 litehtml 的自定义元素机制实现 `input/textarea/select/button` 的绘制与编辑；把 v2 `engine/forms.c` 的编辑逻辑（光标、选区、中文输入法 `pxe_ime_set_cursor_pos`）迁过来，状态存到 Lexbor 节点上。
- `<select>` 弹出下拉列表（v2 只能循环切换）；`placeholder`、`autofocus`、`maxlength`、`disabled/readonly`；表单提交支持 `multipart/form-data`（不含文件上传）。

**D4. 交互**
- 命中测试走 litehtml 元素树并映射回 Lexbor 节点，派发 `mousedown/mouseup/click/dblclick/contextmenu/mousemove/mouseover/mouseout/mouseenter/mouseleave/wheel/keydown/keyup/input/change/focus/blur`（以及 `pointer*` 事件的基础版本）。
- 文本选择 + `Ctrl+C` 复制、页内查找 `Ctrl+F`（高亮）、锚点跳转、`:hover` 样式实时更新、鼠标指针形状。
- 缩放 `Ctrl+=/-/0`：修改 CSS px 到设备像素的比例并 relayout，`window.devicePixelRatio` 同步。

### Phase E：JavaScript 平台（`apps/browser/js/`）

**E1. QuickJS-NG 集成**
- 每个标签页一个 `JSRuntime` + `JSContext`；内存上限默认 **512 MiB**（设置页可调）；`JS_SetInterruptHandler` 检测长时间运行的脚本：超过 10 s 弹“页面无响应：等待/停止”，**不再用 200 ms 硬上限**（现代 bundle 首次执行需要几百毫秒到数秒）。
- 打开 QuickJS GC，标签页关闭时整体释放；内存超限时抛 `RangeError`，页面错误显示在控制台。
- 模块：实现 `JSModuleLoaderFunc`，支持 `<script type=module>`、静态 `import`、动态 `import()`、`import.meta.url`；模块图异步下载完成后再实例化。
- **字节码缓存**：脚本按 URL + `ETag`/内容哈希为键，`JS_WriteObject` 序列化存入 HTTP 缓存目录，命中时 `JS_ReadObject` 跳过解析和编译。

**E2. 事件循环（`renderer/event_loop.c`）**
- 任务队列（定时器、网络回调、输入事件、`postMessage`）→ 每个任务结束后清空 microtask（`JS_ExecutePendingJob`）→ 约 16 ms 一次渲染步骤：`requestAnimationFrame` 回调 → 样式/布局 → `ResizeObserver` → `IntersectionObserver` → 绘制并提交给 UI 线程。
- 定时器：嵌套超过 5 层时最小 4 ms；后台标签页节流到 1 s。
- 网络回调全部异步：`fetch/XHR` 请求交给网络线程，完成后作为任务投递回来。

**E3. DOM / Web API 绑定（`js/idl/*.nidl` + `scripts/gen_bindings.py` → `js/bindings/*.c`）**
- 用本项目自己写的精简 IDL（**不复制 WHATWG 规范里的 IDL 原文**，规范文本是 CC-BY 4.0）描述接口，由 Python 脚本生成 QuickJS 的类定义、原型链、属性 getter/setter 和参数转换代码；对象与 Lexbor 节点一一对应（包装对象缓存在节点 `user` 数据里，保证 `===` 恒等）。
- 优先级：

| 优先级 | API |
| :--- | :--- |
| **P0** | `EventTarget/Event/CustomEvent/MouseEvent/KeyboardEvent/FocusEvent/InputEvent/UIEvent`；`Node/Element/HTMLElement` 及常用子类（`HTMLAnchor/Image/Input/TextArea/Select/Option/Form/Button/Script/Link/Style/Template/IFrame/Canvas`）；`Document`（`createElement/createElementNS/createTextNode/createDocumentFragment/createComment`、`getElementById/getElementsBy*`、`querySelector(All)`、`head/body/documentElement/title/cookie/readyState/visibilityState/activeElement/currentScript/referrer`）；`DOMTokenList`、`NamedNodeMap/Attr`、`NodeList/HTMLCollection`（实时集合）、`dataset`、`CSSStyleDeclaration`（`element.style`、`getComputedStyle`）、`getBoundingClientRect/getClientRects`、`offset*/client*/scroll*`、`scrollIntoView/scrollTo/scrollBy`、`innerHTML/outerHTML/insertAdjacentHTML/textContent/innerText`；`Window`（`window/self/globalThis/top/parent/frames`、`innerWidth/innerHeight/devicePixelRatio/scrollX/scrollY`、`setTimeout/setInterval/clear*`、`requestAnimationFrame`、`queueMicrotask`、`requestIdleCallback`、`matchMedia`、`getSelection`（基础）、`atob/btoa`、`structuredClone`、`postMessage`）；`Location`、**`History`（`pushState/replaceState/popstate`，SPA 路由必需）**、`Navigator`（`userAgent/language(s)/platform/onLine/cookieEnabled/hardwareConcurrency/sendBeacon`）、`Screen`；`localStorage/sessionStorage`；**`fetch/Headers/Request/Response/AbortController/AbortSignal`**、`XMLHttpRequest`（异步，`responseType` text/json/arraybuffer/blob）；`URL/URLSearchParams`（基于 Lexbor URL）；`TextEncoder/TextDecoder`（UTF-8 + GBK，基于 Lexbor encoding）；`crypto.getRandomValues/randomUUID`（`pxe_getrandom`）；`performance.now/timeOrigin/mark/measure`（基础）；**`MutationObserver`、`IntersectionObserver`（懒加载必需）、`ResizeObserver`**；`Image()` 构造函数；`console.*`（输出到内置控制台） |
| **P1** | **`customElements` + Shadow DOM**（`attachShadow`、`<slot>`、`:host`、`::slotted` 简化版、组合树渲染——bilibili 评论区需要）；`Blob/File/FileReader/FormData`；`DOMParser/XMLSerializer`；`Range/Selection` 完整版；`CSSStyleSheet`（`document.styleSheets`、`insertRule`、constructable stylesheets）；`indexedDB`（fake-indexeddb）；`Intl` 最小实现（`DateTimeFormat/NumberFormat/Collator` 覆盖 zh-CN/en-US，JS 自研垫片）；`HTMLCanvasElement.getContext('2d')`（基于 plutovg） |
| **P2** | `Worker`（独立线程 + 独立 JSRuntime）、`WebSocket`、`BroadcastChannel`、`Notification`（拒绝）、`navigator.clipboard`、`<video>/<audio>`（只显示 poster/占位） |
- 未实现的 API 不暴露（而不是暴露一个抛异常的空壳），这样站点的特性检测能正常走降级分支。

**E4. JS 侧运行时与垫片（`js/runtime/*.js`，构建期预编译成字节码）**
- 用 JS 写更划算的部分：`Intl` 最小实现、`structuredClone`、fake-indexeddb、`EventTarget` 辅助逻辑等；全部原创或采用 MIT/Apache-2.0 代码并登记。

### Phase F：浏览器外壳与 UI（`apps/browser/browser.c`, `apps/browser/ui/`）

- 线程模型改造：UI 线程只负责输入、地址栏和合成；每个标签页一个渲染线程（`renderer/tab_thread.c`），通过无锁队列与 UI 交换“输入事件 / 帧位图 / 标题 / 加载进度 / 光标形状”。
- 标签页数 6 → **16**；后台标签页超过内存阈值时丢弃渲染状态，切回时重新加载。
- 地址栏：输入非 URL 时用默认搜索引擎（百度 / Bing 可选），基于历史和书签的补全；HTTPS 锁图标与证书信息。
- 加载进度条、停止加载、刷新/强制刷新（`Ctrl+F5` 跳过缓存）。
- 右键菜单：新标签打开链接、复制链接、复制文本、图片另存为、查看页面源代码、查看元素（简版）。
- 设置页 `neko://settings`：默认搜索引擎、UA 模式、JS 开关、图片开关、第三方 Cookie 策略、清除浏览数据（Cookie/缓存/存储/历史）、Cookie 管理、缩放默认值、内存上限。
- 内置页面：`neko://home`（新标签页）、`neko://about`（版本号与第三方组件许可证）、`neko://console`（JS 控制台日志和错误，调试站点兼容性非常关键）、`neko://net-internals`（请求列表、耗时、状态码、Cookie 收发）。
- 错误页：DNS 失败、连接超时、证书错误（可以“仍然继续”）、渲染线程崩溃（只影响该标签页，可重新加载）。
- 下载管理、书签、历史沿用 v2 的 `ui/` 模块，接入新网络层。

### Phase G：针对四个目标站点的兼容性专项

实施方法：每个站点建立“问题清单 → 最小复现页 → 修复 → 回归测试”闭环；问题按“DOM/CSS/布局/JS API/网络/Cookie”归类并分配给对应 Phase。重点关注项：

- **百度**：首页静态结构 + Sprite 背景定位；搜索结果页的 `float`/`table`/`inline-block` 混排；`<script>` 动态插入的 JSONP（`/sugrec`）；`BAIDUID` 等 Cookie 跨 `www.baidu.com` / `.baidu.com` 的 Domain 匹配；`document.write`。
- **Bing 中国**：首页背景图由 JS 写入 `style.backgroundImage`；`background-size: cover`；`fetch` + `sendBeacon`；区域/语言偏好 Cookie。
- **bilibili**：Vue 渲染/水合；`IntersectionObserver` 懒加载封面；Grid 信息流 + 媒体查询断点；`-webkit-line-clamp`；sticky 顶栏；`<picture>` 源选择（跳过 avif）；大量 `var()`；`fetch` 带 Cookie 访问 `api.bilibili.com`（同站跨子域，`credentials: include`、CORS）；页面 JS 计算的请求签名（只要 JS 引擎和 API 完整，就能和普通浏览器一样正常工作）；登录弹窗能关闭；评论区依赖 Shadow DOM（P1）。
- **知乎**：React SSR 正文直接可读；`<noscript>` 和 `data-original` 图片；登录引导浮层（`position: fixed` + 遮罩 + `overflow: hidden` 锁定 body 滚动）能关闭；如果服务端对未登录访问做限制，按实际返回结果显示，不做绕过。

### Phase H：测试与质量保障

| 层级 | 内容 | 运行环境 |
| :--- | :--- | :--- |
| 单元测试 | CookieJar（RFC 6265bis 用例、SameSite 矩阵、公共后缀、持久化往返）、HTTP 缓存、URL、编码判定、IDL 生成代码 | CI 宿主机 `gcc/g++` |
| WPT 子集 | 选取 `dom/`、`html/syntax/parsing`、`css/css-flexbox`、`css/css-grid`、`css/css-variables`、`css/css-values`、`cookies/` 中纯 testharness 的用例，在“宿主机无头构建”（同一套源码 + 输出 PNG 的 container）里运行，记录通过率基线，**只允许上升** | CI 宿主机 |
| 渲染回归 | 本地离线快照语料（四个站点的 HTML/CSS/JS 保存在开发者本地或 CI 私有缓存，**不提交进仓库**，避免内容版权问题）+ 自己编写的精简复现页（提交进仓库）；输出截图和参考截图（开发者本地用常见浏览器生成，只作对比，不分发）做感知差异比对，超阈值报警 | CI 宿主机 |
| 系统测试 | QEMU（`-netdev user`、KVM）启动 ISO，自动打开四个站点并截图；因为依赖外网，在 CI 里设为“不阻断发布”的任务，结果附在 Release 说明里 | CI / 开发机 |
| 实机 | 至少一台真机（有线 e1000 + Wi-Fi RTL8187L）完成 §三 的人工验收清单 | 人工 |
| 合规扫描 | 扫描 `third_party/` 中 `GPL/LGPL/AGPL/MPL` 关键词与 SPDX 标识；`docs/THIRD_PARTY_LICENSES.md` 与实际目录逐项核对 | CI（阻断） |
| 性能/内存 | 记录四个站点的首次绘制时间、加载完成时间、峰值内存、JS 堆，与上一版对比 | CI 宿主机 + QEMU |

### Phase I：版本、文档与发布

- `scripts/build_number.txt` → `410`；beta CI 使用 `PIXEL_NEKO_BUILD_SUFFIX=a` 生成 **26A410a**；`browser.pxi` `version = "3.0.0"`，`heap_max = 4G`，`stack_size = 1M`（QuickJS 解析深层嵌套需要更大的栈；渲染线程同样 1 MiB）。
- 新增 `docs/release-v26A410a.md`（沿用 400a/400b 的格式）；更新 `README.md` 浏览器章节、`apps/browser/engine/README.md` → 改写为 `apps/browser/README.md`（v3 架构）。
- `docs/THIRD_PARTY_LICENSES.md` 登记 §2.3 全部组件（上游地址、commit、保留文件、裁剪说明、协议全文路径）；ISO 内放 `system/licenses/` 目录收录协议全文，`neko://about` 可查看。
- 删除 v2 自研 `engine/`、`js/js_runtime.c`、`js/js_dom.c` 和 legacy HTTP 后端（v3 验收通过后的最后一个提交里删除）。

---

## 五、里程碑与工作量估算

| 里程碑 | 内容 | 退出标准 | 估算（人周） |
| :--- | :--- | :--- | :--- |
| **M0 技术验证（Spike）** | 宿主机上编译 litehtml + Lexbor 适配器 + 简单 container（输出 PNG），用离线快照渲染四个站点首屏；在 PXE 上编出最小 libc++ 程序 | 能出图；产出 litehtml CSS 能力差距清单（定稿 D2 工作量）；确认 picolibc/libc++ 能在 PXE 运行 | 2 |
| **M1 系统基础** | Phase A 全部 | posix 运行时示例应用、`VM_MAP`、256 Socket + 多 fd poll、SNTP 在 QEMU 通过；现有应用全部回归通过 | 4 |
| **M2 网络与 Cookie** | Phase B | curl + h2 + 代理 + CookieJar + 缓存单测全过；四个站点 HTML 和全部子资源能拉取，Cookie 正确保存/回传 | 3 |
| **M3 静态渲染** | Phase C + D（不含 JS） | 关闭 JS 时，百度首页/结果页、Bing 结果页、知乎问题页、bilibili 首页（SSR 部分）排版基本正确 | 6 |
| **M4 JS 平台** | Phase E（P0 API）+ 事件循环 | 四个站点 bundle 执行无致命错误；bilibili 信息流和封面懒加载、百度联想、Bing 背景图正常 | 6 |
| **M5 外壳与兼容专项** | Phase F + G + E 的 P1 | §三 全部 P0 达标，P1 尽量完成 | 4 |
| **M6 发布** | Phase H 收尾 + Phase I | CI 全绿、合规扫描通过、性能/内存达标，发布 26A410a pre-release | 1 |
| **合计** | | | **约 26 人周**（多人并行时 M1/M2 与 M3 可以同时进行） |

---

## 六、涉及的文件清单

### 6.1 修改的现有文件

| 文件 | 改动 |
| :--- | :--- |
| `include/neko_abi.h`, `arch/x86_64/syscall.c` | 新增 `VM_MAP/VM_UNMAP/VM_PROTECT (93–95)`、`SOCK_POLL_MULTI (96)`、`SOCK_WAKER`、时间/时区相关调用 |
| `kernel/mm/*`（虚拟内存管理） | 匿名映射、按需缺页、`heap_max` |
| `kernel/core/main.c` | SNTP 启动；字体共享映射（可选） |
| `net/socket.c`, `net/socket_internal.h`, `net/tcp.c`, `net/dns.c`, `net/net_config.c` | Socket 上限与每进程配额、多 fd poll、TCP 调优、DNS 多地址/缓存扩容、NTP 服务器配置 |
| `sdk/pxe_app.mk`, `sdk/crt/crt0_r3.asm`, `sdk/crt/pxe_pie.ld` | `PXE_RUNTIME=posix`、C++ RTTI/STL、TLS 初始化 |
| `sdk/include/pxe/{sys,mem,thread,format}.h`, `sdk/libpxe/runtime_r3.c` | 新系统调用封装、`.pxi heap_max` |
| `apps/cpanel/*` | 时区设置、NTP 服务器设置 |
| `wm/wm.c`（如需要） | 局部呈现 `present_rect` |
| `apps/browser/browser.c`, `browser.pxi`, `Makefile` | v3 外壳、线程模型、新的源码清单与编译选项 |
| `apps/browser/net/{cookie,download,proxy,tls}.c`, `browser_net.h` | CookieJar 重写、接入 curl、代理映射、TLS 配置（ALPN h2） |
| `apps/browser/compat/*` | 收缩，通用部分迁到 SDK |
| `apps/browser/ui/*` | 接入新网络层，新增设置/控制台/网络日志页面 |
| `scripts/make_iso.sh`, `scripts/build_number.txt`, `.github/workflows/build.yml` | 打包字体与协议文本；版本 410；新增宿主测试、WPT 子集、合规扫描、QEMU 站点截图任务 |
| `docs/THIRD_PARTY_LICENSES.md`, `README.md` | 组件登记与文档 |

### 6.2 新增文件/目录

- **SDK**：`sdk/libc/`（picolibc 及 PXE 系统调用桩）、`sdk/libcxx/`（libc++/libc++abi/libunwind 源码与构建 Makefile）、`sdk/libpxe/pthread.c`、`sdk/libpxe/bsdsock.c`、`sdk/include/{pthread.h,sys/mman.h,...}`
- **内核**：`kernel/time/sntp.c`、`include/sntp.h`
- **浏览器第三方库**：`apps/browser/third_party/{litehtml,plutovg,plutosvg,libwebp,woff2,libunibreak,curl,nghttp2,mimalloc,fake-indexeddb}/`
- **渲染层**：`apps/browser/renderer/{tab_thread.c,event_loop.c,doc.c,loader.c,lh_builder.cpp,neko_container.cpp,display_list.c,scroll.c,hit_test.cpp,font_service.c,image_cache.c,svg.c}`
- **JS 层**：`apps/browser/js/{qjs_host.c,module_loader.c,bytecode_cache.c}`、`apps/browser/js/idl/*.nidl`、`apps/browser/js/bindings/`（生成代码）、`apps/browser/js/runtime/*.js`
- **网络层**：`apps/browser/net/{transport_curl.c,cache.c,storage.c,psl_min.c,cors.c,hsts.c}`
- **脚本**：`scripts/gen_bindings.py`、`scripts/subset_fonts.py`、`scripts/license_scan.py`、`scripts/wpt_run.py`
- **系统数据**：`system/fonts/NotoSansSC-{Regular,Bold}.ttf`、`system/fonts/NotoSans-Bold.ttf`、`system/fonts/fonts.ini`、`system/licenses/`
- **测试**：`tests/browser/{cookie,cache,url,encoding}/`、`tests/browser/reduced/`（精简复现页）、`tests/browser/wpt_manifest.txt`
- **文档**：`docs/release-v26A410a.md`、`apps/browser/README.md`

---

## 七、关键风险与缓解

| 风险 | 影响 | 缓解 |
| :--- | :--- | :--- |
| litehtml 上游缺 Grid / `var()` / `calc()` / sticky / 内部滚动等能力，补齐工作量超预期 | M3 延期 | M0 先实测出差距清单再定排期；Grid 参考 Taffy 算法；修改集中在 `third_party/litehtml` 的补丁队列（`patches/`）里，便于跟进上游和回馈 |
| Lexbor DOM 与 litehtml 镜像不同步（JS 频繁改 DOM） | 显示错乱、崩溃 | 单一真源 + 变更钩子 + 每帧批量同步；调试版本里加“镜像一致性校验”，每帧对比两棵树 |
| picolibc + libc++ 在 PXE 上移植（TLS、`.init_array`、对齐、编译器内建函数） | M1 延期，阻塞 litehtml | 引入 `PXE_RUNTIME` 双轨，现有应用不受影响；M0 先验证最小 C++ 程序；`compiler_rt` 不足时引入 LLVM compiler-rt builtins（Apache-2.0 LLVM） |
| QuickJS 解释执行大体积 bundle（bilibili 数 MB）较慢 | 首屏慢 | 字节码缓存 + HTTP 缓存；解析优先渲染 SSR 内容（JS 执行前先出一帧）；慢脚本对话框代替硬中断 |
| 内存占用（DOM + JS 堆 + 图片） | 低内存机器 OOM | `heap_max` + mimalloc + 图片 LRU（解码后的位图按可见区域保留）+ 后台标签丢弃 + 每标签 JS 堆上限 |
| 站点更新导致兼容性回退 | 验收后又出问题 | 以“精简复现页 + WPT 通过率”为回归主线，真实站点截图只用于监控 |
| 站点的反自动化策略（验证页、未登录限制） | 部分页面不可用 | 明确不做绕过；标准 UA + 完整 Cookie/JS 语义，表现与普通浏览器一致；验证页交由用户手动完成 |
| 许可证污染（libcurl/picolibc 的可选模块、测试脚本） | 违反零 GPL 约束 | 只保留核心源码目录；`license_scan.py` 在 CI 阻断；逐文件核对 picolibc 的 `COPYING.picolibc`；`docs/THIRD_PARTY_LICENSES.md` 记录裁剪清单 |
| 中文字体协议（OFL 不在清单字面范围内） | 合规争议 | 沿用仓库已有 OFL 字体先例并在实施前请维护者确认；备用方案是继续用内核点阵字体（显示效果明显变差） |

---

## 八、实施前需要确认的决策

1. **中文字体**：是否同意按现有先例使用 Noto Sans SC（SIL OFL 1.1）？（推荐同意）
2. **默认 User-Agent**：是否同意默认使用“Chromium 兼容 + NekoBrowse/3.0”标记的 UA，并允许用户在设置里改回纯 NekoBrowse UA？（推荐同意，否则部分站点会返回降级页）
3. **SDK 运行时**：是否同意在 SDK 层引入 picolibc + LLVM libc++（以 `PXE_RUNTIME=posix` 方式可选启用，不影响现有应用）？这是采用任何成熟 C++ 布局引擎的前提。
4. **v2 自研引擎去留**：v3 验收后直接删除（推荐），还是保留为低内存模式的备用引擎？
