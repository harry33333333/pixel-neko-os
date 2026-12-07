## Pixel Neko OS v26A355a · Snow Neko

这是预发行版，适合在虚拟机中试用。发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件和对应源码快照。

- **VPlayer：**已用 0BSD 的 miniaac 1.0.1 替换 FAAD2，保留 H.264/MP4 和单声道或双声道 AAC-LC 音轨；HE-AAC、多声道 AAC 不支持。
- **IPv4 网络预览：**内置 e1000 和 RTL8139 轮询驱动，支持 DHCPv4、DNS、ICMP 和有限的 TCP 客户端。网络状态显示在桌面状态栏和系统信息中，命令行可用 `IPCONFIG`、`ARP`、`PING` 和 `TCPTEST`。
- **Neko Browse：**桌面新增原生 Ring 3 浏览器，可浏览小型静态 HTTP 页面，提供地址栏、前进/后退、刷新和滚动。

浏览器暂不支持 HTTPS、CSS 或 JavaScript，请勿输入凭据或敏感信息。网络仍是单网卡 IPv4 预览；没有后台 DHCP 续租，也未承诺 VMware E1000e、VMXNET3 或 Wi-Fi 支持。建议在 QEMU 使用 `-nic user,model=e1000` 或 `-nic user,model=rtl8139`。
