## Pixel Neko OS v26A452f — Snow Neko（xHCI HID 错误恢复死循环、RTL8168M 0x6c0、BIOS 本地时间、GPU 窗口阴影 z 序）

**版本**：`26A452f`（Darwin 26A452f · Codename Snow Neko）  
**类型**：Pre-release（预发布版本）  
**构建架构**：x86_64（UEFI + Legacy BIOS 双启动，Limine 引导）

---

### 一、xHCI：实体机 HID 中断端点错误恢复死循环（严重卡顿 / 动画变慢）

**现场日志**（`20261222-1.log`，铭瑄 H610M-D，Intel 12 代 i3-12100F，xHCI `8086:7ae0`）：

- 30,120 行日志里 **14,855** 条 `[xHCI] command failed completion=19 type=33`，
  **7,428** 条 `[xHCI] intr_in completion code=4 for slot=2 dci=3/5/7`（三个端点各约 2,475 次）。
- 设备 2：High-Speed port=5，`VID:PID 41e4:2132`，class `03:01`（HID），4 个端点 → 三个中断 IN
  端点 dci 3 / 5 / 7。枚举、`cfgEP ... res=0`（slotState=3、epState=1）全部成功。

**根因（驱动错误恢复流程）**：

1. 中断 IN 第一次传输就返回 Transfer Event 完成码 **4 = USB Transaction Error**。
   xHCI 规范规定任何非成功完成（4、6 Stall、3 Babble、5 TRB Error …）都会让端点进入 **Halted**。
2. 旧驱动只对 code 6 发 Reset Endpoint；对 code 4 发的是 **Stop Endpoint**——而在 Halted 状态
   Stop Endpoint 非法，HC 返回命令完成码 **19 = Context State Error**（日志里的 command failed）。
   随后又发 Set TR Dequeue Pointer → 同样 19。
3. 然后旧代码 `ep_configured[dci] = false`，下一次 4ms HID 轮询又执行 **Configure Endpoint**
   （居然 res=0）→ 立刻再排一个中断 TRB → 又是 code 4 → Stop → 19 … 
   **三个端点 × 每 4 ms 无限循环**，把合成器线程拖垮（卡顿、动画变慢）。

**修复**（`drivers/usb/hcd/usb_xhci.c`）：

- 任何非成功完成统一按 Halted 处理：**Reset Endpoint → Set TR Dequeue Pointer**（`was_halted=true`），
  **不再**发 Stop Endpoint、**不再**清 `ep_configured`、不再 `endpoint->hcd_priv=NULL`。
  端点保持配置，下一次 doorbell 直接按新 dequeue 恢复 ring。
- 每个 DCI 记录连续错误次数 `ep_error_count[]`：只在前 3 次打印详细 `intr_in` 日志；达到
  **8 次**后把该端点标记 `ep_failed[dci]` 并打印一次 `disabled after N errors`，以后轮询直接返回
  0（不再重排 TRB、不刷日志、不做任何命令）。一次成功传输（code 1/13）会清零计数。
  设备重新枚举/新 slot 时状态自动清零。
- `[xHCI] command failed` 日志增加 `cmd=… slot=… dci=…`（可区分 Stop / Set TR Dequeue /
  Configure Endpoint 等），便于以后定位。
- **Normal TRB 清理**：普通/批量/中断 TRB 的 DW3 只应有 flags + Type(10..15)；旧代码多写了
  **保留位 bit16**。已从全部 Normal TRB（同步 bulk、异步 bulk、interrupt IN）中移除，避免对
  真实 Intel HC 违反 xHCI 规范（Data/Status Stage 的 DIR bit16 合法，保持不变）。
- `docs/USB.md` 增补上述恢复流程与计数规则；`docs/release-v26A452f.md` 记录现场日志统计。

---

### 二、RTL8168 仍未识别：实际是 RTL8168M（XID 0x6c0）

**v26A452e 的修复方向正确但没覆盖这块板**——新日志第 303 行：

```text
[PCI ] 02:00.0 10ec:8168 class=02:00 rev=2b irq=255 cmd=0000 (Network Controller)
[NET ] rtl8168: unsupported chip XID 0x6c0
```

- `(TXConfig >> 20) & 0xFCF` 得到 **0x6c0**。这是 **Realtek RTL8168M / 8111M**
  （PCI `10EC:8168`，SUBSYS `0123:10EC`，REV `2B`）——不是 8168H 的 0x541/0x540。
  上游 Linux `r8169` 在 v6.10-rc1 的 `39f59c72ad3a`（"r8169: add support for RTL8168M"）把它
  映射到与 RTL8168H 相同的 `RTL_GIGA_MAC_VER_46`；Realtek 表示**处理方式与 RTL8168H 完全相同**
  （ERI MAC、OCP PHY 等一整套 v26A452e 已实现的 8168H 路径）。
- 修复：XID 掩码表新增 `{ mask 0x7CF, value 0x6C0, "RTL8168M/8111M", phy_legacy=0, eri_mac=1 }`。
  即 8168M 现在走与 8168H 完全一致的 ERI 0xE0/0xE4 MAC 读取、OCP GPHY (0xB8) PHY 配置、
  TXCFG_AUTO_FIFO / RX_EARLY_OFF 等路径。
- 日志会打印 `rtl8168 up: RTL8168M/8111M XID=0x6c0 (OCP-basic) <MAC> link=…`。
- `docs/NETWORK.md` 同步注明 XID 0x6c0 / RTL8168M。

> 已知：v26A452e 对 8168H 的 OCP PHY 初始化可能让 `link=up` 出现得更晚（自协商需要时间）；
> 若 link 仍为 down，请提供 `rtl8168 up:` 一行与启动 ~10 秒后的日志。

---

### 三、BIOS 时间是 UTC+8 → 显示快 8 小时

**根因（已确认在代码中）**：`kernel/core/main.c` 开机时直接 `time_init(RTC 字段)`，即**把 BIOS RTC 当作 UTC**；
而界面用 `time_get_local_fields()` = UTC + 时区偏移（默认 480 分钟）显示。BIOS 里是本地时间时，
显示=BIOS 时间+8 小时（日期也可能跳到次日）。

**修复（将 CMOS RTC 定义为本地时间）**：

- `kernel/time/time.c` / `include/neko_time.h` 新增 `time_init_local()`：`UTC = RTC 字段 − 时区偏移`；
  `main.c` 开机改用 `time_init_local()`（在 `settings_init()` 加载已保存时区之后）。默认 UTC+8 时
  **顶部时钟直接等于 BIOS 时间**；时区为其他值（如 UTC）时，本地时间 = BIOS 时间 − 8h 等，
  UTC 绝对时刻保持正确。
- **修改时区后实时调整 BIOS**：新增 `pxe_kern_sync_rtc_from_local()`（`kernel/process/pxe.c`，含
  CMOS 写入：等 UIP 清零 → 置 SET → 写秒/分/时/日/月/年 → 恢复控制寄存器；支持 BCD/二进制，强制 24
  小时制）。以下成功路径会立刻把当前本地时间写回 RTC：
  - `NEKO_TIME_SET_TZ_OFFSET`（`pxe_time_set_tz_offset_min`）
  - `NEKO_TIME_SET_TZ_NAME`（`pxe_time_set_timezone` / 控制面板时区下拉框）
  - `NEKO_TIME_SET_UNIX_MS`（`pxe_time_set_unix_ms` 手动设时）
  - SNTP 校正（`kernel/time/sntp.c` 调 `time_set_utc_ms(corrected)` 后）
- 例如北京 16:00 将时区从 UTC+8 改为 UTC：桌面时钟变为 08:00，同时 BIOS RTC 被写为 08:00
  （本地时间），再切回 UTC+8 则显示 16:00 并写回 RTC。`pxe_get_unix_time_ms()` 始终是 UTC。
- 文档更新：`docs/phase-a2-a6-kernel-abi.md`、`docs/executable_develop.md`、`docs/DESKTOP.md`；
  `scripts/test_time_logic.c` 增加 `time_init_local` 的默认 UTC+8 / 负偏移时区断言（host 测试 OK）。

---

### 四、GPU 合成器：窗口堆叠时「边界特效被吞」

**现象**（图 1–3）：控制面板等多窗口重叠时，**上层窗口盖住下层窗口后，交界处的阴影/边界特效消失**。

**根因**：Neko Crystal Tier 2 的阴影画在一张**全屏 `shadow_surf` 底图**上，并在**所有窗口之前**
一次性 `draw_quad_tex`。因此任何下层窗口都会盖住上层窗口的阴影——只有桌面背景上能看到阴影，
窗口互相堆叠时上层窗口的边界阴影就被“吞”了。CPU 合成器（Tier 0/1）是逐窗口按 z 序画阴影的。

**修复**（`wm/compositor_gpu.c`）：

- 去掉全屏阴影底图的创建、绘制与 `prev_shadow` 清理路径（`g_gpu.shadow_surf` 不再分配）。
- `gpu_win_surf_t` 增加 **每窗口 ARGB 阴影表面** `shadow_surf / shadow_w / shadow_h / shadow_sh`：
  尺寸 `(frame_w+2*sh) × (frame_h+2*sh)`，窗口位于 `(sh,sh)`，alpha 用与 CPU 相同的
  `wm_theme_shadow_corner_alpha` / `wm_theme_shadow_edge_alpha` 表逐像素生成（Neko Crystal 的
  12px 阴影等）。尺寸/sh 不变时复用，变化时重建；窗口关闭、合成器销毁/降级时释放。
- `gpu_draw_frame()` 的 z 序循环中，在每个窗口的 `draw_crystal_glass` **之前**先绘制它自己的
  阴影面：这样阴影落在下层窗口上（与 CPU 合成器一致），上层窗口不会再吞掉下层边界；
  全屏窗口仍然不画阴影。
- 文档：`docs/DESKTOP.md`、`docs/driver_develop.md`（DWM 后端不需要维护全屏阴影底图）。

---

### 五、版本、文档与验证

- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX = f`；`include/version.h`：`OS_BUILD = 26A452f`，
  构建时间 `2026-12-21 09:30:00 UTC`；`boot/limine.conf`、`boot/limine-installed.conf`、
  `apps/install/install.c` 同步。
- `README.md`：v26A452f 头图/更新速览（新增 v26A452f 条目）；`docs/NETWORK.md`、
  `docs/DESKTOP.md`、`docs/USB.md`、`docs/executable_develop.md`、`docs/driver_develop.md`、
  `docs/phase-a2-a6-kernel-abi.md`、`docs/THIRD_PARTY_NOTICES.md` 等版本行/说明同步。
- 新增本文件 `docs/release-v26A452f.md`。

| 检查 | 结果 |
| --- | --- |
| `drivers/usb/hcd/usb_xhci.c`、`kernel/time/time.c`、`kernel/time/sntp.c`、`kernel/core/main.c`、`kernel/process/pxe.c`、`arch/x86_64/syscall.c`、`wm/compositor_gpu.c`（kernel CFLAGS `-Wall -Wextra`） | **通过，无告警** |
| `drivers/pdv/rtl8168/rtl8168.c`（PDV CFLAGS `-Wall -Wextra`） | **通过，无告警** |
| `scripts/test_time_logic.c` host 测试（含 `time_init_local` 新断言） | **OK** |
| `scripts/test_svga3d.c`（2574 checks） / `scripts/test_nv43.c`（`-UNDEBUG`） | **通过**（v26A452e 的圆角回归） |
| GitHub Actions `Build and Release OS ISO`：完整 ISO 构建 + QEMU e1000/rtl8139 网络与浏览器冒烟测试 | 云端构建并发布 Pre-release |

> **实机验证提示**：更新后请确认串口日志不再刷 `[xHCI] command failed` / `intr_in completion`；
> 网卡日志应为 `rtl8168 up: RTL8168M/8111M XID=0x6c0 (...)`；任务栏时间应等于 BIOS 时间（UTC+8）；
> 控制面板叠在其它窗口上时，上层窗口四周应仍有完整阴影。
