## Pixel Neko OS v26A355b · Snow Neko

本次预发行版仅针对 GeForce 6600 LE（NV43，PCI ID `10DE:0142`）的显示异常更新 `nvg7x` 驱动。沿用固件显示模式时初始化颜色查找表；切换显示模式时使用 NV43 的扫描 FIFO 参数，并按所选色深初始化颜色输出。GeForce 7300 GT 的驱动路径不变。

发布资产包括 BIOS/UEFI 混合 ISO、SHA-256 校验文件和源码快照。GitHub Actions 的 QEMU 测试不模拟 NV43；请在实体机上对比启动桌面和 16/32 位色深切换后的颜色与画面稳定性。
