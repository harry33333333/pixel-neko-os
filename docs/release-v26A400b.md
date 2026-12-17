## Pixel Neko OS v26A400b · Snow Neko

本版在 v26A400a（网络协议栈、Wi-Fi、全屏与 Neko Browse v2）基础上，根据首轮实机测试反馈修复设置与控制面板、系统信息网卡刷新、浏览器字体与滚动条，并补强网页排版引擎。

- **控制面板与 PING**：
  - 控制面板窗口改为固定 480×420，移除 `RESIZABLE`、`ALLOW_FULLSCREEN` 与标题栏 Zoom，不再允许缩放/最大化/全屏。
  - 修复网络与代理页的 Ping 测试：改用与命令行 `PING` 相同的等待循环，并让 `NET_CTRL_PING` 按 10 ms 分片轮询，避免单次 sleep 被调度器提前唤醒而误报 `-110 (ETIMEDOUT)`。
- **系统信息**：
  - 不再读取不存在的 `\PROC\net`，改为通过 `NET_CTRL_GET_COUNT/GET_IFACE` 实时查询默认网卡，显示 `driver (iface)`、链路、MAC、IPv4/子网掩码/网关/DNS。
  - 每 500 ms 自动刷新网络信息（DHCP 完成、网卡热插拔、链路变化都会更新）；驱动页中的内核内建网卡显示为“内建驱动 / (built-in)”并列出驱动名（如 e1000）与 Network 类。
- **Neko Browse v2**：
  - 打包并加载 Noto Sans Regular（SIL OFL 1.1）TrueType 字体，通过 stb_truetype 渲染英文小字号文本，解决 13px/12px 网页文字锯齿、发糊问题；中文继续回退到内核共享 CJK 点阵字体。
  - 页面视口右侧新增常驻滚动条轨道与滑块：支持点击轨道翻页、拖动滑块与滚轮滚动，网页宽度相应收窄避免遮挡。
  - 修复多处 CSS 布局错误：相对定位块级元素现在正确应用 `margin:auto` 居中；`inline-block` 元素计入行内首选宽度；带 `min-height/max-height` 的容器在布局子元素前使用最终使用高度（百分比高度子元素按实际高度解析）；`overflow:hidden` 只裁剪内容/子元素，不再裁掉元素自身背景与边框。
  - 上述修复显著改善百度等现代门户的首页排版（顶部导航横向排列、Logo 与搜索框居中并位于正确位置、输入框边框可见）。
- **版本与合规**：
  - 版本号更新为 `v26A400b`；新增的 Noto Sans 字体与许可证登记到 `docs/THIRD_PARTY_LICENSES.md` 并随 ISO 的 `system/fonts/` 分发；全项目继续避免 GPL/LGPL。

其余 v26A400a 已交付的 Phase 0–6 能力保持不变，发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件与源码快照。
