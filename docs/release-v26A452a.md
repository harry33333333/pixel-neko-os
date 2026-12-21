## Pixel Neko OS v26A452a — Snow Neko（VMware SVGA3D 像素中心修正、网络驱动全面 PDV 外置、RTL8168 与双频 AR9280）

**版本**：`26A452a`（Darwin 26A452a · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 一、VMware SVGA3D 仍然回退 2D 的根因与修复

#### 现场现象（`tst_output.txt`）

```
[SVGA3D] probe hwver=0x20001 (rev=0x0 leg=0x0 fifo_caps=0x77f caps=0xfdffc3e2 stdu=1)
...
[SVGA3D] stage3 sample r: white=127 edge=98 black=0
[SVGA3D] self-test stage failed: stage3 blur not applied
[SVGA3D] fault: offscreen 3D self-test failed -> falling back to VMware SVGA II (2D intact)
```

v26A451d 已修好 FIFO fence 超时，Stage 1（纹理/清屏）与 Stage 2（顶点色）在真实
VMware（`caps=0xFDFFC3E2`、GBObjects + STDU、`hwver=0x20001`）上通过；**只有 Stage 3 的
实时 4-pass 高斯模糊自检失败**，随后驱动按设计回退到 2D。阈值并未放宽。

#### 根因：v26A451c 把 v26A451b 的“半像素预偏置”回退错了

VMware 的 SVGA3D 光栅器继承了 D3D9 的 **整数像素中心** 约定，而不是“半整数像素中心”：

- Mesa 官方 SVGA 驱动（VMware 作者维护）的 `svga_state_framebuffer.c` 在
  `get_viewport_prescale()` 中明确注释：为了得到 GL 光栅规则，需要相对 D3D/SVGA
  原生行为对屏幕空间坐标做 **`(-0.5, -0.5)`** 的微调（pre-VGPU10 路径
  `adjust_x = -0.5; adjust_y = -0.5;`）；
- Mesa 提交 `1d05caf9`（Brian Paul，标题 *svga: fix pixel center integer*）写明：
  **“The svga/d3d9 convention is that pixel centers are at integer coordinates.”**
- 参考：<https://cgit.xenocara.org/lib/mesa/plain/src/gallium/drivers/svga/svga_state_framebuffer.c?h=mesa-21.2.1>
  与 <https://gitlab.freedesktop.org/mesa/mesa/-/commit/1d05caf9f2b27b1af4424ebd66584ab2b25025a5>。

v26A451b 曾用 `ndc = 2x/w - (w+1)/w` 的写法做了这个 −0.5 像素预偏置，但 v26A451c
在修复 GB 上下文 `SET_GB_SHADERCONSTS_INLINE`（1130）的同时，把该偏置误判为“丢失
最后一列/行”而改回了 `ndc = 2x/w - 1`。实际上 Stage 1/2 的采样点（8,24）离几何
边界很远，两种映射都能通过；**Stage 3 的模糊边缘正好落在半像素处**：
整数像素中心 + 当前顶点映射会让每个属性读取都向右下偏 0.5 px（半 texel）。
按整数像素中心模型逐 pass 复算，`white=127, edge=98, black=0` 与现场日志逐值吻合
（正确预偏置时边缘应约 56，落在既有 `40..90` 判据内，无需改阈值）。

#### 修复

- `drivers/pdv/vmwgfx/svga3d.inc` · `svga3d_bind_rt()`：恢复半像素预偏置
  `ndc_x = 2x/w − (w+1)/w`、`ndc_y = (h+1)/h − 2y/h`（等价于屏幕像素坐标 −0.5）。
- 同步按 VMware 官方 vmwgfx 的 `vmw_supports_3d()` 校对最低硬件版本：
  **`SVGA3D_HWVERSION_WS8_B1 (2.1)`**，而不是此前自定的 `WS65_B1 (2.0)`；
  WS65 及更老的 3D 引擎保持 2D（`FIFO 2D active (3D HWVERSION unsupported)`）。
  参考 Linux `drivers/gpu/drm/vmwgfx/vmwgfx_cmd.c`：`if (hwversion < SVGA3D_HWVERSION_WS8_B1) return false;`
  <https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/drivers/gpu/drm/vmwgfx/vmwgfx_cmd.c?h=v6.6>。
- `scripts/test_svga3d.c`：GPU 桩模型改为官方 SVGA3D 的**整数像素中心**语义
  （`cx = x; cy = y;`），并更新受半像素影响的 quarter-pixel 断言；新增
  `test_classify_ws65_below_official_minimum` 回归用例（WS65 必须保持 2D）。
  主机测试 **2566 checks 全部通过**。

---

### 二、网络驱动全面外置为固定 PDV 写法（`PDV_CLASS_NETWORK`）

#### 1. DDK / 内核网络 PDV 契约

- `sdk/ddk/include/pdv/ddk.h` 末尾追加（保持向后兼容，只追加）：
  - `pdv_netif_t`（与内核 `netif_t` 字节布局完全一致）与 `PDV_NET_IFACE_TYPE_*` 常量；
  - `pdv_wifi_dev_t` / `pdv_wifi_caps_t`（与 `include/wifi.h` 的 `wifi_dev_t` 布局一致），
    并新增 `PDV_WIFI_STD_A`（`include/wifi.h` 同步补 `WIFI_STD_A`，802.11a 是 5 GHz 的
    传统 OFDM 制式）；
  - `pdv_kernel_api_t` 新增：`register_netif`、`unregister_netif`、`net_receive`、
    `wifi_register_device`、`wifi_unregister_device`、`wifi_receive`。
- `kernel/pdv.c`：实现上述 6 个 DDI 包装函数，并以 `_Static_assert` 守护
  `pdv_netif_t` / `pdv_wifi_dev_t` 的大小与 `send/poll/tx` 偏移（ABI 编译期校验）。
- `net/net_core.c`：`net_boot_start()` 不再调用内置 `e1000_init()/rtl8139_init()`；
  改为检查 PDV 已注册的 `netif` 并在无任何网卡时输出提示。PDV 自动加载发生在
  `net_boot_start()` 之前，因此补上“加载 `net.ini` 后对已注册接口重新应用 profile”，
  并在运行期新注册（`Load .pdv...` / Rescan）且 link-up 的网卡上自动启动 DHCP。

#### 2. e1000 / rtl8139 迁入 `PDEVICE\`

- `drivers/net/e1000.c` → `drivers/pdv/e1000/e1000.c` + `e1000.pdi`（`NETWORK`，`8086:100e/100f`）。
- `drivers/net/rtl8139.c` → `drivers/pdv/rtl8139/rtl8139.c` + `rtl8139.pdi`（`NETWORK`，`10ec:8139`）。
- 源码只 `#include <pdv/ddk.h>`，通过 `kapi->register_netif()` 注册、`kapi->net_receive()`
  上送接收帧，保持原有轮询 TX/RX 行为与日志格式；`Makefile` 的 `C_SRCS` 移除旧内置文件，
  `PDV_DRIVERS` 追加 `e1000 rtl8139 rtl8168 ar9280`。CI 的 QEMU e1000 / rtl8139 网络冒烟
  测试将验证冷启动时 PDV 自动加载链路。

#### 3. 系统信息“驱动”页去掉内置网络伪条目

- `kernel/process/pxe.c` · `r0_api_enum_pdv_drivers()`：删除在没有任何 `PDV_CLASS_NETWORK`
  模块时合成 `(built-in)` 网络条目的代码块。系统信息现在与显示/音频/存储驱动完全一致，
  只显示真实装载的 `.pdv` 文件（`e1000.pdv`、`rtl8168.pdv`…）及真实版本/页数。

---

### 三、新增设备支持

#### 1. `rtl8168.pdv` — Realtek RTL8168 / RTL8111 / RTL8411 PCIe 千兆有线

- 匹配 `10ec:8168`（并兼容同族 `10ec:8162`、`10ec:8161` 的 PCIe 封装）。
- 自动选择第一个有效 MMIO BAR；按 RTL8168 编程模型实现：`ChipCmd` 软复位、
  `Cfg9346` 解锁/回锁、MAC 读取与 RAR0 写回、256 项 RX / 32 项 TX 的 16 字节描述符环
  （`len/flags + VLAN + 64-bit buffer addr`，`OWN/EOR/FS/LS`）、`RxConfig`/`TxConfig`/
  `RxMaxSize`/`MaxTxPacketSize`、`TxPoll` NPQ 门铃、C+ 校验和/VLAN 以及中断全 mask 的纯轮询模式。
- 通过 `TxConfig` 的 XID 位识别 RTL8168B/C/CP/D/E/E-VL/F/8411/G/GU/H/EP/FP；对 PHYAR
  世代的芯片通过 `0x60` 完成 PHY 软复位、10/100/1000 半/全双工与 pause 自协商广告；
  新世代走基础配置并在日志标注。链路状态读取 `PHYstatus(0x6C).LinkStatus`。

#### 2. `ar9280.pdv` — Qualcomm Atheros AR9280 PCIe 双频 802.11n

- 匹配 `168c:002a`（AR9280），使用 PDV WiFi 契约 `kapi->wifi_register_device()` 接入内核
  `net/wifi` 802.11 核心（SoftMAC，内核已有扫描/关联/WPA2 4 次握手/RSN-CCMP）。
- **双频能力**：`caps.bands = PDV_WIFI_BAND_2G | PDV_WIFI_BAND_5G`；
  `standards = A|B|G|N`；`bandwidths = 20|40 MHz`；2T2R（`max_tx_chains=2`、
  `max_rx_chains=2`）；`WPA2-PSK / WPA2-SHA256 / OPEN + CCMP128`、PMF/AMSDU。
- 内置完整双频信道计划：2.4 GHz 1–13（2412–2472 MHz）；5 GHz UNII-1/2A/2C/3
  36–64、100–140、149–165（5180–5825 MHz）；`set_channel()` 可在两频段间切换，
  默认 5 GHz 36 信道。
- 硬件层：PCIe BAR0 映射、`SREV(0x4020)` 识别、RTC/MAC 复位、`STA_ID0/1` MAC 读取
  （无效时使用本地管理地址）、中断全屏蔽轮询、通过 `wifi_receive()` 上送帧。
- 说明：本提交完成的是 AR9280 的 PCIe 枚举、复位、MAC、双频信道计划与 `wifi_dev`
  注册（控制面）；ath9k 级 RF/PHY 校准表与完整 TX/RX 数据面仍需在真实 AR9280 板卡上
  继续验证，本驱动不会谎报为仅 2.4 GHz 设备。

---

### 四、版本与文档

- `Makefile`：`PIXEL_NEKO_BUILD_NUMBER = 452`、`PIXEL_NEKO_BUILD_SUFFIX = a`；
  `scripts/build_number.txt` → `452`。
- `include/version.h`：`OS_BUILD = 26A452a`、`OS_FULL_STRING = Pixel Neko OS (Darwin 26A452a - Codename Snow Neko)`。
- `boot/limine.conf`、`boot/limine-installed.conf`、`apps/install/install.c` 同步 `26A452a`。
- `docs/driver_develop.md` 新增“网络（NETWORK）`*.pdv` 固定写法”章节；`docs/NETWORK.md`
  与 `scripts/make_iso.sh` 的离线 payload 清单加入四个网络 PDV。

---

### 五、验证

| 检查 | 结果 |
| --- | --- |
| `scripts/test_svga3d.c`（整数像素中心模型 + 半像素修复 + WS8_B1 最低版本） | **通过，2566 checks** |
| 四个网络 PDV（e1000 / rtl8139 / rtl8168 / ar9280）以 `PDV_CFLAGS` 编译 | **通过（-Wall -Wextra 无告警）** |
| `kernel/pdv.c`、`net/net_core.c`、`kernel/process/pxe.c` 以内核 CFLAGS 编译 | **通过** |
| `scripts/license_scan.py` | **OK** |
| ISO 构建 + QEMU e1000 / rtl8139 DHCP+HTTP 冒烟 | 由 GitHub Actions `Build and Release OS ISO` 云端执行，本发布由工作流自动发布为 Pre-release |

本地未进行完整内核/ISO 构建（按要求不在本地编译）。
