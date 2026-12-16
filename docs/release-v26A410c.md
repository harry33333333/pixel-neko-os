## Pixel Neko OS v26A410c — Snow Neko

本版针对 v26A410b 实机/VMware 反馈进行了多项修复与性能优化，重点解决控制面板底部按钮裁切与时区显示异常、浏览器窗口放大/缩放后网页不重排、百度搜索框无法点击输入、浏览器运行卡顿与退出断言崩溃，以及 Bing 壁纸与主流中文网站图片加载问题（beta 分支预发布版）。

### 修复与优化内容

- **修复控制面板底部操作按钮被裁切与时区显示错误**
  - 调整 `apps/cpanel/cpanel.c` 与 `apps/cpanel/cpanel_internal.h` 默认窗口高度（`420 → 456`，紧凑面板高度 `440 → 426`），使底部的“应用模式 / 保存 (.pse) / 确定”按钮完整显示，并在内容超出可视区时绘制右侧滚动条。
  - 修复 `apps/cpanel/cpanel_general.c` 判断 `pxe_time_get_timezone()` 返回值写为 `== 0`（实际成功时返回字符串长度 `>= 0`），导致已设置 `Asia/Shanghai` 却始终显示 `UTC` 的问题。
- **修复浏览器窗口最大化/缩放后页面不重排**
  - 在 `litehtml` 新增 `document::viewport_changed()`，在窗口尺寸、DPI 缩放或网页缩放比例变化时自动刷新 `m_media`、重算 `@media` 查询与 `vw`/`vh` 样式并重建渲染树。
  - 修复 `apps/browser/renderer/tab_thread.c` 对 `BIN_RESIZE` 的处理：同步更新标签页配置与 JS 视口尺寸（`window.innerWidth`/`innerHeight`）并派发 `window` `resize` 事件；同时在 `apps/browser/ui/shell_input.c` 为 `BIN_MOUSE_MOVE` 留出队列余量，避免高频鼠标移动挤掉 `BIN_RESIZE` 等关键事件。
- **修复百度搜索框无法点击输入与 QuickJS 退出断言崩溃**
  - 为 `litehtml` 完整实现 CSS `pointer-events`（`auto`/`none`/`all`）属性解析、继承与命中测试穿透，解决百度首页输入框上方全覆盖 `pointer-events: none` 装饰层拦截鼠标点击导致 `<textarea id="chat-textarea">` 无法聚焦的问题。
  - 修复 `apps/browser/renderer/lh_builder.cpp` 与 `apps/browser/renderer/neko_container.cpp` 误覆盖 Lexbor `node->user` 指针（该字段归 QuickJS 包装对象缓存独占）导致的焦点元素身份错乱与退出时 `JS_FreeAtomStruct`（`assertion "i != 0"`）崩溃。
  - 新增 `neko_js_dispatch_key_event()`，为 `keydown`/`keyup` 派发携带完整 `key`/`code`/`keyCode`/`which` 及修饰键的 `KeyboardEvent` 并正确处理 `event.preventDefault()`。
- **优化浏览器流畅度与 CPU 占用**
  - 合并连续 `PXE_EV_MOUSE_MOVE` / `BIN_MOUSE_MOVE` 事件；仅在 `neko_renderer_needs_layout()` 为真时才重新光栅化整帧，避免鼠标悬停空转与后台 `requestAnimationFrame` 持续触发 2.6MB 全屏重绘风暴。
  - 对 `requestAnimationFrame` 节流至 ~60fps（16ms 间隔），为空闲与后台帧让出合理睡眠时间片，对 `BMSG_TITLE` 去重，并将 `browser_v3.c` 的 `cv_blit()` 改写为按扫描行 `memcpy`。
- **增强图片加载与主流中文网站兼容性**
  - 实现 `HTMLImageElement.src` 异步 `load`/`error` 事件派发（自动识别并拒绝解码器不支持的 AVIF/HEIC/JXL 格式以触发站点回退到 WebP/JPEG/PNG）、`HTMLImageElement.prototype.decode()` Promise，以及修正 `complete` / `naturalWidth` / `naturalHeight`，修复 Bing 首页每日壁纸无法加载的问题。
  - 在 `lh_builder.cpp` 中增加主流站点懒加载图片属性回退（`data-actualsrc`、`data-original`、`data-src`、`data-lazy-src`、`data-lazyload`），在 `image_cache.c` 中开启 BMP 解码，并在 `policy.c` 的图片 `Accept` 请求头中显式声明 `image/jpeg` 与 `image/gif`。
