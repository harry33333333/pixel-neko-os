# 网络（v26A454b）

Pixel Neko OS 提供 IPv4 网络栈：以太网、ARP、ICMP Echo、DHCPv4（含 T1/T2 续租）、UDP DNS（多服务器，A/CNAME）以及
完整的 BSD 风格套接字 API（主动 TCP 客户端，另含 UDP 套接字）。网络状态可在桌面状态栏、系统信息、
控制面板“网络 / Wi-Fi”页或 `\PROC\net` 查看。

## 驱动（v26A452a 起全部为外置 PDV）

网络驱动已全部移出内核，以固定 PDV 写法随 `PDEVICE\` 加载（`PDV_CLASS_NETWORK`）：

- `e1000.pdv`：Intel 82540EM（`8086:100E`）/ 82545EM（`8086:100F`）等 e1000 千兆有线；
- `rtl8139.pdv`：Realtek RTL8139（`10EC:8139`）百兆有线；
- `rtl8168.pdv`：Realtek RTL8168 / 8111 PCIe 千兆有线（16 字节 TX/RX 描述符，轮询收发）；
  支持 RTL8168B/C/D/E–VL/F/G/H/M/EP 与 RTL8411/8117（XID 掩码表，v26A452e 补齐 XID `0x541` 的
  **RTL8168H / 8111H**；v26A452f 补上 XID **`0x6c0`** 的 **RTL8168M / 8111M**——PCI `10EC:8168`、
  SUBSYS `0123:10EC`、REV `2B` 的板卡可能报告 0x541 或 0x6c0 两种 XID，Realtek 称 8168M 的处理与
  8168H 完全相同，与 Linux r8169 的 `39f59c72` 一致）。RTL8168E-VL
  及更新芯片从 **ERI 寄存器 0xE0 / 0xE4** 读取 MAC 地址（`MAC0..5` 在这些芯片上无效），并使用
  `TXCFG_AUTO_FIFO` / `RX_EARLY_OFF` 配置；RTL8168G/H/EP 的 PHY 自协商走 **GPHY_OCP (0xB8)**
  （OCP 地址 `0xA400 + reg×2`）；旧芯片继续走 `MAC0..5` 与 PHYAR；
- `ar9280.pdv`：Qualcomm Atheros AR9280（`168C:002A`）PCIe **双频（2.4 GHz + 5 GHz）802.11n SoftMAC**。
  v26A453a 起完成 PCIe/RTC/PLL 建立、MAC/BB/RF 初始化值、RX/TX 增益表、合成器与 AGC 校准，并建立
  64 项 DMA RX 环；v26A453b 进一步修复 `ar9280_rx_process()` 误把未加密信标触发的
  `AR_RXS8_KEY_MISS` 当作坏帧丢弃的缺陷，补齐 AR5416/AR9280 EEPROM（真实 MAC、板载天线开关
  `AR_PHY_SWITCH_COM/CHAIN`、链掩码与前端参数）读取、`AR_PHY_CCA` 噪声底加载与
  `AR_PHY_AGC_CONTROL_NF` 校准、正确的 PHY 激活顺序与 RXEOL 恢复，并在 `net/wifi/mlme.c` 中改为
  信道切换完成后再开始 180 ms 被动驻留计时。`poll()` 把收到的信标/探测响应交给内核 802.11 核心，
  因此被动扫描可以在真实硬件上列出周围网络；v26A453c 修复控制面板 Wi-Fi 页把异步 `WIFI_SCAN`
  的初始 `count=0` 误判为“未发现热点”的问题，改为轮询 `WIFI_SCAN_GET` 实时展示已发现网络并在
  进入 Wi-Fi 页时自动加载内核缓存列表，内核 `wifi_scan_*`/`wifi_get_status` 亦补齐 `g_net_lock`
  锁保护。v26A453d 修复该锁保护引入的启动自死锁：`net_get_info()` 的快照路径本身已持有
  `g_net_lock`，当 AR9280 注册 `wlan#` 后，桌面合成器首帧读取状态栏网络图标会再次进入
  `wifi_get_status()` 获取同一把 ticket 自旋锁，导致系统在显示桌面前冻结；现新增
  `wifi_get_status_locked()` 供持锁快照调用，公开 `wifi_get_status()` 保持自行加锁。
  同时校正 AR9280 的 EEPROM 状态寄存器协议错误位，并在 RTC 上电复位后先编程 PLL 再读取
  EEPROM/初始化 PHY。v26A453e 补齐 **发送路径**：16 槽 128B TX 描述符环（BE 队列 0，轮询完成
  状态）、2.4 GHz CCK / 5 GHz OFDM 硬件速率映射与 4 级回退、MAC SIFS/slot/ACK-CTS 超时/
  `AR_USEC` 时钟配置（2.4 GHz 20 us slot、5 GHz 9 us）；支持软件 CCMP 发送与接收、GTK 组播
  解密（DHCP Offer/Ack 广播帧可解）；5 GHz 关联请求只携带 802.11a OFDM 速率并省略
  short slot/preamble 以匹配驱动定时。MLME 改为只有在关联完成后才启动 RSN 4-way 计时，
  避免扫描/认证阶段出现虚假的 `RSN handshake timeout`；日志覆盖认证/关联请求与响应、
  M1–M4、TX 完成/失败与 ICMP 验证。至此 AR9280 支持 2.4 GHz/5 GHz WPA2-PSK 关联、四次握手、
  DHCP 与 ping 验证；HT/40 MHz/聚合、WPA3-SAE/PMF 与硬件加密仍待实现。
  v26A453f 修复实机 ASUS-6600 点选后仍失败的问题：WPA1 vendor IE 排在 RSN IE 之前的合法
  信标会把 BSS 误标为不支持，现在在全部 IE 解析完成后按最终 RSN 能力重算兼容性；扫描开始时
  不再清空 BSS 缓存（保留旧结果并原位更新），连接请求优先选用缓存中兼容且 RSSI 最高的 BSS，
  5 GHz 每信道驻留由 180 ms 提高到 260 ms；扫描日志给出 `seen (5GHz)` 与缓存数，目标不兼容
  时打印 security / unsupported / rsn / wpa1 / privacy / PMF / CCMP / group / AKM 等字段并
  限制重复扫描。控制面板进入 Wi-Fi 页会自动扫描，无需先点“扫描热点”。当前仍不支持
  WPA3-SAE、强制 PMF（802.11w）、WPA1/TKIP 组密码或仅 WEP 的网络；若日志显示目标因这些
  字段被拒绝，需要调整路由器安全模式或等待后续实现；对要求 PMF 的 WPA2-PSK AP，
  本版会通告 MFP-capable 以尝试完成初始连接（BIP/SA Query 尚未实现，日志会提示）。
  v26A453g 修复 ASUS-6600 实机日志停在 `RSN: key data unwrap failed` 的根因：
  `rsn_prf()` 的消息缓冲区按 96 字节分配，但 PTK 推导的 `Pairwise key expansion` HMAC 输入
  需要 100 字节（22 字节 label + NUL + 76 字节 MAC/Nonce 数据 + 1 字节计数器）。越界写使第 2/3 个
  PRF 块的输入为残留栈数据，PTK 第 20 字节起（KEK/TK）错误；由于 KCK（PTK[0..15]）仍正确，
  M3 的 MIC 校验通过，但用错误 KEK 做 RFC 3394 Key Unwrap 必然失败。现扩大为 128 字节，并新增
  `scripts/test_rsn.c` 宿主回归测试（CI 执行），覆盖标准 PTK / PBKDF2 / RFC 3394 向量、
  n > 42 的大 key data 解包，以及合成 M3 → M4 → GTK 安装 → 已连接的完整路径；RSN IE 解析
  也补了 `elen + 2 <= sizeof(rsn_ie)` 边界检查。日志中的 `angela` 是输错密码（M1 重传、M3
  永不出现）属于预期，不应视为缺陷。以上为宿主测试结论，实机联网结果仍以设备日志为准。
  v26A453I 修复关联/四次握手完成后 **DHCP 获取失败与手动静态 IPv4 也不可用** 的问题：
  AR9280 初始化表把 24–54 Mbps 的每速率功率留在 5–6.5 dBm，管理帧与 11 Mbps EAPOL 走
  CCK 可以到达 AP，但 DHCP/ARP 等加密数据帧按 54 Mbps 发送时收不到 ACK（日志表现为
  `TX fail ... data len=476 rate=0x0c ... excessive`）。现在读取 EEPROM 的
  `calTargetPowerCck/2G/5G` 校准目标并按信道频率插值（含 AR9280 v14 的 -5 dB 表偏移与
  `AR_PHY_POWER_TX_SUB` 链数降功率），写入 `AR_PHY_POWER_TX_RATE1..4`；同时 TX 重试序列
  的第四级固定回退到 1 Mbps CCK（2.4 GHz）或 6 Mbps OFDM（5 GHz）。软件 CCMP 方面，
  成对密钥（TK）与组密钥（GTK）改用独立 RX PN 重放计数（此前二者共用 keyid 0 的计数，
  广播帧会把单播的重放窗口推高并静默丢弃后续单播帧），接收数据帧时还会按 AP BSSID 过滤，
  不再尝试解密同信道其他 BSS 的组播帧而刷出 `CCMP decrypt failed (group ...)` 日志。
  802.11 数据帧初始速率改为 AP 支持的基础速率中的最高可用值（上限 24 Mbps），避免无速率
  控制时直接使用最脆弱的 54 Mbps；发送失败后仍由驱动重试回退。
  v26A453J 未修改网络代码；该版本修复 6600LE 的 NV43 3D `DMA_FENCE` null 对象/RAMHT
  注册问题（详见 [DESKTOP.md](DESKTOP.md)）。
  v26A453k 未修改网络代码；该版本修复 6600LE 的 NV43 3D `TRANSFORM_TIMEOUT`（`0x1EF8`）
  高 16 位顶点寄存器计数为 0 触发 `PGRAPH DATA_ERROR` 的问题（详见 [DESKTOP.md](DESKTOP.md)）。
  v26A454a1 未修改网络代码；该版本继续修复 6600LE 的 NV43 3D，恢复 `TEX_FORMAT` 必备的
  bit15（`0x8000`）以消除 `PGRAPH DATA_ERROR / INVALID_VALUE`（详见 [DESKTOP.md](DESKTOP.md)）。
  v26A454a2 未修改网络代码；该版本继续修复 6600LE 的 NV43 3D，补齐 `TEX_FILTER` 必备的
  bit13（`0x2000`，线性过滤 `0x02022000`）以消除 `PGRAPH DATA_ERROR / INVALID_VALUE`
  （详见 [DESKTOP.md](DESKTOP.md)）。
  v26A454a3 未修改网络代码；该版本修复 6600LE 的 NV43 3D 进桌面前卡死与 3D 管线状态，
  补齐 NV43 PGRAPH 3D 上下文默认寄存器、复位前 PFIFO/PGRAPH 静默、FP30 `COND_TR` 及
  `RENDER_ENABLE`/`ENGINE`/`DEPTH_CONTROL`/属性路由初始化（详见 [DESKTOP.md](DESKTOP.md)）。
  v26A454a4 未修改网络代码；该版本修复 6600LE 的 NV43 3D 自检 Stage 1 全零回读根因
  （取消小端 x86-64 上的 FP30 半字交换、`ENGINE=0x103` 窗口空间直通模式、256B FP 程序对齐与
  NV40 静态寄存器/顶点缓存失效，详见 [DESKTOP.md](DESKTOP.md)）。
  v26A454a5 未修改网络代码；该版本修复 6600LE 的 NV43 3D 硬件 PGRAPH `ctxprog` 同步加载
  （初始化非 MMIO 3D 管线 RAM `0x800001` 与 3 组顶点着色器 SRAM `0x800041`）、`NV43_3D_INST`
  类字（`0x00004097`）、FP 绑定缓存刷新、FP30 末尾 `END` 指令与 BAR1 写回排空（详见
  [DESKTOP.md](DESKTOP.md)）。
  v26A454a6 未修改网络代码；该版本修复 6600LE 启用 3D 加速后画面拖影与撕裂问题
  （禁止 Tier 2 激活时 CPU `backbuffer` 覆写 LFB/VRAM `0x0`、`NV_CRTC_CONFIG_REG` VSYNC
  锁存、先写 `NV_CRTC_START_REG` 再等 `PCRTC_INTR_0` VBlank 锁存后交换前后缓冲、抑制硬件
  光标下的双重软件光标残影、切回 Basic 恢复基址 `0x0` 及 BAR1 回读排空，详见
  [DESKTOP.md](DESKTOP.md)）。
  v26A454a7 未修改网络代码；该版本修复 v26A454a6 中 `ui_update_hardware_cursor()` 误加
  `wm_gpu_compositor_is_active()` 早退导致 6600LE 开启 3D 加速后鼠标无法移动的回归（详见
  [DESKTOP.md](DESKTOP.md)）。
  v26A454b 未修改网络代码；该版本优化 NV43 3D 加速帧率与合成开销，并修复 `vplayer.pxe`
  多核 H.264 解码 `#PF` 崩溃与线程同步竞态（详见 [DESKTOP.md](DESKTOP.md)）。

系统信息应用的“驱动”页只列出真实加载的 `.pdv` 模块，不再有 `(built-in)` 伪条目。Wi-Fi 的扫描 / 关联 /
WPA2 4 次握手 / RSN-CCMP 由内核 `net/wifi` 802.11 核心完成，PDV 通过 `kapi->wifi_register_device()` /
`kapi->wifi_receive()` 接入并得到 `wlan#` netif。此版本不承诺支持 VMXNET3、E1000e 或 AMD PCnet。
云端测试使用 QEMU，不等同于实机验证。

## 连接状态与 Wi-Fi 验证（v26A453e）

`NEKO_NET_CTRL_WIFI_STATUS` 的 `result` 在 v26A453e 起是状态位掩码（SDK 侧为
`PXE_WIFI_STATE_*`）：

| 位 | 含义 |
| :--- | :--- |
| `L2_CONNECTED` (`0x1`) | 开放网络关联或 WPA2 四次握手完成 |
| `IPV4_READY` (`0x2`) | DHCP 或静态 IPv4 已在 `wlan#` 上就绪 |
| `ONLINE` (`0x4`) | 网关/备用 DNS 的 ICMP Echo 已收到回复 |
| `CONNECTING` (`0x8`) | 扫描 / 认证 / 关联 / RSN 握手进行中 |

同一响应的 `mode` 字段承载最近一次有符号错误码，`ip`/`netmask`/`gateway`/`dns1`/`dns2`
返回当前 `wlan#` 配置。内核网络工作线程在链路建立并取得 IP 后周期发送 ICMP 探针（在线后每
15 秒复核；扫描期间暂停），只有 `ONLINE` 置位后控制面板 Wi-Fi 页才显示“已连接”。这样可避免
“WIFI_CONNECT 返回 0 但实际认证/关联/RSN 失败”时界面提前显示成功。

## 配置与使用

- **QEMU**：启动 ISO 时指定 `-nic user,model=e1000`、`-nic user,model=rtl8139` 等。
- **VMware**：虚拟网卡设为 `e1000` 并连接 NAT。
- **控制面板 → 网络页**：选择首选网卡、DHCP / 静态 IPv4 模式（地址、掩码、网关、DNS）、代理设置、
  `DHCP 续租`、`PING` 诊断，并保存配置（`net_config`）。
- **控制面板 → Wi-Fi 页**：无线启用/关闭、扫描 AP、连接（SSID/密码）、断开、忘记网络、已知网络优先级。
- 桌面启动后自动尝试 DHCP；失败时保持未配置，不擅自使用 QEMU 的静态 IP。`IPCONFIG /RENEW` 可重新尝试。

```text
IPCONFIG
IPCONFIG /RENEW
ARP
PING 10.0.2.2
TCPTEST example.org 80
```

`IFCONFIG`、`NETSTAT`、`ARP` 均读取同一份网络快照。`TCPTEST` 只检查单个主机端口是否能握手。
QEMU 默认用户网络不一定转发外部 ICMP；不能仅凭 `PING` 超时断定 DNS 或 TCP 不通。

## Ring 3 SDK

`<pxe/sys.h>` 提供：

- 套接字：`pxe_sock_open(type)`、`pxe_sock_connect` / `pxe_sock_connect_host`、`pxe_sock_send`、
  `pxe_sock_recv`、`pxe_sock_shutdown`、`pxe_sock_close`、`pxe_sock_poll`、`pxe_sock_poll_multi`、
  `pxe_sock_poll_multi_until`、`pxe_sock_setopt` / `pxe_sock_getopt`、`pxe_sock_get_error`，以及
  `pxe_sock_waker_*`（阻塞/事件驱动的 waker 句柄）。
- 异步 DNS / TCP 诊断入口：`pxe_net_resolve_begin`、`pxe_net_exchange_begin`、`pxe_net_poll`、
  `pxe_net_read`、`pxe_net_close`、`pxe_net_resolve_all`。
- 网络控制：`pxe_net_ctrl()`（`PXE_NET_CTRL_*`：`GET_IFACE` / `SET_PREFERRED` / `SET_IPV4` /
  `DHCP_RENEW` / `GET|SET_PROXY` / `SAVE_CONFIG` / `RELOAD_CONFIG` / `WIFI_ENABLE` / `WIFI_SCAN` /
  `WIFI_SCAN_GET` / `WIFI_CONNECT` / `WIFI_DISCONNECT` / `WIFI_STATUS` / `WIFI_FORGET` /
  `WIFI_KNOWN` / `WIFI_SET_PRIORITY` / `PING` / `NTP_GET` / `NTP_SET` 等，详见 `<pxe/sys.h>`）。

同步诊断包装器会在用户态主动休眠，内核不会在系统调用里等待网络。协议栈只接受一个全局任务，
成功结果保留五秒或至调用者主动释放。`pxe_sock_open()` 的 `type` 为 `NEKO_SOCK_STREAM` (1, TCP)
或 `NEKO_SOCK_DGRAM` (2, UDP)；TCP 仅支持主动连接（客户端）：connect / send / recv / shutdown /
poll / waker，不支持监听、乱序重组或内核 TLS（TLS 由用户态库提供，Neko Browse 内置
libcurl/nghttp2/Mbed TLS）。DNS 只接受与配置服务器返回的 A 记录或 CNAME 链。更完整的应用开发说明见
[原生可执行程序开发指南](executable_develop.md) §3.1。

## 验证

GitHub Actions 在 Ubuntu 构建正式 ISO，另造不发布的测试 ISO。测试在隔离的 QEMU SLIRP 网络中启动 e1000
和 RTL8139，断言取得 DHCP 租约并访问宿主回环上的分块 HTTP 测试页。成功标记来自 Ring 3 浏览器绘制后的
提交；测试模式不会写入发布镜像的启动配置。
