# Pixel Neko OS (64-Bit)

[![Build and Release OS ISO](https://github.com/harry33333333/pixel-neko-os/actions/workflows/build.yml/badge.svg)](https://github.com/harry33333333/pixel-neko-os/actions/workflows/build.yml)

> **Pixel Neko OS (Version Darwin 26A475e - Codename Snow Neko)**
>
> 现代化 64 位模块化宏内核与复古像素桌面操作系统（完整支持简体中文 / English 双语与拼音输入法）

**最新版本 v26A475e**：**低延迟音频子系统（46 ms DMA 半区）与 PvZ MO3 完整循环/音色、禅境花园及亮部文字渲染修复**——
（1）**低延迟内核与 PDV 音频子系统**：将 `drivers/audio/audio.c` 与全部 4 个音频 PDV 驱动（`hdaudio` / `ac97` / `ct4810` / `cmi8738`）DMA 双缓冲由 `64 KiB / 32 KiB`（185.76 ms/半区）优化为 **`16 KiB / 8 KiB`（46.44 ms/半区）**，同步将 `sdk/libsdl_pxe/src/sdl_audio.c` 目标缓冲水位收紧至 ~85 ms（512 帧块、4 ms 轮询），端到端音频延迟由 ~485 ms 降至 ~95–110 ms。
（2）**PvZ MO3 动态音乐修复**：修复 `mo3_unpack.cpp` 将 XM 224–256 行 Pattern 截断为 200 行导致 5 首曲目（含 Choose Your Seeds 串到第 4 大关、标题曲、僵王、Loonboon、Cerebrawl）丢失尾部 `Bxx` 循环跳转的问题；补齐 195 条 XM `Exy` 扩展效果（`0x11` 音符延迟等）、修正 XM `fadeOut` 至 IT 范围缩放（消除钢琴/弦乐/贝斯松键断音），并在 `audio_backend.cpp` 切歌时彻底重建 `libxmp` 播放器状态消除跨曲残音与通道串扰。
（3）**PvZ 渲染修复**：修复 `render_backend.cpp` `GLImage::Blt` 漏检 `mHasTrans` / `CommitBits()` 导致 1-bit 透明文字淡入到最亮（`alpha=255`）瞬间变白块的问题；为 `GLImage::StretchBlt / StretchBltMirror` 实现完整 `pxe_blit_transform` 路径（支持 `DRAWMODE_ADDITIVE`），修复禅境花园叠加阳光层时整屏变黑的问题。
（以下延续 v26A475d / v26A475c / v26A475b / v26A475a 核心能力）：
（1）**崩溃诊断与符号回溯（Phase D）**：构建期通过 `scripts/gen_symtab.py` 自动从 `bin/kernel.elf` 生成二进制符号表 `boot/KERNEL.SYM`（`NKSY` v1）并经 Limine `module_path` 随内核加载；内核及全部 `.pdv`/`.pxe` 启用 `-fno-omit-frame-pointer` 与安全页表校验 RBP 栈回溯（Ring 0 & Ring 3）；`pdv_display_driver_t` 尾部追加锁无关 `panic_restore_scanout`（NV43 恢复 VRAM `0x0` 扫描输出、VMware SVGA 恢复 LFB），确保 3D 加速开启时触发 Kernel Panic 也能强制点亮 840×560 Classic Mac Platinum 双框红底崩溃诊断屏（含 `#PF` 标志解码、符号化 `RIP`/12 帧回溯、`OP @RIP` 字节、死锁安全自动写入 `C:\log\crash-*.dmp` 与 Ring 3 `C:\log\crash-r3-<app>-*.dmp`，按 `R`/`Enter` 重启）。
（2）**游戏级 OS 基础设施（Phase P1）**：内核音频引擎新增 **8 通道纯整数软件混音器**（每通道独立 64 KiB 环形缓冲、16.16 定点重采样、音量/静音与 `int32` 饱和限幅，进程退出自动回收）；窗口管理器补齐 `PXE_EV_KEY_UP`、`PXE_EV_FOCUS_GAINED/LOST`、F1–F12 / KP0–KP9 键码、多键捕获安全与 `pxe_win_set_cursor_visible()`（GPU/硬件/软件光标三路同步隐藏）；`libpxe` / `libpxec` 新增 SSE2 加速 2D 混合与仿射变换库（`pxe_blit_*`）、`pxe_get_ticks_ms()` 及按 key 动态分配的共享内存 IPC（`pxe_shm_attach()`）；FAT32 新增 256 槽稀疏簇检查点缓存消除大文件随机 `seek` 的 $O(N)$ 链遍历。
（3）**轻量 SDL3 适配层（Phase P2）**：新增 MIT 许可的 `sdk/libsdl_pxe/`（`PXE_USE_SDL=1`）及示例 `sdk/examples/sdl_demo/`，覆盖窗口/渲染器/纹理/SSE2 呈现、键盘鼠标与焦点事件、`SDL_AudioStream`、定时器及路径 API。
（4）**可选 64 位原生《植物大战僵尸》移植（私有子模块 `games/pvz`，默认 `BUILD_PVZ=0`）**：保持主仓库 100% 宽松许可隔离；启用 `BUILD_PVZ=1` 可编译 64 位原生 `pvz.pxe`（首次启动自动检测并在缺少 `main.pak` 时弹出双语引导窗 + 原生文件选择器保存路径至 `pvz.ini`；SSE2 渲染、`stb_image`、`stb_vorbis`、`.au`/`.wav`/`.mp3` 与自定义 MO3→IT 解包 + `libxmp` 30 通道动态 BGM；Options 原生开关解锁全部 13 个隐藏小游戏与 4 个隐藏无尽生存；内置 `Ctrl+F1..F12` / `Ctrl+NUM0..9` GOTY 修改器与 HUD 提示）以及独立 5 标签页原生 64 位修改器 `pvz_trainer.pxe`（含离线 PopCap `main.pak` 解包/封包工具）。
网络与 Wi-Fi 说明见 [docs/NETWORK.md](docs/NETWORK.md)，历史发布见 [GitHub Releases](https://github.com/harry33333333/pixel-neko-os/releases)。

### 🆕 v26A452a → v26A475e 更新速览

- **v26A475e**：音频 DMA 双缓冲收紧为 16 KiB / 8 KiB（46.44 ms/半区）+ `libsdl_pxe` ~85 ms 动态水位，端到端音频延迟降低近 5 倍（~485 ms → ~100 ms）；修复 PvZ MO3 224–256 行 Pattern 截断串歌、XM `Exy` 扩展效果、`fadeOut` 缩放与切歌残音；修复 PvZ 1-bit 透明文字最亮变白块及禅境花园 `StretchBlt` 叠加模式黑屏。
- **v26A475d**：修复 `libsdl_pxe` 音频水位上限（55 ms）低于 HDA 32 KiB DMA 半区（185.76 ms）导致的周期性“咚咚咚”断续音频问题，改为按 `dma_latency_us` 动态维持 ~300 ms 连续水位；内核多通道混音环由 64 KiB 扩容至 128 KiB 并补齐首帧预缓冲保护。
- **v26A475c**：修复内核 FAT32 长文件名跨簇扩展残留 `0x00` 截断后续文件（本地第 70 个 `.compiled` 文件报错）与 `make_short_alias()` 同前缀第 10+ 文件 8.3 短名冲突/70ms 停顿，新增 FAT32 多簇 LFN 宿主回归测试；PvZ `Definition.cpp` / `FileSystem.cpp` 编译缓存全量接入 Live 模式 `/mem/pvz/` 内存存储，修复 Live 启动 `LoadBar_sprout.reanim.compiled` 报错。
- **v26A475b**：修复 `pvz.pxe` 在仅有 `main.pak`（缺少外部可选 `properties/partner_logo`）时无法启动的问题；新增 Live 模式纯内存动态存档（`/mem/pvz/`，重启游戏失效）与本地安装模式动态系统盘符识别；修复 `libsdl_pxe` 音频泵线程与 PvZ 混音/libxmp 并发锁竞争，并将 `libpxe` `pthread` 默认栈扩容至 512 KiB。
- **v26A475a**：图形化崩溃诊断屏与 `boot/KERNEL.SYM` 符号回溯 + 死锁安全 `.dmp` 转储 + NV43/VMware `panic_restore_scanout`；8 通道纯整数软件混音器、游戏级 WM 输入（`KEY_UP`/`FOCUS`/F1–F12/KP0–9/光标隐藏）、SSE2 2D Blit 库、FAT32 稀疏簇缓存与按 key SHM IPC；MIT `sdk/libsdl_pxe` + `sdl_demo.pxe`；可选私有子模块 `games/pvz`（`BUILD_PVZ=1`）。
- **v26A454b**：修复 GeForce 6600 LE（NV43）开启 3D 加速后卡顿与 `vplayer.pxe` 播放视频 `#PF` 崩溃。

- **v26A452a**：VMware SVGA3D 采用整数像素中心（修复实时模糊自检）、最低 3D 硬件版本对齐 WS8_B1；
  网络驱动全部移到 `PDV_CLASS_NETWORK`（`e1000` / `rtl8139` / `rtl8168` / `ar9280`），新增
  RTL8168/8111 千兆有线与 Qualcomm AR9280 双频 802.11n Wi-Fi（实验性）PDV。
- **v26A452b**：Neko Crystal Tier 2 修复——软件光标由 GPU 帧绘制、顶栏补回 Neko 彩虹 Logo、
  音量面板改由 GPU 实时模糊绘制（点击后不再退回 Neko Basic 帧）、关机黄色提示经 GPU 呈现；
  NV43（GeForce 6600LE）补齐 NV40_3D 缺失的 `SCISSOR_HORIZ/VERT` 编程，3D 自检恢复。
- **v26A452c**：窗口标题文字与玻璃按钮改为逐窗口 ARGB 表面按 z 序合成（被遮挡窗口的标题不再
  透到前景窗口上）；顶栏音量 / 网络图标恢复为 Neko Basic 同款像素字形，并区分有线（电脑+网线+
  地球）与无线（4 格信号条，按 RSSI；未连接均为地球+红叉）、静音（红叉）。
- **v26A452d**：Neko Crystal 下“仅显示边框”的窗口拖动 / 缩放（及桌面图标拖动）虚线框改由 GPU
  覆盖层绘制；新增**窗口缩放预览开关**（控制面板 → 常规页，与“窗口拖动”开关并列：显示窗口内容 /
  仅显示边框）；PXE SDK 与 PDV 驱动开发文档同步到当前实现（含旧版二进制不再兼容的说明与迁移指南）。
- **v26A452e**：修复 **RTL8168H / 8111H**（PCI `10EC:8168`，SUBSYS `0123:10EC`，REV `2B`，XID `0x541`）
  无法识别网卡的问题——改用 `(TXConfig >> 20) & 0xFCF` 掩码式 XID 识别表并补全 8168B–8168H/8117
  的变体；RTL8168E-VL 及更新芯片从 **ERI 0xE0 / 0xE4** 读取 MAC 地址，并使用 `TXCFG_AUTO_FIFO` /
  `RX_EARLY_OFF` 配置。修复 **Neko Crystal 窗口四角圆角缺失**：SVGA3D 玻璃遮罩的圆角半径由 8 改为
  16 texel（对应屏幕 8px）、NV43 由 5px 改为 8px，与 Neko Basic/Crystal 的 CPU 圆角一致；控制面板
  「透明度」滑块改为真正的透明度语义（100% = 完全透明，0% = 完全不透明；此前显示的是不透明度）。
- **v26A452f**：**RTL8168M**（XID `0x6c0`，PCI rev 2B——与 8168H 相同的处理路径，Linux r8169
 39f59c72 的同一判定）加入 XID 表；**xHCI**：HID 中断端点返回 USB Transaction Error 后不再发
  非法的 Stop Endpoint（Context State Error 19）并反复重新 Configure Endpoint——改为 Reset
  Endpoint + Set TR Dequeue Pointer 并保留端点配置，连续 8 次失败后停用该端点（解决实体机的
  上万条 `command failed` 日志、卡顿与动画变慢）；**时间**：BIOS/CMOS RTC 视为**本地时间**
  （默认 UTC+8 时直接显示 BIOS 时间，不再当作 UTC 再加 8 小时），修改时区 / SNTP 校正 / 手动设时后
  把新本地时间写回 RTC；**GPU 合成器**：窗口阴影改为逐窗口 ARGB 表面并在各自窗口前按 z 序绘制，
  堆叠时下层窗口不再吞掉上层窗口的边界阴影；清理 Normal TRB 的保留位 bit16。
- **v26A453a**：**AR9280** PDV 补齐 PCIe/RTC/PLL、MAC/BB/RF 初始化值、RX/TX 增益表、合成器与
  AGC 校准及 64 项 DMA RX 环；**NV43（6600LE）** 移除非法 NV20/NV30 方法并加强点击首帧刷新；
  **NMI** 自检改为每 CPU pending 与 INT2 兜底；NVIDIA 驱动日志前缀改为 `NVIDIA PCIe GPU`。
- **v26A453b**：**NV43（GeForce 6600LE）** 修复 3D DWM 启动时向 `DMA_*` 方法（`0x0180..0x019C`）
  误传裸 PRAMIN 实例地址而非 RAMHT 句柄导致的 PFIFO `CACHE_ERROR` 停摆，改用独立 `0x003D`
  读写 DMA 对象句柄（`0x80000021 -> 0x1214`）；修复 `fp_blur_separable` 与 `fp_crystal_glass`
  微码漏写目的寄存器 `r1/r2/r3` 与写入空洞方法 `0x02BC`；3D 故障恢复改为重置并重绑 PFIFO+PGRAPH
  2D 引擎并引入 SMP 自旋锁，彻底解决 2D 引擎连锁 `idle timeout`。**AR9280** 修复 `ar9280_rx_process()`
  误将未加密信标触发的 `AR_RXS8_KEY_MISS` 当作错误丢弃导致 `0 network(s)` 的致命问题，新增
  AR5416/AR9280 EEPROM（真实 MAC、天线开关、链掩码与前端参数）读取、`AR_PHY_CCA` 噪声底加载与
  `AR_PHY_AGC_CONTROL_NF` 校准、正确的 PHY 激活顺序与 RXEOL 恢复，并在 `mlme.c` 中改为调谐完成
  后再开始 180 ms 被动扫描驻留计时。
- **v26A453c**：**控制面板 Wi-Fi 扫描修复**——`cpanel_wifi.c` 适配内核异步扫描流程，不再在
  `WIFI_SCAN` 返回初始 `count=0` 时立即报告“未发现热点”，改为按 150 ms 轮询 `WIFI_SCAN_GET`
  实时刷新已发现网络并在切入 Wi-Fi 页时自动加载内核缓存结果；内核侧 `wifi_scan_*` /
  `wifi_get_status` 补齐 `g_net_lock` 锁保护且 `WIFI_SCAN` 返回当前扫描标志与计数。
  **NV43（GeForce 6600LE）** 修复实机 `PGRAPH INVALID_STATE / DMA_WIDTH_B (nsource=0x00040000)`：
  绑定全部 NV40_3D DMA 槽位（`COLOR1..3`、`VTXBUF1`、`FENCE`、`QUERY`），为 `COLOR1..3` 编程有效
  64B pitch（消除复位后 `COLOR1_PITCH=0` 导致的 `DMA_WIDTH_B`），补齐 `ANTI_ALIASING_CONTROL`
  (`0xFFFF0000`)、`TRANSFORM_TIMEOUT` (`0xFFFF`)、`ZCULL_ENABLE`、`RENDER_ENABLE`、`FP_PACKER`
  及未用顶点流/纹理单元关闭，清除 `TEX_FORMAT`/`TEX_SWIZZLE` 中的 NV30 专属位，修正 `COL1`
  输出寄存器（`o[2]` / `VP_RESULT_EN` bit1），并拆分故障日志防止截断 `mthd`/`data`。
- **v26A453d**：**AR9280 加载后启动卡死修复**——`net_get_info()` 的快照路径在持有
  `g_net_lock` 时调用会自动加锁的 `wifi_get_status()`，存在 `wlan#` 时于桌面首帧前自死锁；
  新增 `wifi_get_status_locked()` 并在快照中复用。AR9280 校正 EEPROM 状态协议错误位并在
  RTC 上电复位后先配置 PLL；本轮不修复 6600LE 3D 加速。
- **v26A453e**：**AR9280 真实连接与 Wi-Fi 状态修复**——补齐硬件 TX 队列 / 128B 描述符、
  2.4 GHz / 5 GHz 速率与 MAC 定时寄存器，5 GHz 关联请求只携带 OFDM 速率；WPA2 握手改为
  关联完成后才开始计时，CCMP 发送、接收与 GTK 组播（DHCP Offer/Ack）可用；新增 ICMP 网关
  ping 验证，`WIFI_STATUS.result` 改为状态位（L2 / IPv4 / ONLINE / CONNECTING，`mode` 返回
  最近错误）。控制面板 Wi-Fi 页据此展示连接进度与 IP，仅在 ping 成功后才显示已连接；修复
  TrueType 字体下密码输入光标错位。未修复 6600LE 3D 加速。
- **v26A453f**：**Wi-Fi 扫描缓存与 RSN 兼容性修复**——修正 WPA1 vendor IE 位于 RSN IE 之前
  时 BSS 被误判为不支持的问题（按最终 RSN 能力重算兼容性）；扫描期间保留并更新 BSS 缓存，
  连接优先复用缓存中兼容的最强 BSS，5 GHz 驻留提升至 260 ms；控制面板打开 Wi-Fi 页自动扫描，
  目标不支持时限制重试并输出 BSS 诊断日志；WPA2-PSK + 强制 PMF 目标会通告 MFP-capable
  尝试连接（BIP/SA Query 未实现）。未修复 6600LE 3D 加速。
- **v26A453g**：**RSN PRF 缓冲区越界与 M3 密钥数据解包修复**——`rsn_prf()` 的 `msg[96]` 实际需要
  100 字节（`Pairwise key expansion\0` + 76 字节 MAC/Nonce + 1 字节计数器），越界写使 PTK 第 20
  字节起的 HMAC 结果错误：KCK（PTK[0..15]）仍正确，所以 M3 的 MIC 校验通过，但 KEK（PTK[16..31]）
  错误，导致 `RSN: key data unwrap failed`，实机 ASUS-6600 四次重传后掉线。现扩大为 128 字节；
  新增 `scripts/test_rsn.c`（独立参考向量 + 合成 M3→M4→GTK 安装→连接的宿主测试）并在 CI 中执行；
  同时修复 RFC 3394 unwrap 的 64 位计数器截断（n > 42）与 RSN IE 解析边界检查。`angela` 为错误
  密码（本就不应连接成功）。未修复 6600LE 3D 加速。
- **v26A453h**：**NV43（6600LE）3D `DMA_FENCE` 槽位修复**——实机日志在 `mthd=01a4`
  （`DMA_FENCE`）上报 `intr=00100000 nstatus=01000000 nsource=00000004`（INVALID_STATE /
  PROTECTION_ERROR）。该槽位要求 4KiB 对齐的专用 fence notifier，不能复用共享普通 VRAM DMA
  对象；改为与旧 Mesa NV40 驱动相同的 null handle 绑定（本驱动未使用硬件 fence）。同时把
  NV4x DMA 对象第 3 个字补成与第 2 个字相同的 frame|flags=2（2D VRAM/ring、3D 对象），
  更新 `scripts/test_nv43.c` 断言，并新增 `DMA_FENCE` 陷阱的 DMA 对象字段诊断日志。
  3D 自检结果仍需下一份实机日志确认。
- **v26A453I**：**AR9280 CCMP 数据帧 TX/RX 与 DHCP/静态 IPv4 修复**——读取 EEPROM
  `calTargetPowerCck/2G/5G` 校准表按信道频率插值，写入 `AR_PHY_POWER_TX_RATE1..4` 与
  `AR_PHY_POWER_TX_SUB`（修复 24–54 Mbps 默认 5–6.5 dBm 导致 DHCP/ARP 数据帧无 ACK）；
  TX 4 级重试末级回退 1 Mbps CCK / 6 Mbps OFDM；数据帧初始速率改为最高基础速率；
  软件 CCMP 将成对密钥与组密钥的 RX PN 重放计数分开，并按 AP BSSID 过滤同信道其他 BSS 的组播帧。
  未修改 6600LE 3D 驱动。
- **v26A453J**：**NV43（6600LE）3D PFIFO CACHE_ERROR / RAMHT null 对象修复**——在 RAMHT 中
  注册 `NV01_NULL_CLASS`（0x0030）的 handle 0 对象（实例字 `0x00001030` /
  `0xFFFFFFFF`，按 NV4x 线性探测避开已占用 slot 0 的 2D surface 对象），`DMA_FENCE`
  绑定到该对象而不是悬空的方法值 0；未使用的 `DMA_QUERY` 槽不再绑定通用 DMA 对象；
  PFIFO 故障诊断新增 cache 方法/`PULL`/`HASH` 字段；`scripts/test_nv43.c` 模拟 RAMHT 线性探测。
- **v26A453k**：**NV43（6600LE）3D `TRANSFORM_TIMEOUT` 参数修复**——实机 v26A453J 日志
  消除 PFIFO `CACHE_ERROR` 后，在 `mthd=1ef8`（`NV40_3D TRANSFORM_TIMEOUT`）报
  `DATA_ERROR / INVALID_VALUE`（`data=0000ffff`）；该寄存器高 16 位编码顶点程序寄存器数
  （`REGISTER_COUNT` = 32 或 48），不可为 0。现改为 `0x0020FFFF`（32 个 VP 寄存器 +
  `0xFFFF` 超时计数），并同步更新 `scripts/test_nv43.c` 校验。
- **v26A454a1**：**NV43（6600LE）3D `TEX_FORMAT` 必备位修复**——v26A453k 实机日志确认
  PFIFO/PGRAPH 已推进到纹理格式设置，在 `mthd=1a04`（`NV40_3D TEX_FORMAT0`）报
  `DATA_ERROR / INVALID_VALUE`（`data=00016529`）。NV40 的 `FORMAT` 字段仅占 bits `[12:8]`，
  bit15（`0x8000`）是独立的必备位（Mesa `nv30_texture.c` 对所有 NV40 纹理视图无条件置位），
  此前被当作 NV30 高位一并清除。现恢复该位，格式为 `0x0001E529`；`scripts/test_nv43.c`
  断言 bit15 必须存在、bits `[31:20]` 必须为 0 且自检纹理格式精确等于 `0x0001E529`。
  CI 的版本号解析放宽为 `[A-Za-z0-9]*` 后缀，以支持 `v26A454a1` 这类多字符后缀。
- **v26A454a2**：**NV43（6600LE）3D `TEX_FILTER` 必备位修复**——v26A454a1 实机日志确认
  PFIFO/PGRAPH 已推进到纹理采样状态，在 `mthd=1a14`（`NV40_3D TEX_FILTER0`）报
  `DATA_ERROR / INVALID_VALUE`（`data=02020000`）。NV40 `TEX_FILTER` 的 bit13（`0x2000`）
  是 Envytools 未命名的必备位（Mesa `nv30_texture.c` 对所有 sampler 设置
  `so->filt = filter_mode(cso) | 0x00002000`，`nv30_transfer.c` 的 NV40 blit 对
  LINEAR / NEAREST 均置位）。现 `NV43_3D_TEXFILTER_LINEAR = 0x02022000`、
  `NEAREST = 0x01012000`；`scripts/test_nv43.c` 断言 bit13 必须存在并校验自检线性过滤值。
- **v26A454a3**：**NV43（6600LE）3D 启动卡死、PGRAPH 上下文与 FP30/管线状态修复**——
  v26A454a2 放行 `TEX_FILTER` 后，实机首次执行 3D 纹理绘制时因 `nv43_init_engines()` 缺少
  NV43（`0x43`）PGRAPH 3D 上下文默认寄存器（`0x401954..0x403C18`、16 片段/4 顶点纹理单元及
  clip rects），且 `PMC_ENABLE` 复位前未静默 PFIFO/PGRAPH 而卡死在进桌面前。现补齐 NV43 3D
  PGRAPH 上下文默认寄存器与复位前引擎静默；同时修复 4 段 FP30 微码缺少 `COND_TR`（`0x1C9C0000`，
  否则条件码 `FL` 跳过全部指令）与 `NONE_SRC` 寄存器类型错误、`RENDER_ENABLE`（`0x1E98`）改为
  `0x01000000`、`ENGINE`（`0x1E94`）改为 `0x00000001`、`DEPTH_CONTROL`（`0x1D78`）改为窗口空间
  `0x00000110`、补齐 NV40_3D 属性路由（`0x1FC4..0x1FD4`）/ ZCULL（`0x1EA4..0x1EAC`）/
  `CONST_READ_LIMITS`（`0x1D64`）/ `FP_REG_CONTROL`（`0x1450 = 0xF`）与全部 16 纹理单元禁用、
  修正 `VIEWPORT_SCALE_W = 0` 与 RT 切换纹理缓存失效，并修复模式切换后 `blur_ready` 未恢复。
  `scripts/test_nv43.c` 补齐上述全部回归断言。
- **v26A454a4**：**NV43（6600LE）3D 自检 Stage 1 全零回读与 FP30 字节序/窗口空间管线修复**——
  v26A454a3 实机日志证实进桌面不再卡死且 PFIFO/PGRAPH 零中断，但 Stage 1 在 `(0,0)` 回读 `00000000`。
  根因为 `nv43_shaders.h` 在小端 x86-64 上错误地做了仅大端主机需要的 16 位半字交换，破坏全部 4 段
  FP30 微码与内联高斯权重；此外 `ENGINE`（`0x1E94`）在窗口空间直通 VP 模式下应为 `0x00000103`
  并配 `VIEWPORT_SCALE_W = 1.0f`，`FP_ACTIVE_PROGRAM`（`0x08E4`）要求 256 字节对齐（图集与
  `fp_solid`/`fp_tex`/`fp_blur`/`fp_crystal_glass` 改为 256B 对齐至 `0x000`/`0x100`/`0x200`/`0x300`）。
  本版取消小端 FP30 半字交换，并将 `FP_REG_CONTROL`（`0x00000004`）、`ATTRIB_TEX_COORD_EX`
  （`0x0000006F`）、`CONST_READ_LIMITS`（`0x01D300D4`）、`MIPMAP_ROUNDING`（`0x00100000`）、
  `DEPTH_CONTROL`（`0x00000010`）、`DMA_UNK190/1AC/1B0`（null）及绘制前顶点缓存失效
  （`0x1710`/`0x1714`/`0x1718`×3）完全对齐 Mesa NV40 实机管线，同步更新 `scripts/test_nv43.c` 断言。
- **v26A454a5**：**NV43（6600LE）3D 硬件 PGRAPH `ctxprog`、`NV40_3D` 对象布局与 FP 缓存刷新修复**——
  v26A454a4 实机日志（`testlogs/20261225-1.log`）证实 3D 命令流无报错排空，但 Stage 1 回读未渲染杂色
  `ece733ff`（期望 `ff2a6cd0`）。根因为 `nv43_init_engines()` 在 `PMC_ENABLE` 复位后未执行 NV43（`0x43`）
  硬件 `ctxprog` 同步 `USER_LOAD`，导致非 MMIO 3D 管线 RAM（`0x800001`）与 3 组顶点着色器 SRAM
  （`0x800041`）未初始化，叠加 `DEBUG_3`（`0x60DE8051` vs `0xE0DE8055`）、误写 `0x400BC4`、`0x0032E0=0`、
  `NV43_3D_INST` 误填 2D 类/DMA 字（改为 `{0x00004097,0,0,0,0}`）、发送未定义方法 `0x1FEC`/`0x1D84`、
  `nv43_3d_bind_fp()` 缺少 `TEX_CACHE_CTL` 刷新、FP30 缺少末尾 `END` 指令及 BAR1 上传缺少回读排空。
  本版映射 PRAMIN GRCTX（`0x00720000`/实例 `0x2000`）并执行完整 NV43 `ctxprog` `USER_LOAD`，修复上述
  全部缺陷并在自检 RT 预置哨兵 `0x5A5AA5A5` 与诊断日志，`scripts/test_nv43.c` 补齐 `ctxprog` 仿真断言。
- **v26A454a6**：**NV43（6600LE）3D 实机拖影与撕裂修复**——v26A454a5 实机日志
  （`testlogs/20261229-1.log`）证实 6600LE 3D 加速自检已全部通过，但存在拖影与撕裂。本版修复 5 处
  根因：禁止 Tier 2 GPU 合成激活时 `kernel/ui_compat.c` 将陈旧 CPU `backbuffer` / XOR 框覆写到
  `lfb`（NV43 Front FB 位于 VRAM `0x0`）；修正 `nvidia_wait_vblank()` 等待 VBlank 起始而非结束，
  对 `NV_CRTC_CONFIG_REG` 置位 `MMIO_START` 并清除 `HSYNC_START`，`nv43_3d_frame_present()` 改为先写
  `NV_CRTC_START_REG` 再等 `NV_PCRTC_INTR_0` 硬件 VBlank 锁存后才交换前后缓冲；硬件光标激活时抑制
  GPU 软件光标重影与鼠标移动冗余全屏重绘；销毁 `back_rt` 切回 Basic 时恢复扫描基址 `0x0`；补齐
  `surf_upload_rect` BAR1 回读排空、模糊边距 `+2` 并消除背景三倍重绘。`scripts/test_nv43.c` 补齐回归断言。
- **v26A454a7**：**NV43（6600LE）开启 3D 加速后硬件光标冻结回归修复**——修复 v26A454a6 在
  `kernel/ui_compat.c` 的 `ui_update_hardware_cursor()` 中误加 `wm_gpu_compositor_is_active()`
  早退导致进入 Tier 2 后硬件光标停止更新且软件光标被抑制的问题，恢复 6600LE 3D 模式下硬件光标平滑移动。
- **v26A454b**：**NV43 3D 加速流畅度优化 + `vplayer` 多核视频解码 `#PF` 崩溃修复**——修复
  `scheduler_compositor_entry()` 等待硬件 VBlank 后叠加整帧休眠导致的帧率减半；`nv43_3d.inc`
  缓存持久 BAR1 WC 顶点/表面映射、启用 64 位 WC 上传并用 `PCRTC_INTR_0` + VGA `0x3DA` 双信号
  有界等待 VBlank；`wm/compositor_gpu.c` 增加顶栏/标题栏叠加层签名缓存并精简 2px 边框 4-pass
  模糊切换；修复 `vplayer` + OpenH264 异步解码回写已释放栈 `dst[3]` 覆盖 `SemWait` `%r15` 导致的
  `#PF` 崩溃（`RIP=0x49e924`），并修复 `wels_decoder_thread.cpp` 信号量无锁竞态与
  `scheduler_block_on_join()` 唤醒竞态。

---

## 🌟 核心理念与技术纲领

Pixel Neko OS 是一款兼具**现代 64 位内核架构（AMD64 / x86-64 长模式）**与**经典复古桌面交互（Classic Mac OS 9 / Win 3.1 / Windows 风格）**的独立操作系统。

### 1. 引导与内核体系结构
- **Limine v8.x 双模引导**：原生支持现代 UEFI 固件与传统 Legacy BIOS (El Torito Hybrid MBR/GPT ISO)，提供 Live Desktop、Graphical Installer、Safe Mode（`nopdv=1` 跳过外部 `.pdv` 并回退安全显示模式）与 Safe Graphics 引导入口。
- **SMP 多核对称多处理（高达 128 CPU）**：支持多核 AP 启动与负载均衡、1000 Hz 每核 LAPIC 定时器、XSAVE/AVX2 扩展上下文保存、内核互斥锁（`kmutex_t`）与自旋锁，以及合成器 CPU0 隔离调度。
- **64 位长模式与特权级隔离**：建立规范的 Ring 0 内核态与 Ring 3 用户态隔离，支持 4 级分页虚拟内存（PML4）与安全 Checked HHDM 映射，并提供 Ring 3 多线程与 Futex 同步原语（`<pxe/thread.h>`）。
- **严密系统调用安全边界**：
  - 在 `SYSRET` 前严格校验用户 RIP 与用户 RSP 是否为规范地址（Canonical）且位于合法用户低半区空间（`< 0x0000800000000000`）。
  - 强制校验 CS/SS 选择子 RPL 为 3，严格限制 RFLAGS 掩码（IOPL 强制为 0、IF 强制置位、拦截 NT 任务嵌套与 VM 虚拟8086模式）。
  - 违规调用统一触发 `.bad_return` 安全路径，终止非法进程并由调度器通过 `IRETQ` 硬件安全返回。详情参阅 [`docs/SECURITY.md`](docs/SECURITY.md)。
- **Double Fault 独立 IST 虚拟栈与 NMI 防护**：为 CPU 异常提供独立虚拟栈与 Guard Page 防御，杜绝 Triple Fault 硬件重启；采用 System V ABI 高速系统调用流水线与三窗口 Paranoid NMI 安全判定。
- **双特权环原生应用体系（`*.pxe`）**：提供统一 `sdk/` 工具链（Ring 3 W^X 隔离与 System Bomb 崩溃隔离窗；Ring 0 高半区 PIE 特权运行环境），系统工具打包于 `APPS\*.pxe`。详情参阅 [`docs/executable_develop.md`](docs/executable_develop.md)。
- **自包含可加载驱动体系（`*.pdv`）**：采用 DDK 隔离的独立可重定位 ELF64 驱动模块部署于 `PDEVICE\`，按硬件 PCI/类别按需加载与去重。详情参阅 [`docs/driver_develop.md`](docs/driver_develop.md)。
- **现代中断与电源控制**：支持 LAPIC、IOAPIC、MADT ISO 中断重定向、ACPI `_PIC`/`_PRT` INTx→GSI、PCI shared IRQ 路由与 ACPI S5 软关机（参阅 [`docs/ACPI_S5.md`](docs/ACPI_S5.md)）。

### 2. 简体中文国际化、字体与拼音输入法
- **完整双语与热切换**：系统默认以简体中文启动，支持在控制面板中一键切换 **简体中文 / English** 并持久化保存至 `.pse`，开机加载画面、桌面、顶部状态栏、全部内置应用与游戏均可实时同步切换。
- **UTF-8 内核与点阵字库引擎**：内置内存常驻的 `system/FONT_CJK.FNT` 字库，支持 `8×16` ASCII + `12×12` 中日韩点阵字模混排（`5×7` 小字体行自动基线居中对齐），提供按像素宽度度量与完整 UTF-8 字符边界截断工具。
- **ClearType TrueType 字体引擎**：基于裁剪版 FreeType 2（FTL 许可、纯整数定点实现，内核与 Ring 3 `libpxe` 共享）提供灰度与 LCD 亚像素 ClearType 渲染；系统内置 Noto Sans / Noto Sans SC / Noto Sans Mono（Regular + Bold，OFL 1.1）TrueType 字体，供 Neko 主题顶栏、标题栏（13px Bold + 柔和光晕）、菜单与控件使用；Classic 主题与低分辨率场景仍使用点阵字库。
- **内置拼音输入法（IME）**：
  - 词库 `system/IME.PNY` 基于 Rime 朙月拼音与八股文模型预先编译并常驻物理内存，支持全拼、简拼、词组与整句联想、候选翻页及中文标点输入。
  - 支持与 Windows 7 一致的 **`Ctrl+Shift`** 快捷键切换中/英文输入状态，顶部状态栏实时显示 `[中]` / `[EN]` 指示器并支持点击切换。

### 3. 图形显示、开机画面与桌面环境
- **开机画面与双语加载**：纯黑背景 Windows XP 风格四色徽标与三段式微光流动进度条，随后进入支持简体中文/英文的内核与扩展初始化加载界面。
- **EDID 解析与动态分辨率/色深切换**：
  - 启动时优先解析 UEFI GOP / Legacy VBE 获取的 EDID 1.3/1.4 时序（含 Established/Standard/DTD 与常见 CEA-861 模式），EDID 缺失时回退固件模式表。
  - 由已加载显卡 `.pdv` 动态枚举分辨率与 `8/16/24/32-bit` 色深，结合快速 Write-Combining SSE2/AVX2 合成器（`fb_blit_wc`）与三缓冲 `SHM` 共享窗口画布槽实现无撕裂流畅刷新：
    - **NVIDIA**：支持 NV43 (GeForce 6600 LE `10DE:0142`)、G72/G73 与 GeForce GTX 1060 3GB (`10DE:1C02`, GP106 Pascal)，支持运行时两级 VPLL/PCRTC/RAMDAC 无重启模式切换、同步极性配置与 EDID 刷新率范围校验（防止超出显示器支持范围）。NV43 额外提供 NV40 3D 引擎的 DWM 硬件合成后端（预汇编 FP30 着色器 + 4-Pass 实时高斯模糊 + VBlank 翻页），离屏自检全部通过才开放 Tier 2 Neko Crystal。
    - **ATI Mach64 / 3D Rage II+DVD**：支持内部 PLL、CRTC、`32-qword` Display FIFO 水位线校准与晶振自动标定，按 2MB/4MB 真实显存过滤并运行时切换模式。
    - **VMware SVGA II / SVGA 3D**：支持完整虚拟模式列表、2D 加速与 Screen Target (`STDU`)；严格区分纯 2D 的 `VMware SVGA II` 与 3D 加速的 `VMware SVGA 3D`（兼容 Legacy SVGA3D 与 GBObjects 双后端，预汇编 DX9 SM2.0 着色器 + 4-Pass 实时模糊 + Fence 同步呈现）。离屏 5 阶段自检全部通过才升级名称并开放 DWM 实时模糊能力；3D 不可用、自检失败或运行中 FIFO 超时时安全回退为 `VMware SVGA II (3D Fallback)` 并热降级至 Neko Basic。
    - 通用 LFB / 回退路径提供安全兼容模式，需重启切换时先弹出确认框。
- **持久化 Windows 风格桌面（`Desktop\`）**：
  - 桌面直接映射系统盘 `Desktop\` 目录中的 `*.pnk` 快捷方式（自动隐藏后缀并绘制右下角快捷箭头），图标坐标由 `.desktop-layout` 持久化保存，支持自动对齐布局与自由拖拽；`文件管理` 与 `关于本机` 等系统关键快捷方式及 `APPS\`、`PDEVICE\`、`boot\`、`system\` 目录受保护禁止删除或重命名。Live 模式使用只读桌面，不读写本地系统盘。
  - 默认壁纸为 **Neko Aurora**（`system/wallpapers/neko_aurora.png`，1920×1200，粉蓝丝绸极光与晶体折射光点）；壁纸支持填充、自适应、拉伸、平铺与置中（1:1 原始像素）模式，并支持纯色背景（默认灰 `#A8A8A8`）与一键恢复默认壁纸；旧起点阵桌面图案已移除（`pxe_desktop_set_pattern()` 保留为 ABI 兼容空操作）。
  - 顶部状态栏提供日期/秒钟独立开关、输入法状态指示，以及 Windows XP 风格音量弹出面板（支持滑块拖拽、独立静音按钮与滚轮 5% 步进调节）。
  - 全局支持 **`Ctrl+Shift+Esc`** 快捷键呼出或聚焦任务管理器，支持 **`Alt+Tab` / `Alt+Shift+Tab`** 窗口切换弹出面板；鼠标滚轮全面统一为 Windows 方向（`PXE_EV_MOUSE_WHEEL`）。

### 4. 内置应用程序与游戏生态
- **系统应用（`APPS\*.pxe`）**：
  - `files`（文件管理器）：支持多盘符浏览、长文件名、文件夹递归复制、复制/剪切/粘贴/重命名/新建文件夹/删除/属性查看、右键一键打开 CMD 或发送到桌面、磁盘弹出，以及基于 `system\assoc.ini` 与 `pxe_resource_t.ext_assoc` 的动态文件关联和右键“打开方式...”自定义默认程序；与桌面双向共享剪贴板及实时同步，支持独立桌面壳生命周期。
  - `cmd`（命令提示符）：Ring 3 终端与批处理解释器，支持可调窗口尺寸与 500 行回滚缓冲、CJK 等宽双字宽显示、ANSI 16 色、管道 `|` / 重定向 `>` / `>>` / 环境变量、`*.pat` 批处理脚本（`.pat` 关联至 `cmd.pxe`）以及核内只读 `\PROC\` 虚拟文件系统查询。
  - `notepad`（记事本）：完整接入 UTF-8 与拼音输入法（`PXE_KEY_UTF8`），支持中文编辑与滚轮浏览。
  - `cpanel`（控制面板）：新增 **「个性化」页**——主题卡片列表与 96×60 实时缩略图、桌面背景（图片壁纸/纯色预设/RGB）、视觉效果层级、玻璃颜色与透明度、字体平滑、系统声音方案与试听，以及保存/另存为/删除/恢复默认；未保存修改拦截关闭/切页/切主题。同时保留分辨率/色深/刷新率、顶栏时钟、系统音量、界面语言以及 **窗口拖动 / 窗口缩放预览开关**（显示窗口内容 / 仅显示边框）；在文件管理器中双击 `.pth` 主题文件即可直接应用。
  - `player`（媒体播放器）：支持 WAV、FLAC 与 MP3 解码播放与播放列表控制。
  - `vplayer`（视频播放器，Ring 3 SMP）：集成 OpenH264、minimp4 与 0BSD 的 miniaac，支持最高 1080p60 MP4/H.264、单声道或双声道 AAC-LC 与低延迟音画同步。HE-AAC 和多声道 AAC 不在此版本支持范围内。
  - `browser`（Neko Browse v3，Ring 3）：Lexbor DOM + litehtml 布局/绘制 + QuickJS-NG + libcurl/nghttp2/Mbed TLS 的现代浏览器；支持 HTTPS、HTTP/2、现代 CSS、JavaScript/Web API、Cookie/缓存/本地存储与多标签页，详见 [浏览器说明](docs/BROWSER.md)。
  - `viewer`（图片查看器）、`calc`（计算器）、`clock`（数字时钟）、`about`（关于本机）：显示系统版本/CPU/内存与作者 `Virtual_Desktop`（MIT 许可证），底部左侧提供「鸣谢…」/ `Credits...` 二级鸣谢页面（系统与工具链、内置游戏与早期网络贡献、第三方开源组件）。
  - `cpuz`（Pixel CPU Detect，Ring 0）：基于裁剪版 libcpuid 0.8.2 的处理器、缓存、PCI 拓扑、内存、显卡检测工具，支持将完整诊断报告导出为 `*.TXT`。
  - `sysinfo`（系统信息，Ring 0）：查看系统资源、PCI/USB 设备及已加载 `.pdv` 驱动，支持手动加载与重扫 `PDEVICE\`。
  - `taskmgr`（任务管理器，Ring 0）：实时监控并管理运行进程、内存及多核 CPU 性能曲线（Performance 标签页），支持终止系统核心进程的风险警告确认（终止 `idle` 将触发蓝屏停机）。
  - `install`（图形化离线安装器，Ring 0）：仅在安装引导模式下运行，支持全新安装或保留文件系统的升级安装。
- **内置游戏（`GAME\*.pxe`）**：
  - 全部 7 款游戏均支持简体中文/英文实时切换：`puzzle`（数字推盘）、`solitaire`（纸牌接龙）、`gomoku`（五子棋）、`aerochess`（飞行棋）、`2048`（2048 数字方块）、`minesweeper`（扫雷，含难度与音效设置）、`othello`（黑白棋）。

### 5. 全栈 USB 架构与外设输入
- **全速域控制器支持**：覆盖 USB 1.1 (UHCI/OHCI)、USB 2.0 (EHCI)、USB 3.0 (xHCI)。
- **现代芯片组与实体机适配**：针对 Intel 600 系列（如 H610）等现代主板实施根集线器端口强制复位、xHCI ERST Change 位正确维护、USB Hub 复位与 `HUB_PORT_ENABLE` 验证及 USB BOT 短传输/残留字节容错；同时保留 PS/2 键鼠（含 IntelliMouse 滚轮）硬件兜底。详情参阅 [`docs/USB.md`](docs/USB.md)。

### 6. 统一 64 位音频引擎与抗卡顿流调度
- **多硬件驱动支持（`PDV_CLASS_AUDIO`）**：原生 `.pdv` 驱动支持 Intel High Definition Audio (HDAudio Azalia)、AC'97 2.3、Ensoniq AudioPCI / Creative Sound Blaster PCI (ES1371 / `ct4810`，支持 PCI IRQ 9 中断续传双半区 DMA)、C-Media CMI8738 及 PC Speaker；音频随播放进程退出或终止自动释放停止。
- **多格式解码与低延迟缓冲**：支持 WAV (PCM 8/16/24-bit 智能降采样)、FLAC 无损及 MP3 (minimp3 16 字节栈/内存对齐)；采用 256 KiB PCM 环形缓冲队列、预填充双 DMA 半缓冲、低延迟音频流（`audio_stream_open`）与微秒级主时钟音画同步机制。详情参阅 [`docs/AUDIO.md`](docs/AUDIO.md)。

### 7. 存储堆栈与用户数据安全防线
- **未初始化磁盘保护机制**：面对全新或未分区的硬盘，内核严禁静默自动分区与格式化，通过窗口管理器交互式弹窗向用户请求显式授权，防止误抹除数据。
- **批量 I/O、预读与多核并发安全**：支持批量存储 I/O、VFS 256–512 KiB 顺序预读加速及 SMP 存储/VFS 并发锁保护。
- **多文件系统与软盘驱动**：全面支持 MBR/GPT、FAT12/16/32（UTF-8 VFAT 长文件名）、exFAT（UTF-16LE 长文件名）、ISO9660/Joliet（512/2048 字节扇区转换）与 8237 DMA 软盘驱动器（A:/B: 换盘与弹出检测）。详情参阅 [`docs/STORAGE.md`](docs/STORAGE.md)。

### 8. 三层渐进主题体系、统一个性化与系统声音（v26A450a）
- **三层渐进渲染管线**：
  - **Tier 0 — Classic（保底基线）**：保留 Mac Platinum 经典外观（20px 菜单栏 + 19px 条纹标题栏 + 点阵字体），用于 8bpp、安全模式、安装器模式与回归对照；无壁纸时为纯色灰背景。
  - **Tier 1 — Neko Basic（系统默认）**：24px 透明顶栏 + 23px 透明玻璃窗口标题栏（顶部 5px 抗锯齿圆角、玻璃珠按钮、ClearType 标题 + 柔和光晕）+ Windows 8 式扁平透明玻璃（真实透出下层窗口、壁纸区域采样离线模糊缓存）+ 柔和投影；纯 CPU 合成，不依赖 GPU 3D，支持 16/32bpp。
- **Tier 2 — Neko Crystal（GPU 实时模糊）**：布局、度量、命中区与 Neko Basic 完全一致，仅将玻璃背板升级为 GPU 实时 4-Pass 可分离高斯模糊 + 主题着色 + 竖向晶体高光 + 圆角遮罩，采用 VRAM 双缓冲 + VBlank/Fence 无撕裂呈现；支持 **NV43（GeForce 6600LE）** 与 **VMware SVGA 3D**。当 GPU 不支持、3D 自检未通过或运行中发生故障时，自动热降级为 Neko Basic（保留 Crystal 偏好并弹出顶部通知条，当帧回落不黑屏），更换受支持显卡后自动启用。v26A452b/c/d 补齐了 Tier 2 下的软件光标（GPU 最后覆盖层）、顶栏 Neko 彩虹 Logo 与 Neko Basic 同款的有线/无线/音量图标、GPU 音量面板、GPU 关机提示，以及 GPU 绘制的拖动 / 缩放虚线边框。
- **窗口拖动 / 缩放预览开关**：控制面板 → 常规页提供“窗口拖动”与“窗口缩放”两组并列开关，可分别选择 **显示窗口内容（实时预览）** 或 **仅显示边框（Crystal 下由 GPU 覆盖层绘制黑白相间虚线）**；设置持久化到 `SYSTEM.PSE`，并通过 `pxe_set_drag_full_window()` / `pxe_set_resize_full_window()` 与 `pxe_basic_sysinfo_t.theme_pad[0]` 位掩码（`PXE_THEME_PAD_*`）对应用开放。
- **统一主题体系（`.pth`）**：主题为 UTF-8 INI 文本（`format=1`），统一描述视觉效果层级（`classic` / `basic` / `crystal`）、玻璃颜色与不透明度、桌面背景（壁纸路径/模式或纯色）、字体平滑（`bitmap` / `grayscale` / `cleartype_rgb` / `cleartype_bgr`）以及系统声音方案（`wav` / `beeper` / `silent`、开/关机音路径与音量）。`system/themes/` 为唯一主题目录并自动扫描 `*.pth`（≤ 16 KiB，最多 64 个）；内置 `Neko Crystal.pth`、`Neko Basic.pth`、`Classic.pth` 三个只读主题（`builtin=1`，`author=Virtual_Desktop`），误删可在可写系统盘自动恢复；LiveCD / ISO9660 / 安装器等只读介质直接读取内置副本并禁用保存类操作，不产生写盘报错。`PIXEL.pse` v3 持久化已提交主题快照与主题文件路径，兼容读取 v1/v2 旧配置并生成迁移主题；预览会话永不写盘，进程被强制结束时由内核自动还原。
- **系统开关机声音**：默认使用纯代码合成的 WAV 音效（`scripts/gen_system_sounds.py`，标准库加法合成 + 包络整形 + 立体声混响，无第三方音频素材）：`system/sounds/startup.wav`（约 3 秒上行大九和弦与玻璃铃音泛音，进入桌面首帧后由后台低优先级工作线程播放）与 `system/sounds/shutdown.wav`（约 2 秒下行终止和弦）。关机/重启时在 `g_shutting_down` 并发隔离下先刷新磁盘，再从内存预载 PCM 播放关机音（≤ 6 秒硬超时，落盘后不再访问磁盘；兼容 8/16/24/32-bit PCM 与浮点 WAV、单声道/立体声及非 44.1/48 kHz 采样率归一化）。无音频硬件或解码失败时自动回退蜂鸣器；蜂鸣器与静音方案仍可在主题中手动选择。
- **Ring 3 控件现代化**：Neko 主题下 `libpxe` 按钮、面板/凹凸框与滚动条采用 4px 圆角、浅灰细边、柔和渐变与 ClearType 文本；PAL8 画布与 Classic 主题保持原经典 Platinum 外观。
- **窗口与按钮动画**：Neko Basic / Crystal 下窗口打开/关闭带约 100–150 ms 的柔和过渡，标题栏玻璃珠按钮悬停按 3–4 帧做纯整数透明度平滑渐变（Classic / 安全模式 / 安装器跳过，不影响输入响应）。
- **署名与鸣谢清理**：全项目以 MIT 协议发布（`Copyright (c) 2026 Virtual_Desktop`）；系统启动画面、终端横幅与「关于本机」仅显示 `Virtual_Desktop` 与 MIT 声明，不再出现旧版权署名；「关于本机」二级「鸣谢…」页面与 [`docs/CREDITS.md`](docs/CREDITS.md) 收录内置游戏及早期网络栈部分初始代码贡献者 `Tairitsu_tty` / [TairitsuTeK](https://github.com/TairitsuTeK) 与第三方开源致谢。

---

## 🛠️ 构建与测试

### 本地编译（Linux / Docker / WSL2）
```bash
# 依赖工具：gcc, nasm, xorriso, mtools, python3
make iso
```

### QEMU 启动测试
- **UEFI 模式**:
```bash
qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -cdrom pixel-neko-os_26A454b.iso -m 512M -serial stdio
```
- **Legacy BIOS 模式**:
```bash
qemu-system-x86_64 -cdrom pixel-neko-os_26A454b.iso -m 512M -serial stdio -boot d
```

### 自动化冒烟测试
`scripts/qemu_smoke_test.sh` 执行桌面引导、多控制器热插拔与安装器全流程测试：

```bash
bash scripts/qemu_smoke_test.sh pixel-neko-os_26A454b.iso
```

图形化安装器、离线载荷与独立启动流程详见 [`docs/P6_INSTALLER.md`](docs/P6_INSTALLER.md)。

---

## 📚 详细文档索引
- [PDV 显卡 / 声卡 / 网卡硬件驱动开发指南 (`*.pdv`)](docs/driver_develop.md)（含 GPU DWM 合成后端 `pdv_dwm_ops_t` 契约）
- [PXE 原生可执行程序开发指南 (`*.pxe`)](docs/executable_develop.md)（v26A454b：SDK v1.1、兼容性 / 升级说明与 API 速查）
- [网络与 Wi-Fi 说明（v26A454b）](docs/NETWORK.md)
- [Neko Browse v3 浏览器说明](docs/BROWSER.md)
- [USB 子系统规范与芯片组兼容矩阵](docs/USB.md)
- [统一音频引擎与解码流设计](docs/AUDIO.md)
- [系统调用安全边界与特权隔离](docs/SECURITY.md)
- [存储驱动模型与未初始化磁盘策略](docs/STORAGE.md)
- [P6 离线安装器与独立引导](docs/P6_INSTALLER.md)
- [持久化桌面、快捷方式与 Live 只读规则](docs/DESKTOP.md)
- [ACPI S5 软关机说明](docs/ACPI_S5.md)
- 历史发布：[GitHub Releases](https://github.com/harry33333333/pixel-neko-os/releases)
- [鸣谢与贡献者（Credits）](docs/CREDITS.md)
- [第三方开源许可证与版权记录（Third-Party Notices）](docs/THIRD_PARTY_NOTICES.md)

---

## 📜 许可证与作者

- **作者**：Virtual_Desktop
- **许可证**：[MIT License](LICENSE)（Copyright (c) 2026 Virtual_Desktop）
- **鸣谢与贡献者**：详情参阅 [CREDITS.md](docs/CREDITS.md)（也可在系统内通过「关于本机 → 鸣谢…」查看）
- **第三方开源组件、词库与驱动清单**：详情参阅 [THIRD_PARTY_NOTICES.md](docs/THIRD_PARTY_NOTICES.md)（置于 `docs/` 并使用 `NOTICES` 命名，避免 GitHub 将其误判为第二个项目许可证）

---

## Contributors

- Virtual_Desktop — 作者（内核、桌面环境、SDK 与 PXE 工具链）
- [TairitsuTeK](https://github.com/TairitsuTeK) — 内置游戏及早期网络栈部分初始代码
