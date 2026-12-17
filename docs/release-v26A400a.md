## Pixel Neko OS v26A400a · Snow Neko

本次预发行版完成网络架构、无线驱动、窗口全屏化、控制面板与原生浏览器的全面升级（Beta 分支）。

- **底层基础设施（Phase 0）**：
  - 新增内核 ChaCha20 + SHA-256 CSPRNG（融合 RDRAND/RDSEED、TSC 抖动与输入/网络事件时间戳），新增 `GETRANDOM (89)` 系统调用与 `pxe_getrandom()`。
  - 网络初始化拆分为 `net_core_init()` / `net_boot_start()`，在 VFS、Settings 与 PDEVICE 驱动加载之后再初始化网卡并读取 `system\net.ini`；网络协议栈移至独立 Ring 0 网络工作线程，不再占用合成器帧循环。
  - 修复 PCIe ECAM 配置空间 `offset` 截断（`uint8_t` → `uint16_t`）、EHCI/OHCI Bulk 多包 Data Toggle 错乱；Ring 3 CRT 支持 `.init_array` 构造器调用。
- **窗口最大化与全屏（Phase 1）**：
  - 新增 `PXE_WIN_STATE_NORMAL/MAXIMIZED/FULLSCREEN`、`PXE_WIN_NO_MAXIMIZE`、`PXE_WIN_ALLOW_FULLSCREEN`、`PXE_EV_STATE_CHANGE`、`WIN_SET_STATE (28)`、`F10/F11` 键码与 Shift/Alt 修饰键透传。
  - 标题栏新增 Zoom 按钮、支持双击标题栏切换最大化、Alt+F10 最大化、F11 真全屏；全屏隐藏标题栏与 20px 顶栏，鼠标触顶唤出顶栏及退出提示，Alt+Tab 切走自动恢复顶栏。
  - 动态分辨率切换时安全扩容并重新映射 Ring 3 窗口共享显存，避免高分屏全屏裁切。
  - 浏览器、视频播放器（F11/F/双击、3 秒自动隐藏控制栏）与图片查看器图片应用均适配全屏；修复浏览器窗口遗漏 `RESIZABLE` 的使用体验。
- **多网卡全双工网络协议栈（Phase 2）**：
  - 多网卡注册表（最多 8 张网卡）、热拔出注销与自动回退、有线/无线默认接口选择与首选接口配置。
  - 64 个并发 TCP/UDP Socket，完整 TCP 状态机（含 TIME_WAIT）、128 KiB RX / 64 KiB TX 动态环形缓冲、窗口缩放、16 段乱序重组、SRTT/RTO 指数退避、基础 Reno 拥塞控制与半关闭。
  - 新增系统调用 84–92：`SOCK_OPEN/CONNECT/SEND/RECV/CLOSE/SOCK_POLL/GETRANDOM/NET_CTRL/SOCK_SHUTDOWN`，兼容旧 80–83 一次性请求接口。
  - DHCPv4 多 DNS 解析与 T1/T2 后台续租；DNS 主备故障切换、64 条 TTL 缓存与 UDP→TCP 回退；全局 HTTP/SOCKS5 代理配置与 `system\net.ini` 持久化。
- **无线与 USB 基础（Phase 3）**：
  - USB 动态 VID/PID 驱动注册表、`probe/disconnect` 热插拔回调与异步 Bulk URB 队列。
  - 802.11 统一抽象层（SoftMAC/FullMAC、Wi-Fi 6/7 能力位图）、扫描/认证/关联 MLME 状态机与 WPA2-PSK 四步握手 + 软件 AES-128-CCMP（含 PBKDF2/HMAC-SHA1、重放计数器、WPA3-SAE 预留）。
  - Realtek RTL8187L USB 驱动（寄存器/EEPROM/射频初始化、TX 描述符、RX 状态解析、独立工作线程）。
- **控制面板与顶栏联动（Phase 4）**：
  - 控制面板重构为三标签页（显示与系统 / 网络与代理 / Wi-Fi），支持接口选择、DHCP/静态 IPv4、主备 DNS、HTTP/SOCKS5 代理、扫描热点、密码输入、已保存网络管理及应用/保存配置。
  - 顶栏网络图标区分有线/ Wi-Fi 信号格数/未连接，悬停显示接口与 SSID/IP，点击打开控制面板 Wi-Fi 页。
- **Neko Browse v2（Phase 5）**：
  - 集成 Mbed TLS 3.6 LTS（Apache-2.0）与 CCADB 根证书库、HTTP/1.1 并发/Keep-Alive/重定向/分块/gzip/deflate/br 解压、HTTP/SOCKS5 代理、CookieJar、表单 GET/POST。
  - 自研容错 HTML5 DOM + CSS3 级联样式引擎：盒模型/Flexbox/表格/定位/浮动/行内混排布局、stb_image 图像解码、点阵 ASCII 与内核 CJK 共享字体（可选 stb_truetype 接入）、表单交互、多标签、书签/历史与下载到 `Downloads`；Lexbor 2.7.0 源码已一并引入备选。
- **交互增强（Phase 6）**：
  - 内置紧凑 JavaScript 运行时（DOM/事件/Fetch/XHR/定时器/localStorage、200ms 执行上限与 64 MiB 堆限制，支持内联/外链脚本与 on* 事件属性），QuickJS-NG 0.18.0 源码已一并引入备选；新增 PCIe MSI/MSI-X 与动态 LAPIC 向量路由、内核固件加载器，以及 WPA3-SAE/PMF/HE/EHT 能力解析预留接口。
- **版本与合规**：
  - 版本号更新为 `v26A400a`，GitHub Actions 支持 `beta` 分支自动构建并在全量测试通过后发布 pre-release；新增第三方组件均登记于 `docs/THIRD_PARTY_LICENSES.md`，全项目保持零 GPL/LGPL。

发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件和源码快照。
