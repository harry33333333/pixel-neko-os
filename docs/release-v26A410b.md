## Pixel Neko OS v26A410b — Snow Neko

本版针对 v26A410a 实机/VMware 反馈进行了多项关键修复，解决内置应用无法启动、控制面板白屏、浏览器访问百度/知乎崩溃、网页输入框无法聚焦输入以及滚动条与桌面拖拽异常等问题（beta 分支预发布版）。

### 修复内容

- **修复 Ring 3 应用堆上限 32 位溢出导致内置软件无法启动与控制面板无内容**
  - 修复 `sdk/include/pxe/format.h` 中 `PXE_HEAP_MAX_LIMIT` 使用 `4u * 1024u * 1024u * 1024u` 导致 32 位无符号整型溢出为 `0`，使所有依赖 `sbrk` 堆分配的 Ring 3 应用（文件管理、记事本、命令提示符、图片查看器、媒体播放器、视频播放器）启动即退出，且控制面板离屏画布 `realloc` 失败导致窗口空白的问题。
  - 将 `PXE_HEAP_MAX_DEFAULT` / `PXE_HEAP_MAX_LIMIT` 修正为 64 位 `ULL` 常量，并补充 `_Static_assert` 编译期断言防止回归。
- **修复 Neko Browse v3 打开百度、知乎触发 `#PF` 页错误崩溃**
  - 修复 `apps/browser/renderer/font_service.c` 在加载不支持的 `@font-face` 格式（如 WOFF1/EOT/非 SFNT 载荷）时未检查 `stbtt_GetFontOffsetForIndex()` 返回 `-1`，直接传入 `stbtt_InitFont()` 导致 `stbtt__find_table` 越界访存（`data + 0xFFFFFFFF + 4`）崩溃的问题。
  - 新增 SFNT 头与表目录边界校验，并在 `apps/browser/renderer/neko_container.cpp` 的 `@font-face` 解析中优先选择 `woff2`/`ttf`/`otf` 并跳过不支持的 `eot`/`woff1`/`svg` 候选。
- **修复网页点击/输入框无法输入文字与 `data:` 图片加载**
  - 修复 `apps/browser/renderer/tab_thread.c` 将 IPC 鼠标按键掩码（`BIPC_BTN_LEFT=1`）直接透传给期望索引值（`0=左键, 1=中键, 2=右键`）的渲染器接口，导致左键点击被误判为中键、所有网页输入框（含 Bing 搜索框）无法点击聚焦的问题。
  - 修复 `apps/browser/renderer/lh_builder.cpp` 在 JS 触发 DOM 重建后丢失当前输入焦点与文本光标/选区的问题。
  - 在 `apps/browser/renderer/image_cache.c` 中新增 `data:` URI（Base64 与百分号编码 SVG/位图）本地解码，修复 Bing 等站点内联图标加载失败的问题。
- **修复浏览器滚动条拖拽、滚轮速度与桌面拖拽跳回**
  - 修复 `apps/browser/ui/shell_input.c` 中 `sh_point_in_content()` 在滚动条命中判断之前提前返回导致右侧滚动条完全无法点击/拖拽的问题，并在拖拽期间锁定滚动条滑块状态（`browser_shell.c`）。
  - 修复网页滚轮事件按单像素（`1px/格`）传递导致滚轮几乎无效的问题，统一为 `48px/格` 并保留多格滚轮幅度，同时允许在滚动条区域响应滚轮。
  - 修复 `kernel/desktop.c` 中 `save_layout()` 未同步更新内存布局缓存 `g_layout[]`，导致桌面图标拖拽后一旦触发刷新就跳回旧位置的问题；同时修正 `wm/wm.c` 超出屏幕尺寸的窗口拖拽边界钳制顺序。
