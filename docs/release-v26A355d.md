## Pixel Neko OS v26A355d · Snow Neko

本次预发行版针对 ASUS P5KPL-AM SE（Intel G31 + ICH7）等主板的 USB 与 PS/2 鼠标问题进行修复：
1. 修复 `usb_map_mmio` 丢弃物理地址页内偏移（如 ICH7 EHCI BAR0 `0xf7ffbc00` 的 `0xC00` 偏移）导致 EHCI 初始化失败的问题。
2. 在 `uhci_poll` 中持续确保 UHCI 处于运行状态（`UHCI_CMD_RUN`），避免控制器停止发送帧保活信号导致低速 USB 鼠标进入挂起断电。
3. 为 PS/2 IRQ12 增加中断风暴保护：若单 tick 内 IRQ12 异常高频触发，自动屏蔽 IOAPIC GSI 12 并回退至 `ps2_poll()` 桌面轮询模式，避免卡死时钟。

发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件和源码快照。
