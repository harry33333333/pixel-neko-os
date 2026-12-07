## Pixel Neko OS v26A355e · Snow Neko

本次预发行版针对 ASUS P5KPL-AM SE（Intel G31 + ICH7）等实机的 PS/2 鼠标时钟卡死与 USB 断电挂起问题进行深入修复：
1. **PS/2 初始化与中断风暴防护**：
   - 将 `usb_init()` 移至 `ps2_input_init()` 之前执行，避免 AMI BIOS SMM 退出 USB Legacy 仿真时重置 8042 控制器状态。
   - `apic_init()` 启动阶段保持 IOAPIC GSI 1/12 屏蔽，待 `ps2_driver_probe()` 完成 `mouse_init()`、清空缓冲区并注册中断处理函数后再解除屏蔽。
   - IRQ12 中断风暴熔断时同步清除 8042 Command Byte Bit 1（Aux IRQ12 Enable）、清空缓冲区并重置包索引；连续首字节同步错位时自动回退至标准 3 字节 PS/2 模式。
2. **USB UHCI/EHCI 保活与伴生端口修复**：
   - `ehci_poll()` 不再向已移交给伴生控制器的端口（`EHCI_PORT_OWNER`）写入 `PORTSC`，且写操作强制保留 `EHCI_PORT_POWER`。
   - UHCI `USBCMD` 补全 `UHCI_CMD_CF`（`0x00C1`），`uhci_rebuild()` 与槽位释放热更新调度链表而不再停机 `uhci_stop()`，避免低速设备超过 3 ms 无 Keep-Alive 进入挂起断电。
   - `uhci_poll()` 为已识别端口增加 `UHCI_PORT_SUSPEND` 20ms Resume 唤醒与意外 `PE=0` 重使能/重枚举恢复及限频诊断日志。

发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件和源码快照。
