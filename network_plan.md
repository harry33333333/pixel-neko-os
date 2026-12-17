# Pixel Neko OS 网络、无线驱动、控制面板、窗口全屏化与现代化浏览器开发计划

> **文档状态**：架构设计与分阶段实施计划（基于当前仓库 `Build 355f` 代码实测审计）  
> **硬性协议约束**：全项目严禁引入任何 GPL / LGPL 协议代码或驱动源码；所有新增第三方库及规范参考严格限定在 **MIT、BSD-2/3-Clause、ISC、Apache-2.0、zlib、0BSD、CC0 / Public Domain** 等宽松非 GPL 协议范围内，并同步维护 [`docs/THIRD_PARTY_LICENSES.md`](docs/THIRD_PARTY_LICENSES.md)。

---

## 一、仓库现状深度审计与核心瓶颈

通过对 `wm/`、`net/`、`drivers/`、`apps/cpanel/`、`apps/browser/`、`kernel/`、`fs/` 及 `sdk/` 的完整检索，当前系统基础架构与关键限制如下：

| 子系统 | 现有实现 | 关键瓶颈与已发现缺陷 |
| :--- | :--- | :--- |
| **窗口管理器 (`wm/wm.c`, `kernel/desktop.c`)** | 内核态合成器，最多 32 个动态 PXE 窗口（`wm_dyn_win_t`）；无 Dock/任务栏，采用顶部 **20px 菜单栏** + 经典 Mac 折叠（Shade）按钮；`PXE_WIN_RESIZABLE` 窗口创建时预分配 `max(screen_w, cw, 1280) × max(screen_h, ch, 1024)` 共享显存，支持 `PXE_WIN_TRIPLE_BUF` 与无遮挡 Direct Scanout 快速路径。 | 1. 标题栏仅绘制 Close 与 Shade 按钮，**完全缺失最大化（Maximize）与全屏（Fullscreen）机制**。<br>2. 顶部 20px 菜单栏无自动隐藏/全屏让位逻辑。<br>3. `ev.modifiers` 仅传递 `PXE_MOD_CTRL`，未透传 `Shift`/`Alt`，也无 `F10`/`F11` 键码。<br>4. **现有 Bug**：`apps/browser/browser.c:383` 创建窗口时 `desc.flags = 0`（遗漏 `PXE_WIN_RESIZABLE`），且 `wm_pxe_win_create` 未同步 `.pxi` 中的 `RESIZABLE` 标志。 |
| **网络协议栈 (`net/*.c`, `include/neko_abi.h`)** | 6 个文件共 969 行：单全局网卡 `g_netif`、16 项 ARP、IPv4（无分片重组）、ICMP Ping、内部 UDP（仅硬编码分派 DHCP 67/68 与 DNS 53）、单次请求/响应 TCP（`NEKO_NET_TCP_EXCHANGE`）。系统调用为 80–83（`NET_BEGIN`/`STATUS`/`READ`/`CLOSE`）。 | 1. **全局并发度 = 1**：全系统仅有一个 `struct net_job`，无法并发下载子资源或同时运行多应用联网。<br>2. **非全双工流式 TCP**：单次请求上限 1 KiB、响应静态缓冲上限 64 KiB，不支持交互式多轮收发（**无法承载 TLS 握手、长连接、大文件下载、HTTP POST**），无乱序重组、无窗口缩放、无拥塞控制。<br>3. **单网卡/单 DNS/无代理**：`net_register_netif` 拒绝第二张网卡；无注销接口；仅保存单个 DNS 且无缓存；无静态 IPv4 设置系统调用；无代理配置。<br>4. **轮询瓶颈**：`net_poll()` 仅在合成器帧循环中关中断持有 `net_lock` 执行（~4ms 一次），限制吞吐并禁止驱动阻塞。<br>5. **零加密/随机数**：无 CSPRNG、无 TLS/X.509。 |
| **USB 与网卡驱动 (`drivers/usb/`, `drivers/net/`, `drivers/bus/`)** | 完整实现 xHCI/EHCI/OHCI/UHCI 四种 HCD、Hub 热插拔、HID、USB Mass Storage (BOT)；内置 `e1000` 和 `rtl8139` 纯轮询有线网卡驱动。内核具备 `dma_alloc`、`spinlock_t`、`kmutex_t` 和 Ring 0 内核线程（`process_create_r0_thread`）。 | 1. **USB 缺乏异步 Bulk URB**：`ehci_bulk`/`xhci_bulk`/`ohci_bulk`/`uhci_bulk` 均为 500–3000ms 同步忙等，绝对不能在关中断的 `net_poll()` 中调用。<br>2. **USB 设备分派硬编码**：`usb_core.c` 仅硬编码识别 HUB/HID/MSC，无动态 VID:PID 驱动注册表与 `disconnect` 回调。<br>3. **现有 Bug**：`ehci_bulk`/`ohci_bulk` 传输后无条件 `endpoint->toggle ^= 1`，多包 Bulk 传输会导致 Data Toggle 错乱；`drivers/bus/pci.c` 中 ECAM `offset` 参数为 `uint8_t`，截断了 `>= 0x100` 的 PCIe 扩展配置空间。<br>4. **无无线子系统**：零 802.11/Wi-Fi 代码；未来 PCIe Wi-Fi 6/7 还缺 MSI/MSI-X 与固件加载器。 |
| **控制面板与持久化 (`apps/cpanel/`, `kernel/ui_settings.c`, `fs/`)** | Ring 3 PXE 应用（持有 `PXE_FLAG_SYS_SETTINGS`），单页垂直面板，无标签页，无网络/Wi-Fi UI。FAT12/16/32 与 exFAT 读写完整可用，系统配置存放于 `<sysdrive>:\system\PIXEL.pse`（A/B 双槽二进制）与 `assoc.ini`。 | 1. **启动时序冲突**：`kernel/core/main.c:793` 的 `net_init()` 在 `storage_init()`、`vfs_init()`、`settings_init()` 和 `pdv_autoload_boot_drivers()` **之前**执行，导致启动阶段无法读取磁盘上的网络/Wi-Fi/代理配置。<br>2. 缺乏网络配置的持久化文件与读写系统调用。 |
| **原生浏览器 (`apps/browser/`, `sdk/`)** | Ring 3 独立 PIE `.pxe` 应用（虚拟堆最高 1 GiB，支持真抢占多线程 `pxe_thread_create` + futex，支持 C11 与无异常/无 RTTI 的 C++，已有 OpenH264 移植先例）。当前 `browser.pxe` 仅 ~750 行，支持明文 HTTP、64 KiB 上限、单遍等宽字符网格排版，显式拒绝 HTTPS/图片/CSS/表单/下载。 | 1. 受限于内核网络 ABI（单连接 + 64 KiB 上限 + 无流式 TCP）。<br>2. 仅支持固定 8×16/16×16 点阵字体，无矢量字号渲染。<br>3. `runtime_r3.c` 的基础链表 `malloc` 在高频 DOM/CSS 小对象分配下易产生性能退化；`crt0_r3.asm` 未调用 `.init_array`（若引入 C++ 组件需补全）。<br>4. 可直接复用仓库内已有的 freestanding DEFLATE/PNG/JPEG/BMP 解码器（`apps/viewer/viewer.c` / `wm/image_dec.c`）。 |

---

## 二、总体架构设计与宽松协议技术选型

### 2.1 系统分层架构

```mermaid
flowchart TD
    subgraph Userland["Ring 3 PXE 应用层"]
        Browser["Neko Browse v2 (apps/browser)<br/>多标签 / 下载管理 / 表单 / 书签"]
        CPanel["控制面板 (apps/cpanel)<br/>常规显示 | 网络与代理 | Wi-Fi"]
        VPlayer["视频/图片应用 (vplayer / viewer)<br/>F11 全屏 & Direct Scanout"]
    end

    subgraph BrowserEngine["Neko Browse 渲染与网络栈 (纯宽松协议)"]
        HTTP["HTTP/1.1 并发客户端<br/>Keep-Alive / Proxy / gzip+br / Cookie"]
        TLS["Mbed TLS 3.6 LTS (Apache-2.0)<br/>TLS 1.2/1.3 + CCADB CA 根证书"]
        Render["Lexbor HTML5+CSS3 (Apache-2.0)<br/>+ Box/Flex/Table 布局 + stb_truetype + 图像解码"]
        JS["QuickJS-NG (MIT)<br/>轻量 DOM/Fetch/Event 绑定"]
    end

    subgraph ABI["内核系统调用 ABI (include/neko_abi.h)"]
        WinABI["窗口状态 ABI: Maximize / Fullscreen / F11"]
        SockABI["全双工多 Socket ABI: OPEN/CONNECT/SEND/RECV/POLL"]
        NetCtrlABI["网络控制 ABI: 多网卡/静态IP/DNS/代理/Wi-Fi/GETRANDOM"]
    end

    subgraph Kernel["内核态子系统"]
        WM["窗口合成器 (wm/wm.c)<br/>工作区/全屏隐顶栏/状态恢复"]
        NetCore["多网卡 TCP/UDP/IPv4 协议栈 (net/)<br/>独立 Net Worker 线程 + net.ini 持久化"]
        WiFiCore["802.11 统一抽象层 (net/wifi/)<br/>SoftMAC & FullMAC / MLME / WPA2-CCMP / WPA3-SAE 预留"]
        USB["USB 核心与异步 Bulk URB (drivers/usb/)<br/>EHCI / xHCI 异步管道 + VID:PID 注册表"]
        Drivers["网卡驱动层<br/>e1000 / rtl8139 / RTL8187L (USB) / 未来 Wi-Fi 6/7"]
    end

    Browser --> HTTP
    Browser --> Render
    Browser --> JS
    HTTP --> TLS
    TLS --> SockABI
    CPanel --> NetCtrlABI
    Browser --> WinABI
    VPlayer --> WinABI

    WinABI --> WM
    SockABI --> NetCore
    NetCtrlABI --> NetCore
    NetCtrlABI --> WiFiCore
    NetCore --> WiFiCore
    NetCore --> Drivers
    WiFiCore --> Drivers
    Drivers --> USB
```

### 2.2 第三方组件与许可证合规清单（零 GPL / LGPL）

所有新增依赖均在引入时同步登记到 [`docs/THIRD_PARTY_LICENSES.md`](docs/THIRD_PARTY_LICENSES.md)：

| 组件 / 参考来源 | 用途 | 许可证 | 集成方式与理由 |
| :--- | :--- | :--- | :--- |
| **Mbed TLS 3.6 LTS** | TLS 1.2 / 1.3、X.509 校验、AES-CCMP / SHA-256 / PBKDF2 / ECC | **Apache-2.0**（双许可中显式选用 Apache-2.0） | 纯 C99 freestanding 友好，原生支持 TLS 1.3 与现代密码套件；加密原语同时可供内核 Wi-Fi WPA2/WPA3 复用或独立编译。 |
| **CCADB Public Root CSV** | 构建期生成 `system/CAROOTS.PEM` 根证书信任库 | **CDLA-Permissive-2.0**（CCADB 当前公开数据许可；宽松非 GPL，署名要求已登记） | 由宿主 Python 脚本从 CCADB 公开数据筛选主流根证书生成，避免引入 MPL-2.0/GPL 证书包。 |
| **Lexbor** | HTML5 DOM 树构建、CSS3 解析与选择器、URL/字符集编码 | **Apache-2.0** | 纯 C99、零外部依赖、符合 WHATWG HTML5/CSS3 规范，无需引入庞大 C++ STL，完美契合 freestanding Ring 3。 |
| **QuickJS-NG** | 现代网站交互所需的 ES2023 JavaScript 引擎 | **MIT** | 纯 C11、体积小、启动快、内存占用低，通过 `compat/` 轻量数学与 libc shim 即可在 Ring 3 运行。 |
| **stb_truetype** | TrueType 矢量字体光栅化（多字号/字重排版） | **MIT / Unlicense** | 单头文件纯 C，搭配字形图集缓存与 SIL OFL 1.1 轻量字体（回退至 `FONT_CJK.FNT`）。 |
| **miniz** / **Brotli (dec)** | HTTP `Content-Encoding: gzip, deflate, br` 解压 | **MIT** | 纯 C 实现，无外部依赖，覆盖现代网站绝大多数压缩编码。 |
| **stb_image** + **nanosvg**（或复用 `viewer.c`） | 补齐 GIF/WebP/SVG 网页图片解码（PNG/JPEG/BMP 优先复用仓库现有代码） | **MIT / zlib** | 轻量单头文件，必要时可选引入 **libwebp**（**BSD-3-Clause**）支持现代 WebP 图片。 |
| **OpenBSD / FreeBSD `urtw(4)`** | Realtek RTL8187L + RTL8225/z2 寄存器与射频校准**规范参考** | **ISC / BSD-2-Clause** | 严格参照现有 `docs/THIRD_PARTY_LICENSES.md` 第 1.2 节方式，仅作硬件寄存器与时序参考，独立编写 freestanding C11 驱动，绝不接触 Linux `rtl8187`（GPLv2）。 |

---

## 三、分阶段开发实施计划（Phase 0 → Phase 6）

### Phase 0：底层基础设施修复、熵池与启动时序重构
**目标**：消除阻断后续阶段的底层缺陷，建立安全随机数源与可持久化网络启动流程。

1. **内核熵池与 `NEKO_SYSCALL_GETRANDOM`（系统调用号 `89`）**：
   - 新增 `kernel/core/random.c` + `include/random.h`：融合 `RDRAND`/`RDSEED`（检测 `PXE_CPU_RDRAND`）、TSC 抖动、APIC 节拍、键鼠/网卡事件时间戳，通过 ChaCha20/SHA-256 DRBG 为内核（Wi-Fi 4-Way Handshake Nonce）和 Ring 3（Mbed TLS）提供高质量随机数。
2. **拆分网络启动时序（`kernel/core/main.c`）**：
   - 将 `net_init()` 拆分为 `net_core_init()`（初始化锁、套接字表、网卡注册表）与 `net_boot_start()`（在 `storage_init()` → `vfs_init()` → `settings_init()` → `pdv_autoload_boot_drivers()` 之后调用）。
   - 保证 `<sysdrive>:\system\net.ini` 中的静态 IPv4、Wi-Fi 已知网络与全局代理配置在接口启动前已被加载。
3. **修复已发现的底层缺陷**：
   - 修复 `drivers/bus/pci.c` 中 `ecam_address()` / `pci_ecam_read()` / `pci_ecam_write()` 的 `offset` 类型从 `uint8_t` 扩大为 `uint16_t`（为未来 PCIe Wi-Fi 6/7 扩展配置空间扫清障碍）。
   - 修复 `drivers/usb/hcd/usb_ehci.c` 与 `usb_ohci.c` 中 Bulk 传输的 Data Toggle 计算错误（按实际传输包数奇偶翻转或直接回读 qTD/TD 最终 DT 位）。
   - 在 `sdk/crt/crt0_r3.asm`（可选预留）补充 `.init_array` 调用支持，方便未来任何 Ring 3 组件扩展。

---

### Phase 1：窗口最大化与全屏化支持（Window Manager & 系统交互）
**目标**：为合成器与全系应用补齐 **最大化（Maximize）** 与 **真全屏（Fullscreen）** 能力，优先改善浏览器与视频播放器体验。

1. **ABI 与事件扩展（`include/neko_abi.h`, `sdk/include/pxe/abi.h`, `sdk/include/pxe/gui.h`）**：
   - 补充窗口状态枚举：`PXE_WIN_STATE_NORMAL (0)`、`PXE_WIN_STATE_MAXIMIZED (1)`、`PXE_WIN_STATE_FULLSCREEN (2)`。
   - 补充窗口标志：`PXE_WIN_NO_MAXIMIZE (1u << 4)`、`PXE_WIN_ALLOW_FULLSCREEN (1u << 5)`。
   - 新增键码与修饰键：`PXE_KEY_F10 (0x10B)`、`PXE_KEY_F11 (0x10C)`、`PXE_MOD_SHIFT (1u << 1)`、`PXE_MOD_ALT (1u << 2)`。
   - 新增系统调用 `NEKO_SYSCALL_WIN_SET_STATE (28)` 与 `pxe_win_set_state(win_id, state)` / `pxe_win_get_state(win_id)`，以及事件 `PXE_EV_STATE_CHANGE (11)`（携带新状态与新宽高，并紧随 `PXE_EV_RESIZE` + `PXE_EV_REDRAW`）。
2. **窗口状态机与几何恢复（`wm/wm.c`）**：
   - 在 `wm_dyn_win_t` 中新增：`uint8_t win_state`、`int restore_x, restore_y, restore_w, restore_h`、`uint8_t restore_shaded`、`uint8_t pre_fs_state`（记录进入全屏前是 Normal 还是 Maximized，退出全屏时精准还原）。
   - **最大化（Maximize）**：
     - 取消 Shade 状态，保存当前 Normal 几何，将窗口展开至顶栏下方完整工作区：`x = 0, y = 20, client_w = screen_w - 2, client_h = screen_h - 40`（保留 19px 标题栏与 1px 边框）。
     - 标题栏右侧新增经典 Mac 风格的 **Zoom/Maximize 按钮 (`mx_btn`)**（位于 Shade 按钮左侧 14px 处），支持单击切换与**双击标题栏**切换最大化；再次点击或拖拽标题栏时自动恢复原尺寸与位置。
     - 标题栏在最大化状态下禁用拖动（或拖动超过阈值自动还原并跟随鼠标）。
   - **真全屏（Fullscreen）**：
     - 保存当前状态与几何，隐藏窗口边框与 19px 标题栏，`x = 0, y = 0, client_w = screen_w, client_h = screen_h`。
     - **顶栏（及未来 Dock）适配**：当处于 `z_order` 顶层的活动窗口为 `FULLSCREEN` 时，`wm_draw()` 跳过 `draw_menubar()` 并解除 `y >= 20` 裁剪约束，使全屏应用独占整个屏幕并自动命中 `copy_direct_surface_to_lfb()` Direct Scanout 零拷贝通道。
     - **顶边唤出机制**：全屏时鼠标移至屏幕最顶行（`my == 0` 停留或点击）可临时浮现顶部菜单栏（及退出全屏提示），鼠标离开 `y > 24` 自动收回；`Alt+Tab` 切走窗口时自动恢复菜单栏显示，切回时再次进入全屏覆盖。
   - **分辨率动态扩容保护**：当 `wm_on_resolution_change()` 切换到大于创建时预分配 `alloc_stride × alloc_h` 的分辨率时，安全重新分配并重新映射 Ring 3 共享显存（通过 `PXE_EV_RESIZE` 通知应用重新 `pxe_win_get_surface()`），避免高分屏全屏裁剪。
3. **全局快捷键与重点应用适配**：
   - 快捷键：`F11`（当前支持全屏的活动窗口切换全屏）、`Alt+F10`（切换最大化）、全屏时应用可响应 `Esc` 退出全屏。
   - 修复 `apps/browser/browser.c` 遗漏 `PXE_WIN_RESIZABLE` 的问题，接入 `F11` 全屏与最大化布局重排。
   - 适配 `apps/vplayer/vplayer.c`：`F11` / `F` / 双击画面切换全屏，全屏播放时鼠标静止 3 秒自动隐藏底部 48px 控制栏，移动鼠标浮现。
   - 适配 `apps/viewer/viewer.c`：`F11` 全屏看图。

---

### Phase 2：下一代多网卡与全双工并发网络协议栈（`net/` & Syscall ABI）
**目标**：彻底突破“单网卡、单并发、64 KiB 上限、单次请求”的瓶颈，为 HTTPS 浏览器、大文件下载、有线/无线切换与全局代理提供坚实内核底座。

1. **多网卡管理与热插拔（`net/net_core.c`, `include/net.h`）**：
   - 将单指针 `g_netif` 升级为 `netif_t* g_netifs[NET_MAX_IFACES]`（上限 8），扩展 `netif_t` 增加：`id`、`type`（`NETIF_TYPE_ETHERNET` / `NETIF_TYPE_WIFI`）、`mtu`、`flags`（`UP`/`RUNNING`/`DHCP`/`DEFAULT`）、每接口独立的 `ipv4_cfg_t`（IP/Mask/GW/DNS1/DNS2）与统计计数（TX/RX 包数与字节数）。
   - 新增 `net_unregister_netif(netif_t* nif)`（支持 USB 网卡热拔出时安全关闭关联连接并自动回退到可用网卡）。
   - 支持**有线/无线切换策略**：用户指定首选接口，或自动优先级（有线链路 Up 优先，断线自动切至已连接 Wi-Fi）。
2. **解耦轮询与独立网络工作线程（`net/net_worker.c`）**：
   - 创建 Ring 0 内核线程 `net_worker_thread`（结合 1–2ms 定时唤醒与 TX/RX 事件唤醒），替代原先在 `scheduler_compositor_frame()` 中关中断轮询 `net_poll()` 的做法。
   - NIC 驱动的 `poll()` 仅做快速环收包入队（无锁/短锁），协议栈状态机与慢速控制操作在 `net_worker` 线程安全运行，大幅提升吞吐并消除 UI 帧率耦合。
3. **全双工并发 TCP/UDP 套接字层（`net/socket.c`, `net/tcp.c`, `net/udp.c`）**：
   - **Socket 表**：支持 64 个并发 Socket（`SOCK_STREAM` / `SOCK_DGRAM`），按 `owner_pid` 归属并在进程退出时自动回收。
   - **完整 TCP 状态机**：实现 `CLOSED` / `SYN_SENT` / `ESTABLISHED` / `FIN_WAIT_1` / `FIN_WAIT_2` / `CLOSE_WAIT` / `LAST_ACK` / `TIME_WAIT`；每连接独立动态环形缓冲区（默认 RX 128 KiB、TX 64 KiB，可按需调节）；支持 **TCP 窗口缩放（RFC 7323）**、**乱序分片重组队列（16 段/连接）**、**Jacobson/Karels SRTT/RTO 指数退避**、**基础 Reno 拥塞控制（cwnd/ssthresh）** 与半关闭（`SHUT_WR`）。
   - **通用 UDP Socket**：支持绑定临时端口与收发队列，统一服务 DNS、DHCP 及上层应用。
   - **新增系统调用（84–92，保留 80–83 向后兼容）**：
     - `NEKO_SYSCALL_SOCK_OPEN (84)`、`SOCK_CONNECT (85)`、`SOCK_SEND (86)`、`SOCK_RECV (87)`、`SOCK_CLOSE (88)`、`SOCK_POLL (90)`（支持多 fd 就绪等待 + 超时唤醒）、`NET_CTRL (91)`（网卡枚举/切换、DHCP/静态 IPv4 配置、主备 DNS、全局代理读写、Wi-Fi 扫描/连接/状态查询）。
4. **DHCPv4、静态 IPv4、主备 DNS 与全局代理配置**：
   - `net/dhcp.c`：完整解析 Option 6 多个 DNS（提取主备 DNS）、记录租约时间实现 T1（50%）/T2（87.5%）后台自动续租；在静态 IP 模式下停用 DHCP。
   - `net/dns.c`：支持主/备 DNS 自动故障切换、64 条带 TTL 的 DNS 缓存、支持 UDP `TC=1` 时自动回退 TCP DNS 查询。
   - `net/net_config.c`：内核统一维护 `net_proxy_cfg_t`（`NONE`/`HTTP`/`SOCKS5`、Host、Port、Username、Password、Bypass 规则列表），通过 `NET_CTRL` 暴露给控制面板和 `libpxe` 网络客户端库。

---

### Phase 3：无线网络抽象层（面向 Wi-Fi 6/7）与 Realtek RTL8187L USB 驱动
**目标**：建立清晰的 SoftMAC/FullMAC 无线子系统架构，率先打通 **Realtek RTL8187L USB** 无线网卡并稳定接入现代路由器。

#### 3.1 USB 核心层增强（`drivers/usb/`）
1. **异步 Bulk URB 管道（`include/usb_core.h`, `drivers/usb/hcd/usb_ehci.c`, `usb_xhci.c`）**：
   - 新增轻量 `usb_urb_t` 结构（endpoint、direction、DMA buffer 4–8 KiB、len、status、callback/completion），在 `usb_hci_t` 中扩展 `submit_urb` / `poll_urb` / `cancel_urb`。
   - EHCI/xHCI 支持为 Bulk IN 端点持续预挂 4–8 个 4 KiB 接收 URB（无数据时不阻塞，有帧到达立即投递到驱动 RX 队列并自动重新挂载），Bulk OUT 支持异步排队发送。
2. **动态 USB 驱动注册表与热插拔（`drivers/usb/core/usb_core.c`）**：
   - 新增 `usb_driver_t`（`id_table` 匹配 VID/PID/Class、`probe(usb_device_t*)`、`disconnect(usb_device_t*)`）与 `usb_register_driver()`。
   - `usb_release_device()` 拔出设备时自动触发对应驱动的 `disconnect()` 回调，进而安全注销 `wlan0` 网卡。

#### 3.2 面向 Wi-Fi 6/7 演进的 802.11 抽象层（`net/wifi/`）
设计分层清晰的 `wifi_dev_t` 与 `wifi_ops_t`，使未来接入 PCIe/USB Wi-Fi 6/7（802.11ax/be）驱动无需重写上层：

- **双模式架构（SoftMAC + FullMAC 兼容）**：
  - `WIFI_MODE_SOFTMAC`（如 RTL8187L）：驱动只负责射频调谐、信道切换与 802.11 原始帧收发；由内核 `net/wifi/mlme.c` 统一完成扫描、认证、关联、Beacon 监控、速率控制与软件加解密。
  - `WIFI_MODE_FULLMAC`（面向未来 Intel AX200/BE200、MediaTek MT7921/MT7925 等 Wi-Fi 6/7 芯片）：驱动通过 `wifi_ops_t` 的高层命令钩子（`hw_scan`, `hw_connect`, `hw_set_key`）将 MLME 与加解密卸载到网卡固件，共用同一套 `NET_CTRL` 控制面板接口与状态机。
- **能力描述结构（`wifi_caps_t`）**：
  - 预留完整频段与标准位图：`2.4GHz / 5GHz / 6GHz`、`802.11b/g/n/ac/ax/be`、信道带宽 `20/40/80/160/320 MHz`、安全套件 `OPEN / WPA2-PSK / WPA2-PSK-SHA256 / WPA3-SAE (Dragonfly)`、加密算法 `CCMP-128 / GCMP-128 / GCMP-256` 以及 **802.11w PMF（管理帧保护）** 标志。
- **核心模块划分**：
  - `net/wifi/ieee80211_core.c`：802.11 帧头编解码、802.11 ↔ 802.3 LLC/SNAP（`AA-AA-03-00-00-00`）互转、与 `net_core.c` 对接 `netif_t` 注册。
  - `net/wifi/mlme.c`：主动/被动扫描（全信道驻留 + Probe Request + Beacon/Probe Response IE 解析：SSID、速率集、RSN IE 48、HT/VHT/HE/EHT 能力标识）、Open Auth + Association 状态机、Beacon 丢失检测与自动重连退避状态机。
  - `net/wifi/rsn.c`：**WPA2-PSK (RSN)** 完整实现：PBKDF2-HMAC-SHA1（生成 32 字节 PMK）、EAPOL-Key 4-Way Handshake（M1–M4，支持 HMAC-SHA1-128 与 AES-CMAC/SHA-256 扩展）、PTK/GTK 派生与安装、**纯软件 AES-128-CCMP 加解密与重放计数器（PN）校验**（复用 Mbed TLS Apache-2.0 的 AES/SHA 原语）。同时在 AKM 分派层预留 WPA3-SAE（ECC Dragonfly 握手）与 GCMP-256 接口。

#### 3.3 Realtek RTL8187L USB 驱动实现（`drivers/net/wifi/rtl8187l.c`）
- **参考规范**：严格仅参考 **OpenBSD / FreeBSD `urtw(4)`**（ISC / BSD-2-Clause）与 IEEE 802.11 公开标准独立实现，不参考任何 GPL 驱动源码。
- **硬件支持范围**：
  - VID/PID 表：Realtek `0x0BDA:0x8187`、`0x0BDA:0x8189` 及常见 OEM RTL8187L 适配器（如 Netgear WG111v2 `0x0846:0x6A00`、Alfa AWUS036H 等）。
  - 93C46/93C56 EEPROM 读取（MAC 地址、RF 型号 RTL8225 / RTL8225z2、1–14 信道 CCK/OFDM TX 功率校准表）。
  - USB Control 寄存器读写（`VENDOR_REQ_IN/OUT`）、MAC/基带（BB）/射频（RF RTL8225）初始化序列、天线与灵敏度配置。
  - TX 路径：封装 12 字节 RTL8187L TX 描述符头（速率、重试次数、CTS-to-Self/RTS 标志），通过 Bulk OUT（低/高优先级管道）发送。
  - RX 路径：通过 Phase 3.1 的异步 Bulk IN 队列持续接收，解析尾部 16 字节 RX 状态描述符（RSSI、AGC、CRC 校验状态），剥离 FCS 后上交 `ieee80211_rx()`。
  - 独立内核线程 `rtl8187l_worker` 处理需要睡眠/延时的信道切换、射频校准与扫描控制。
- **现代路由器兼容性说明**：RTL8187L 为 2.4 GHz 802.11b/g 芯片；在启用 **软件 AES-CCMP (WPA2-PSK)** 后，可直接稳定连接现代 Wi-Fi 6/7 路由器（要求路由器开启 2.4 GHz 频段且加密模式为 **WPA2-PSK (AES)** 或 **WPA2/WPA3 混合过渡模式**，而非纯 5 GHz 或纯 WPA3-Only）。

---

### Phase 4：控制面板网络/Wi-Fi 设置与配置持久化（`apps/cpanel/` & `net.ini`）
**目标**：提供直观完整的有线/无线/静态 IP/代理/Wi-Fi 管理体验，实现跨重启自动生效。

1. **配置持久化格式（`<sysdrive>:\system\net.ini`）**：
   - 在内核新增 `kernel/net_config.c`（附带轻量通用 INI 解析/序列化器），读写 `<sysdrive>:\system\net.ini`（采用写入临时文件/校验并 `fat_flush_all()` 保证掉电安全；Live 模式下仅内存生效并提示不可写）。
   - 配置结构示例：
     ```ini
     [general]
     preferred_iface=auto        ; auto | eth0 | wlan0
     wifi_enabled=1

     [ipv4.eth0]
     mode=dhcp                   ; dhcp | static
     ip=192.168.1.100
     netmask=255.255.255.0
     gateway=192.168.1.1
     dns1=223.5.5.5
     dns2=8.8.8.8

     [ipv4.wlan0]
     mode=dhcp

     [proxy]
     type=none                   ; none | http | socks5
     host=192.168.1.2
     port=7890
     username=
     password=
     bypass=localhost,127.0.0.1,192.168.*

     [wifi.known.0]
     ssid=MyHomeWiFi
     security=wpa2-psk
     pmk_hex=<64位十六进制PMK>    ; 优先存储派生 PMK 而非明文密码
     auto_connect=1
     priority=10
     ```
2. **控制面板多标签重构（`apps/cpanel/`）**：
   - 将 `apps/cpanel/cpanel.c` 拆分为模块化多文件，并参考 `apps/taskmgr/taskmgr.c` 实现顶部 3 标签栏（窗口尺寸扩展至 `480×420` 并支持 `PXE_WIN_RESIZABLE`）：
     - **Tab 1：显示与系统（`cpanel_general.c`）**：保留现有全部显示/鼠标/音量/壁纸/语言/时钟配置。
     - **Tab 2：网络与代理（`cpanel_net.c`）**：
       - 接口选择下拉框（自动 / 有线 `eth0` / 无线 `wlan0`），实时显示链路状态、MAC、当前生效 IP/网关/DNS 及收发流量。
       - IPv4 模式单选（DHCP / 静态 IPv4），静态模式下启用 IP、子网掩码、默认网关、主 DNS、备 DNS 输入框及格式校验。
       - 全局代理配置区：类型（关闭 / HTTP / SOCKS5）、服务器地址、端口、可选鉴权（用户名/密码）、绕过列表。
       - 操作按钮：`应用并生效`、`保存配置`、`重新获取 DHCP`、`Ping 测试`。
     - **Tab 3：Wi-Fi 无线网络（`cpanel_wifi.c`）**：
       - Wi-Fi 开关与 `扫描热点` 按钮（扫描中显示动态状态）。
       - 可滚动热点列表：显示 UTF-8 SSID、信号强度格数 + dBm、加密徽标（Open / WPA2 / WPA3）、信道与连接状态。
       - 密码输入模态框：星号掩码显示（支持切换明文预览）、“记住网络并自动重连”勾选框、支持中文/UTF-8 IME 输入。
       - 已保存网络管理：查看、调整优先级、忘记网络（删除对应 `[wifi.known.N]` 项并触发断开）。
3. **系统顶栏网络状态联动（`wm/wm.c`）**：
   - 顶栏右侧网络图标区分显示 **有线已连接 / Wi-Fi 信号格数（4 级）/ 未连接**，悬停提示当前接口名、SSID/IP，单击可一键唤起控制面板并直接定位到网络/Wi-Fi 标签页。

---

### Phase 5：现代化原生浏览器核心（Neko Browse v2）
**目标**：基于 Phase 1–4 的全屏窗口、全双工 Socket、代理配置与文件系统能力，将 `apps/browser/` 升级为可直接访问主流现代 HTTPS 网站的原生浏览器。

#### 5.1 运行时底座与并发传输层（`apps/browser/compat/`, `apps/browser/net/`）
1. **高性能 Ring 3 适配层（`apps/browser/compat/`）**：
   - 复用并完善 `apps/vplayer/compat/` 模式，提供纯 C11 freestanding libc/math shim（供 Mbed TLS / Lexbor / QuickJS-NG 使用）。
   - 引入轻量 Slab/Arena 内存分配器（`alloc.c`），接管高频小块 DOM/CSS/JS 对象分配，避免 `runtime_r3.c` 链表 `malloc` 退化。
   - 调高 `browser.pxi` 初始堆至 `4M`、主线程栈至 `256K`（网络与解码工作线程独立栈 `128K`）。
2. **TLS 1.2/1.3 与 CA 信任库（`apps/browser/net/tls.c`）**：
   - 集成 **Mbed TLS 3.6 LTS（Apache-2.0）**，通过 `NEKO_SYSCALL_GETRANDOM` 喂熵、通过 `pxe_get_rtc()` 提供校验证书有效期所需的 UTC 时间。
   - 启动时从 `<sysdrive>:\system\CAROOTS.PEM` 加载由 CCADB 公开数据构建的根证书链，支持 SNI、ALPN（`http/1.1`）与完整证书域名校验（证书异常时弹出安全警告页供用户确认）。
3. **多线程 HTTP/1.1 + 代理 + 压缩客户端（`apps/browser/net/http.c`）**：
   - 4–6 线程并发连接池，支持 `Keep-Alive` 连接复用、Chunked 分块解码、`Content-Encoding: gzip, deflate, br`（**miniz + Brotli dec**）、`GET`/`POST`（表单提交）、重定向（301/302/303/307/308）、CookieJar（内存 + 可选持久化）。
   - 自动读取内核全局代理配置（`NET_CTRL`）：对 HTTP 走 HTTP 代理转发，对 HTTPS 走 **HTTP `CONNECT` 隧道** 或 **SOCKS5（RFC 1928，支持无认证与用户名密码认证）**，并遵守 Bypass 绕过规则。

#### 5.2 现代化 HTML5/CSS3 渲染与图文引擎（`apps/browser/engine/`）
1. **HTML5 DOM 与 CSS3 样式计算（`dom.c`, `style.c`）**：
   - 集成 **Lexbor（Apache-2.0）**：完整 WHATWG HTML5 容错解析构建 DOM 树、解析 `<link rel="stylesheet">` / `<style>` / `style=""` 属性、CSS3 选择器匹配与层叠优先级（Cascade & Specificity）、继承与计算值（Computed Style）。
   - 完整解码 UTF-8 及常见字符集（GBK/GB18030/ISO-8859-1 通过 Lexbor Encoding 转换至 UTF-8）。
2. **现代排版引擎（`layout.c`）**：
   - **盒模型（Box Model）**：`margin`、`border`、`padding`、`width/height`、`min/max-width`、`box-sizing: border-box`、`display: block / inline / inline-block / none`。
   - **现代布局**：支持 **Flexbox**（`flex-direction`, `justify-content`, `align-items`, `flex-grow/shrink/wrap`, `gap` — 现代网站 80% 以上的导航栏与卡片依赖 Flexbox）、**HTML 表格布局**（`<table>/<tr>/<td>/<th>`）、**基础定位**（`relative / absolute / fixed`）与浮动（`float`）。
   - **行内排版与换行**：支持中英文混合断行（CJK 按字断行 + 英文按词断行）、多字号混排基线对齐。
3. **字体与多媒体图像渲染（`paint.c`, `font.c`, `img.c`）**：
   - 字体：集成 **stb_truetype（MIT）** + 打包精简的 **SIL OFL 1.1** TrueType 字体（西文 + 常用汉字，生僻字自动回退 `FONT_CJK.FNT`），实现 LRU 字形位图缓存，支持 `10px–48px` 多字号、粗体、颜色、下划线与删除线。
   - 图像：复用仓库已有 PNG/JPEG/BMP 解码器 + **stb_image（MIT）** / **nanosvg（zlib）**（按需扩展 **libwebp BSD-3-Clause**），支持 `<img>`、`background-image`、异步渐进加载与缩放绘制，支持 `border-radius` 圆角、背景色与边框绘制。
   - 双/三缓冲渲染：在 `PXE_CANVAS_RGB32` 上采用 Display List + 视口裁剪绘制（仅重绘可见区域），滚动流畅不卡顿。

#### 5.3 完整浏览器交互与本地文件下载（`apps/browser/ui/`）
1. **交互与表单**：
   - 支持 HTML 表单元素渲染与交互：`<input type="text/password/search/checkbox/radio/submit">`、`<textarea>`、`<select>`、`<button>`，接入 `PXE_KEY_UTF8` 与 `pxe_ime_set_cursor_pos()` 实现网页内中文输入法无缝打字。
   - 支持鼠标悬停状态栏预览链接 URL、文本选中与 `Ctrl+C` 复制、页面内查找（`Ctrl+F`）、右键菜单（新标签打开、复制链接、图片另存为）。
2. **多标签、书签与历史**：
   - 顶部标签栏（新建/关闭/切换标签、`Ctrl+T`/`Ctrl+W`/`Ctrl+Tab`），工具栏集成后退/前进/刷新/主页/收藏/下载管理/全屏（`F11`）按钮。
   - 书签与历史记录持久化至 `<sysdrive>:\system\browser\bookmarks.ini` 与 `history.ini`。
3. **流式文件下载到本地磁盘（`download.c`）**：
   - 自动拦截 `Content-Disposition: attachment`、非可渲染 MIME 类型（如 `.zip/.pdf/.mp4/.pxe/.bin`）或用户“链接/图片另存为”。
   - 独立下载线程直接将 HTTP 响应流式写入 `<sysdrive>:\Downloads\<filename>`（自动创建目录、重名自动加 `(1)` 后缀、边收边写避免占用大内存），支持下载进度条、速度显示、取消下载、完成后一键在文件管理器中定位或打开。

---

### Phase 6：现代站点交互增强（QuickJS-NG）与 Wi-Fi 6/7 演进预留
**目标**：覆盖依赖轻量 JavaScript 的现代网站交互，并为未来 PCIe/USB Wi-Fi 6/7 驱动打好内核基础设施。

1. **轻量 JavaScript 运行时（`apps/browser/js/`）**：
   - 集成 **QuickJS-NG（MIT）**，每个标签页独立 `JSRuntime`/`JSContext`，设置执行时间片上限（如单次事件 200ms 防卡死）与内存配额（如 64 MiB）。
   - 提供核心 Web API 绑定：`window`、`document`（`getElementById`/`querySelector`/`querySelectorAll`/`createElement`/`innerHTML`/`textContent`/`style`/`classList`）、事件冒泡（`addEventListener`/`onclick`/`onsubmit`）、`setTimeout`/`setInterval`、`fetch`/`XMLHttpRequest`、`location`、`localStorage`（持久化至 `<sysdrive>:\system\browser\storage\`）。
2. **面向 Wi-Fi 6/7 的内核扩展基建（按需推进）**：
   - **PCIe MSI / MSI-X**（`drivers/bus/pci.c`, `arch/x86_64/apic.c`, `idt.c`）：动态分配 LAPIC 中断向量与 MSI-X 表配置，满足现代 PCIe Wi-Fi 6/7 网卡中断需求。
   - **内核固件加载器（`kernel/firmware.c`）**：提供 `request_firmware(name, &buf, &len)` 从 `<sysdrive>:\system\firmware\` 按需加载二进制微码。
   - **WPA3-SAE 与 802.11ax/be 协议完善**：在 `net/wifi/rsn.c` 中基于 Mbed TLS ECC 补齐 SAE Dragonfly 握手与 802.11w PMF；在 `ieee80211_core.c` 中解析 HE/EHT IE 与 A-MSDU 解聚合。

---

## 四、涉及的文件清单

### 4.1 修改的现有文件
| 文件路径 | 所属阶段 | 主要改动内容 |
| :--- | :--- | :--- |
| `kernel/core/main.c` | Phase 0, 2 | 拆分 `net_init()` 为 `net_core_init()` + `net_boot_start()`（移至 VFS/Settings/PDV 之后）；初始化 `random_init()`。 |
| `arch/x86_64/syscall.c` | Phase 0, 1, 2 | 分发新增系统调用：`WIN_SET_STATE (28)`、`SOCK_* (84–90)`、`NET_CTRL (91)`、`GETRANDOM (89)`。 |
| `include/neko_abi.h` | Phase 0, 1, 2 | 定义新增系统调用号、Socket/Poll 结构、`neko_net_ctrl_t` 与错误码。 |
| `sdk/include/pxe/abi.h` | Phase 1 | 新增 `PXE_WIN_STATE_*`、`PXE_EV_STATE_CHANGE`、`PXE_KEY_F10/F11`、`PXE_MOD_SHIFT/ALT`。 |
| `sdk/include/pxe/gui.h`, `sys.h` | Phase 1, 2 | 声明 `pxe_win_set_state()`、Socket 客户端 API 与 `pxe_net_ctrl()` / `pxe_getrandom()`。 |
| `sdk/libpxe/runtime_r3.c`, `runtime_r0.c` | Phase 1, 2 | 实现新增系统调用封装。 |
| `wm/wm.c` | Phase 1, 4 | 窗口 Maximize/Fullscreen 状态机、标题栏 Zoom 按钮与双击、全屏隐藏顶栏与顶边唤出、分辨率扩容重映射、顶栏 Wi-Fi/有线状态图标与点击跳转。 |
| `drivers/input/keyboard.c` | Phase 1 | 上报 `F10`/`F11` 与 `Shift`/`Alt` 修饰键状态。 |
| `drivers/bus/pci.c` | Phase 0, 6 | 修复 ECAM `offset` 截断 Bug（`uint8_t` → `uint16_t`）；Phase 6 增加 MSI/MSI-X 支持。 |
| `drivers/usb/core/usb_core.c`, `include/usb_core.h` | Phase 3 | 新增 `usb_urb_t` 异步传输接口与动态 VID:PID 驱动注册表/热拔出回调。 |
| `drivers/usb/hcd/usb_ehci.c`, `usb_xhci.c`, `usb_ohci.c` | Phase 0, 3 | 修复 EHCI/OHCI Bulk Data Toggle Bug；实现 EHCI/xHCI 异步 Bulk URB 队列。 |
| `net/net_core.c`, `ipv4.c`, `udp.c`, `tcp.c`, `dhcp.c`, `dns.c` | Phase 2 | 多网卡表与热拔出、全双工多 Socket TCP/UDP、主备 DNS + 缓存、DHCP 续租、独立 Worker 线程。 |
| `include/net.h`, `include/net_internal.h` | Phase 2, 3 | 扩展 `netif_t`、Socket 结构、代理与配置结构。 |
| `kernel/process/scheduler.c` | Phase 2 | 移除合成器帧内关中断 `net_poll()` 瓶颈；进程退出时清理关联 Socket。 |
| `apps/cpanel/cpanel.c`, `Makefile` | Phase 4 | 重构为 3 标签页控制面板，集成网络、代理与 Wi-Fi 管理界面。 |
| `apps/browser/*` | Phase 1, 5, 6 | 修复 `PXE_WIN_RESIZABLE`；升级为多标签、HTTPS、HTML5/CSS3、图文、下载管理与轻量 JS 浏览器。 |
| `apps/vplayer/vplayer.c`, `apps/viewer/viewer.c` | Phase 1 | 适配 `F11` 全屏与自动隐藏控制栏。 |
| `Makefile`, `scripts/make_iso.sh` | Phase 0–6 | 纳入新增内核源码、打包 `system/CAROOTS.PEM` 与浏览器字体资源。 |
| `docs/THIRD_PARTY_LICENSES.md` | Phase 2–6 | 同步登记 Mbed TLS、CCADB、Lexbor、QuickJS-NG、stb、miniz、Brotli 及 OpenBSD/FreeBSD `urtw(4)` 参考声明。 |

### 4.2 新增文件清单
- **内核基础与网络**：
  - `kernel/core/random.c`, `include/random.h`（熵池与 DRBG）
  - `net/socket.c`, `net/net_worker.c`, `net/net_config.c`, `include/net_config.h`
  - `net/wifi/ieee80211_core.c`, `net/wifi/mlme.c`, `net/wifi/rsn.c`, `include/wifi.h`
  - `drivers/net/wifi/rtl8187l.c`, `drivers/net/wifi/rtl8187l_regs.h`
- **控制面板子模块**：
  - `apps/cpanel/cpanel_internal.h`, `cpanel_net.c`, `cpanel_wifi.c`
- **Neko Browse v2**：
  - `apps/browser/compat/`（freestanding libc/math/alloc shim）
  - `apps/browser/net/`（`tls.c`, `http.c`, `proxy.c`, `cookie.c`, `download.c`）
  - `apps/browser/engine/`（`dom.c`, `style.c`, `layout.c`, `paint.c`, `font.c`, `img.c`）
  - `apps/browser/ui/`（`tabs.c`, `forms.c`, `bookmarks.c`, `dl_ui.c`）
  - `apps/browser/js/`（`js_runtime.c`, `js_dom.c`）
  - `apps/browser/third_party/`（`mbedtls/`, `lexbor/`, `quickjs/`, `stb/`, `miniz/`, `brotli/`）
- **构建脚本与系统数据**：
  - `scripts/gen_caroot.py` → `system/CAROOTS.PEM`

---

## 五、分阶段验证与测试方案

| 阶段 | 验证环境 | 核心验收用例与通过标准 |
| :--- | :--- | :--- |
| **Phase 0** | QEMU (`x86_64`) | 启动日志确认 `random_init()` 就绪、`net_boot_start()` 在 `vfs_init()` 之后运行；`NEKO_SYSCALL_GETRANDOM` 连续输出通过基础熵/非重复校验；现有 `net_smoke=1` 与 USB 存储读写回归通过。 |
| **Phase 1** | QEMU (`800×600`, `1024×768`, `1920×1080`) | 1. 点击标题栏 Maximize 按钮 / 双击标题栏 / `Alt+F10`：窗口准确填满 `y=20..screen_h`，再次操作精准还原至原 `(x,y,w,h)`。<br>2. `F11` 全屏：标题栏与顶部 20px 菜单栏隐藏，客户端占满 `screen_w × screen_h`；鼠标触顶可唤出菜单栏，`Alt+Tab` 切走恢复菜单栏，`F11` 退出精准恢复至进入前状态（Normal 或 Maximized）。<br>3. `vplayer` 全屏播放命中 Direct Scanout 且控制栏自动显隐；运行中动态切换分辨率不崩溃、不裁切。 |
| **Phase 2** | QEMU (`-netdev user` + 双网卡 `e1000`+`rtl8139`) | 1. 多 Socket 并发压测：同时打开 8 个 TCP 连接并发拉取 10 MiB 数据流，SHA-256 校验 100% 一致，无死锁/内存泄漏，UI 拖动保持流畅。<br>2. 静态 IPv4 + 备 DNS 测试：停用主 DNS 后自动切换备 DNS 解析成功。<br>3. 进程强杀测试：传输中 `kill` 进程，内核自动回收所有关联 Socket。 |
| **Phase 3** | QEMU USB 模拟回归 + **真机/USB 透传 RTL8187L 实测** | 1. USB 枚举识别 RTL8187L 并注册 `wlan0`，热拔出后自动注销 `wlan0` 不 panic，重新插入可重新注册。<br>2. 扫描周边 2.4 GHz 路由器列表，正确显示 SSID、信号强度与 WPA2 加密类型。<br>3. 连接现代路由器（2.4 GHz WPA2-PSK AES 及 WPA2/WPA3 混合模式）：完成 4-Way Handshake、获取 DHCP IP、连续 `ping` 1000 包丢包率 < 1%、连续下载 20 MiB 文件不断流。 |
| **Phase 4** | QEMU + 本地安装磁盘镜像（`mode=local`） | 1. 控制面板切换有线/无线、修改静态 IP/主备 DNS、配置 HTTP 与 SOCKS5 代理，保存后重启系统，验证 `<sysdrive>:\system\net.ini` 自动加载并立即生效。<br>2. 控制面板扫描并输入中文/英文 SSID 密码连接 Wi-Fi，重启后自动重连；点击“忘记网络”后不再自动连接。<br>3. Live 模式下修改即时生效且 UI 明确提示“只读介质未持久化”。 |
| **Phase 5 & 6** | QEMU 联网 + 真机 Wi-Fi | 1. **现代 HTTPS 站点矩阵**：直接访问 `https://example.com`、`https://github.com`（首页/仓库页）、`https://zh.wikipedia.org`、`https://news.ycombinator.com`、`https://httpbin.org`（GET/POST/gzip/br/Cookie/重定向），页面排版、中英文字体、PNG/JPEG/SVG/WebP 图片、链接点击与表单输入正常。<br>2. **代理验证**：配置宿主 HTTP 代理与 SOCKS5 代理，浏览器全部 HTTPS 流量经代理成功访问。<br>3. **下载验证**：下载 10+ MiB 二进制文件至 `C:\Downloads\`，进度条平滑更新，下载完成后校验 MD5/SHA-256 与源文件完全一致，且支持取消下载不残留损坏状态。<br>4. **协议合规审查**：自动化扫描 `third_party/` 与 `docs/THIRD_PARTY_LICENSES.md`，确认 **0 个 GPL/LGPL 文件**。 |

---

## 六、关键技术风险与缓解策略

1. **RTL8187L 硬件与现代路由器协议代差**：
   - *风险*：RTL8187L 仅支持 2.4 GHz 802.11b/g，且原生硬件加密不支持现代 WPA2-CCMP/WPA3。
   - *缓解*：在内核 `net/wifi/rsn.c` 实现完整**纯软件 AES-128-CCMP**，对 802.11b/g（最高 54 Mbps，实际吞吐 ~20 Mbps）而言 x86-64 CPU 软件加密开销极低（< 2%），可稳定接入现代路由器的 2.4 GHz WPA2/WPA3-Transition 频段；同时在 UI 层若检测到目标热点为纯 WPA3-Only 则给出明确提示。
2. **USB 异步 Bulk URB 稳定性（跨 EHCI/xHCI 控制器差异）**：
   - *风险*：真实主板上的 EHCI 与 xHCI 对 Bulk IN 短包（Short Packet）和 STALL 恢复行为存在差异。
   - *缓解*：先在 QEMU `usb-ehci` / `qemu-xhci` 下用回环/存储压力测试验证异步 URB 队列、短包完成与 `clear_halt` 恢复路径，再上真机调试 RTL8187L。
3. **现代网页内存与复杂度膨胀**：
   - *风险*：大型 SPA 网站可能包含数万 DOM 节点与数 MB JS 脚本，容易耗尽内存或阻塞主线程。
   - *缓解*：为每个标签页设置资源上限（图片解码缓存 LRU 上限、JS 堆上限与单次执行超时熔断）、独立网络/解码线程避免阻塞 UI、使用 Arena/Slab 分配器降低碎片。
4. **许可证传染风险**：
   - *风险*：部分开源库为双许可（如 Mbed TLS 的 Apache-2.0/GPL-2.0）或包含可选 GPL 测试脚本/子模块。
   - *缓解*：引入第三方库时仅保留核心源码目录，剔除多余测试与构建脚本，在 `docs/THIRD_PARTY_LICENSES.md` 中明确记录上游 Commit、所选许可证（如 Apache-2.0）与裁剪清单，并在 CI/构建前增加许可证关键字检查。
