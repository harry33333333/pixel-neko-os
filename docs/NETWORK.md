# 网络预览（v26A355a）

Pixel Neko OS 从 `develop` 移植了单网卡 IPv4 栈。支持以太网、ARP、ICMP Echo、DHCPv4、UDP DNS A/CNAME，以及供原生浏览器使用的有限 TCP 客户端。网络状态可在桌面状态栏、系统信息或 `\PROC\net` 查看。

## 使用

- **QEMU：**启动 ISO 时指定 `-nic user,model=e1000` 或 `-nic user,model=rtl8139`。
- **VMware：**将虚拟网卡设为 `e1000` 并连接 NAT。此版本不承诺支持 VMXNET3、E1000e 或 AMD PCnet。
- **实机：**驱动识别 Intel 82540EM（`8086:100E`）、82545EM（`8086:100F`）和 Realtek RTL8139（`10EC:8139`）。云端测试使用 QEMU，不等同于实机验证。
- **外置 PDV 驱动（v26A452a）：**网络驱动已全部移出内核，以固定 PDV 写法随 `PDEVICE\` 加载：
  `e1000.pdv`、`rtl8139.pdv`、`rtl8168.pdv`（RTL8168/8111 PCIe 千兆有线）与
  `ar9280.pdv`（Qualcomm Atheros AR9280 PCIe 双频 2.4 GHz + 5 GHz 802.11n）。
  系统信息应用的“驱动”页只列出真实加载的 `.pdv` 模块（`PDV_CLASS_NETWORK`），
  不再伪造 `(built-in)` 网络条目。Wi-Fi 的 MLME/扫描/4 次握手仍由内核的
  `net/wifi` 802.11 核心完成，PDV 使用 `kapi->wifi_register_device()` /
  `kapi->wifi_receive()` 接入。

桌面启动后自动尝试 DHCP；失败时保持未配置，不擅自使用 QEMU 的静态 IP。`IPCONFIG /RENEW` 可重新尝试。没有后台续租、静态 IP 配置界面、IPv6、Wi-Fi 或通用套接字接口。

```text
IPCONFIG
IPCONFIG /RENEW
ARP
PING 10.0.2.2
TCPTEST example.org 80
```

`IFCONFIG`、`NETSTAT`、`ARP` 均读取同一份网络快照。`TCPTEST` 只检查单个主机端口是否能握手。QEMU 默认用户网络不一定转发外部 ICMP；不能仅凭 `PING` 超时断定 DNS 或 TCP 不通。

## Ring 3 SDK

同步诊断包装器会在用户态主动休眠，内核不会在系统调用里等待网络。异步 DNS 与 TCP 读取入口见 `sdk/include/pxe/sys.h`。协议栈只接受一个全局任务，成功结果保留五秒或至调用者主动释放。TCP 限于主动连接：最多发送 1 KiB 请求、读取 64 KiB 响应（含 HTTP 头），读取可随数据到达进行；不支持监听、长连接、乱序重组及 TLS。DNS 只接受配置服务器返回、与原问题匹配的 A 记录或答案区 CNAME 链；没有 DNSSEC、DNS over TCP 或通过别名另发查询的功能。

## 验证

GitHub Actions 在 Ubuntu 构建正式 ISO，另造不发布的测试 ISO。测试在隔离的 QEMU SLIRP 网络中启动 e1000 和 RTL8139，断言取得 DHCP 租约并访问宿主回环上的分块 HTTP 测试页。成功标记来自 Ring 3 浏览器绘制后的提交；测试模式不会写入发布镜像的启动配置。
