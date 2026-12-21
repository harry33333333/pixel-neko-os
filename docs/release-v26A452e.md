## Pixel Neko OS v26A452e — Snow Neko（RTL8168H 网卡识别修复、Neko Crystal 窗口 8px 圆角、控制面板透明度方向修正）

**版本**：`26A452e`（Darwin 26A452e · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 一、RTL8168 网卡无法识别（Realtek PCIe GbE Family Controller #2）

**用户硬件**：`PCI\VEN_10EC&DEV_8168&SUBSYS_012310EC&REV_2B`，即 Realtek RTL8168H / 8111H
（PCI 10EC:8168，子系统 0123:10EC，硅片版本 2B，XID `0x541`）。系统里完全看不到这块网卡。

**根因（两处）**：

1. **MAC 地址读错寄存器**：RTL8168E-VL 及更新芯片（含 8168H）的 MAC 地址保存在
   **ERI（Extended Register Interface）寄存器 0xE0 / 0xE4**，而旧 `rtl8168.pdv` 与老芯片一样
   读 `MAC0..MAC5 (0x00..0x05)`——在 8168H 上这不是有效 MAC，`rtl8168_mac_valid()` 失败后
   `rtl8168_init()` 直接返回 `-1`，**根本没有执行 `register_netif()`**，所以系统信息 / 控制面板
   的网络页里看不到任何网卡，也从未尝试 DHCP。
2. **XID 识别**：旧代码用 `(TXConfig & 0x7C800000) >> 20`（等价 `& 0x7c8`）丢掉了 XID 的
   低位变体（`0x541 → 0x540`），且用精确值 `switch` 匹配。换成 r8169 的
   **`(TXConfig >> 20) & 0xFCF` + 掩码/值表**，覆盖 8168B / C / CP / D / DP / E / E-VL / F /
   G / H / EP、RTL8411 / 8411B / 8117 的各个硅片变体（含 `0x541`、`0x540` 的
   RTL8168H/8111H、`0x481`、`0x2C1` 等此前未列出的 XID）。

**修复**（`drivers/pdv/rtl8168/rtl8168.c`）：

- 新增 **ERI 读**：`ERIAR (0x74) = 0xF000 | addr` → 轮询 bit31 → 读 `ERIDR (0x70)`；
  RTL8168E-VL 及更新芯片（`eri_mac`）从 ERI 0xE0 取 MAC 低 4 字节、0xE4 取高 2 字节（失败自动
  回退 MAC0 路径）。
- 旧芯片（≤ RTL8168F/8411）继续使用 `MAC0..5` 与 PHYAR；ERI 芯片不再往无效的 MAC0 回写 MAC。
- 新式芯片按 r8169 的配置：`TxConfig |= TXCFG_AUTO_FIFO (1<<7)`，
  `RxConfig = accept | RX128_INT_EN | RX_MULTI_EN | RX_DMA_BURST | RX_EARLY_OFF (1<<11)`；
  旧芯片保持原寄存器值。
- 新式芯片（RTL8168G/H/EP 等）的 PHY 自协商改走 **GPHY_OCP (0xB8)**：
  `OCP 地址 = 0xA400 + PHY寄存器×2`，执行 BMCR 复位 → ANAR/GBCR 通告 10/100/1000 与 PAUSE →
  BMCR `ANEG|RESTART`（OCP 不响应时保留 PHY 默认值；旧芯片继续 PHYAR）。
- 日志现在打印 `rtl8168 up: <chip> XID=0xNNN (PHYAR|OCP-basic) <MAC> link=...`，便于实机诊断。
- `docs/NETWORK.md` 同步注明 RTL8168H / XID 0x541 / ERI MAC 支持。

---

### 二、Neko Crystal 主题下窗口四角圆角缺失

**现象**：Neko Crystal 下窗口（如控制面板）的四个角看起来是直角（图 2）。

**根因（两个 GPU 后端的圆角半径都与主题的 8px 不一致）**：

- **VMware SVGA3D**：64×64 玻璃遮罩 atlas 的 TL/TR 角块是 16×16 texel，但 `draw_crystal_glass`
  的圆角方块尺寸是 `corner_radius × corner_radius`（主题 Crystal 传 8 → 8×8 px）。
  atlas 的 `SVGA3D_MASK_CORNER_R` 却是 **8 texel**（8px 圆半径只在 16px 方块里成立），
  16 texel 被缩到 8px 后圆角只有约 **4px**，视觉上几乎成直角。
- **NVIDIA NV43**：8×8 cap atlas 的四分之一圆半径硬编码为 **5px**（旧 Neko Basic 的半径），
  而 Crystal 主题要求 8px。

**修复**：

- `drivers/pdv/vmwgfx/svga3d.inc`：`SVGA3D_MASK_CORNER_R` 8 → **16 texel**（16 texel tile 映射
  8×8 px → 8px 圆角，与 CPU 的 `wm_corner8_alpha` 一致）。方形 TOPSMID/body/高光渐变不变。
- `drivers/pdv/nvg7x/nv43_3d.inc`：`NV43_GLASS_CORNER_R` 5 → **8**（8×8 cap atlas 生成 8px
  四分之一圆覆盖，与 Crystal 主题一致）；同步更新注释。
- 回归测试：`scripts/test_svga3d.c` 新增 `test_crystal_mask_radius()`（半径 16 时旧 8-texel
  弧内像素应为透明、弧上应有抗锯齿部分覆盖）；`scripts/test_nv43.c` 新增加角覆盖断言
  （旧 5px 下 (1,1)=159、(0,2)=79，现 8px 应为 0）。测试计数 2566 → **2574**。

---

### 三、控制面板「透明度」设置方向反了

**现象**：个性化页「视觉效果」的「透明度」滑块显示 0% 时玻璃实际完全透明（alpha 0），
100% 时完全不透明——与“透明度”的语义相反。

**根因**：该滑块直接绑定主题描述符的 `glass_opacity`（**不透明度 / alpha**：0 = 透明，
100 = 不透明），却标成“透明度”。

**修复**（`apps/cpanel/cpanel_theme.c`）：

- 显示值改为 **`透明度 = 100 − glass_opacity`**：100% = 完全透明，0% = 完全不透明；
  滑块位置、百分比文本、按下与拖动换算全部取反；
- 英文标签由 “Opacity” 改为 “Transparency”；
- 主题描述符 / `.pth` 的 `glass_opacity` 字段语义**不变**（仍是不透明度 0..100，ABI 不变），
  并在 `docs/executable_develop.md` 写明该换算关系，避免第三方主题编辑器和控制面板不一致。

---

### 四、文档更新

- `README.md`：版本 26A452d → **26A452e**，加入 v26A452e 更新速览（RTL8168H / 圆角 / 透明度）、
  ISO 文件名与发布说明链接同步。
- `docs/NETWORK.md`（v26A452e）：RTL8168 驱动支持列表补充 RTL8168H/8111H、XID 0x541、ERI
  MAC 读取、AUTO_FIFO / RX_EARLY_OFF；`docs/executable_develop.md`：3.6 变更表加入
  v26A452e，并说明透明度 UI 换算与 `glass_opacity` 语义；`docs/driver_develop.md` §2.4
  补充 `corner_radius` 为屏幕像素、遮罩 atlas texel 半径需 2×cr 的契约说明（附本项目的
  历史偏差）；`docs/P6_INSTALLER.md`、`docs/ACPI_S5.md`、`docs/DESKTOP.md`、
  `docs/THIRD_PARTY_NOTICES.md` 版本行 / 措辞同步到 v26A452e。
- 新增本文件 `docs/release-v26A452e.md`。

---

### 五、版本与验证

- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = e`（BUILD_NUMBER 保持 452）。
- `include/version.h`：`OS_BUILD = 26A452e`、`OS_FULL_STRING = Pixel Neko OS (Darwin 26A452e - Codename Snow Neko)`。
- `boot/limine.conf`、`boot/limine-installed.conf`、`apps/install/install.c` 同步 `26A452e`。

| 检查 | 结果 |
| --- | --- |
| `drivers/pdv/rtl8168/rtl8168.c` 以 PDV CFLAGS（`-Wall -Wextra`）编译检查 | **通过，无告警** |
| `apps/cpanel/cpanel_theme.c` 以应用 CFLAGS 编译检查 | **通过，无告警** |
| `scripts/test_svga3d.c`（含新增圆角遮罩半径断言） | **通过，2574 checks** |
| `scripts/test_nv43.c`（含新增 NV43 8px 圆角断言，`-UNDEBUG`） | **通过** |
| 完整 ISO 构建 + QEMU e1000 / rtl8139 网络冒烟测试 | 由 GitHub Actions `Build and Release OS ISO` 云端构建并发布 Pre-release |

> 实机提示：RTL8168H 的修复基于其公开的 XID / ERI 寄存器语义（Linux r8169 的 mac_info 表与
> MAC 读取路径）。启动后请在系统信息或串口日志确认 `rtl8168 up: RTL8168H/8111H XID=0x541 ... link=up`
> 并检查 DHCP 是否取得地址；若仍异常请提供该行日志。
