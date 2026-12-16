## Pixel Neko OS v26A410d — Snow Neko

本版针对 v26A410c 实机/VMware 反馈进行了深度修复与网络/加载性能优化，解决点击百度热搜链接后浏览器异常退出、百度页面加载长时间“假卡死”与搜索框点击无法输入、以及 B 站（bilibili.com）长期卡在 60% 和底层网络传输偏慢的问题（beta 分支预发布版）。

### 修复与优化内容

- **修复页面跳转（如点击百度热搜）时 QuickJS `JS_FreeAtomStruct` 断言崩溃（状态码 134）**
  - 修复 `apps/browser/renderer/tab_thread.c` 中 `tab_load_url()` 先调用 `neko_renderer_load_html()` 释放旧 Lexbor DOM 内存池、再调用 `tab_js_reset()` 销毁旧 QuickJS 运行时的释放后使用（UAF）缺陷；调整为在替换 DOM 之前先销毁旧页面 JS 运行时，避免 `neko_invalidate_all_nodes()` 与节点析构器踩踏已复用的堆内存导致 `JS_FreeAtomStruct`（`assertion "i != 0"`）异常退出。
  - 修复 `apps/browser/js/bindings_core.c` 中 `neko_node_finalizer()` 未释放 `neko_node_cache_t`，并在 `qjs_host.c` 销毁/重置阶段调用 `neko_script_reset()` 释放脚本表。
- **大幅提升内核网卡与 TCP 网络传输速度**
  - 扩大 `drivers/net/e1000.c` 的接收/发送描述符环（RX `32 → 256`、TX `16 → 64`）与单次轮询配额（`16 → 128`），消除 CDN 突发流量导致的 RX 环溢出丢包与 TCP 超时重传停顿。
  - 优化 `net/net_worker.c`：有网络收发活动时连续轮询让出而非强制睡眠 `2ms`，空闲睡眠缩短至 `1ms`。
  - 优化 `net/tcp.c` 与 `net/socket.c`：采用 RFC 6928 `IW10` 初始拥塞窗口（`10 × MSS`），并将环形缓冲区的逐字节取模拷贝改写为分段 `memcpy`。
  - 缩短 `arch/x86_64/syscall.c` 中 `NEKO_SYSCALL_SOCK_POLL_MULTI`（`5ms → 1ms`，加速 `libcurl` 唤醒）、`NEKO_SYSCALL_SOCK_POLL`（上限 `100ms → 2ms`）以及 `sdk/libpxe/runtime_r3.c` DNS 轮询间隔（`10ms → 2ms`）。
- **修复 B 站长期卡在 60% 与百度加载“假卡死”**
  - 重写 `apps/browser/renderer/neko_container.cpp` 的 `extract_font_faces()`：将逐条 `css.erase()` 改写为线性 `O(N)` 扫描，并对远端网络 `@font-face` 下载施加单文档上限（最多 6 个，带 `unicode-range` 的同字体族最多 2 个分片；`data:` 内联字体不限），解决 B 站 CSS 含 108 个 HarmonyOS `unicode-range` 子集字体在首帧前串行阻塞于 60% 的问题。
  - 在 `apps/browser/js/script_loader.c` 中跳过 `<script nomodule>` 传统兼容包，并新增增量脚本执行接口（`neko_js_begin_document_scripts` / `neko_js_step_document_scripts` / `neko_js_cancel_document_scripts`）；`tab_thread.c` 在首帧绘制后于主循环中逐条步进外链脚本并优先响应鼠标点击、键盘输入与停止/跳转命令，彻底消除百度加载期间长时间“假卡死”。
  - 收紧 `apps/browser/shell/renderer_platform.c` 子资源超时时间（样式/脚本 `8s`，图片/字体 `5s`），避免单个慢速 CDN 长期拖垮整页。
- **修复百度搜索框点击与输入体验**
  - 在 `apps/browser/third_party/litehtml/src/document.cpp` 的 `on_lbutton_down()` 中，当点击 `cursor: text` 输入包装容器（如百度 `#chat-input-main` / `.chat-input-container` 内部空白区，非链接/按钮）时，自动将焦点落到容器内可见可编辑 `<textarea>` / `<input>`，解决点击大搜索框中下部空白处无法聚焦顶行无边框 `<textarea>` 的问题。
  - 在 `apps/browser/renderer/renderer.cpp` 中补齐无 `utf8` 缓冲时的可打印 ASCII 键回退输入路径。
