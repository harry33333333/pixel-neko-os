## Pixel Neko OS v26A451c — Snow Neko（SVGA3D 协议、Core 2 开机 #UD、FAT32 大文件读取、浏览器 #PF、文件对话框与 CPU 检测修复）

**版本**：`26A451c`（Darwin 26A451c · Codename Snow Neko）  
**发布通道**：GitHub Pre-release（beta）  
**适用平台**：x86-64（UEFI 与传统 Legacy BIOS 双模引导，Live Desktop / Graphical Installer / Safe Mode / Safe Graphics）

本版本集中修复 v26A451b 实机与虚拟机回归测试中暴露的 6 个缺陷：VMware SVGA3D 的 GBObjects 协议与顶点缓冲缺陷、Core 2 Quad Q9450 真机开机 `#UD` 与早期无日志、硬盘（FAT32）模式启动 `browser.pxe` 立即 `#UD`、浏览器点击链接 `#PF`（`CR2=0x1f5b`）、“浏览”文件窗口闪退、以及 CPU 检测把 13/14 代 Raptor Lake 工程样品误判为 Core 2 Quad。所有修复均为根因修复，**未放宽任何自检阈值或测试断言，也未以 try/catch 之类的方式掩盖故障**，并同步补充了对应的主机回归测试。

---

### 一、VMware SVGA3D GBObjects 协议修复（解决 `stage1 pixel mismatch` 回退 2D）

现场日志中 `[SVGA3D] stage1 sample px` 的 4 个采样点全部回读为 clear 色 `0xff102030`，随后 `self-test stage failed: stage1 pixel mismatch` 并回退到 `VMware SVGA II (2D intact)`。由此可判定 OTable / MOB / GB 表面 / GB 上下文 / READBACK + FENCE 读回链路都是通的（颜色确实从 GPU 刷回），只有 `DRAW_PRIMITIVES` 没有落下任何像素。逐条对照 VMware SVGA3D 命令号、body 字节数与状态机后，共定位 4 个真实缺陷 + 1 项合规补齐（改动集中在 `drivers/pdv/vmwgfx/svga3d.inc`，`vmwgfx.c` 未改动）：

- **GB(MOB) 上下文误用 legacy 光栅器常量命令**：GBObjects 上下文只认 `SVGA_3D_CMD_SET_GB_SHADERCONSTS_INLINE`（命令号 **1130**），而驱动此前下发的是 legacy `SVGA_3D_CMD_SET_SHADER_CONST`（**1062**，两者 body 布局完全相同）→ 设备直接忽略 → VS 的 `c0..c3` 全为 0 → `dp4 oPos.{x,y,z,w}, v0, c0..c3` 得 `(0,0,0,0)`，四个顶点全部退化，三角形不被光栅化，画面只剩 clear 色，与现场 4 点全哨兵色完全吻合。现 `svga3d_emit_set_const()` 在 GB 模式下发 1130，legacy 路径仍发 1062。
- **`SVGA3D_CMD_SETSCISSORRECT` 命令号写错**：原代码发送的 `1056` 实际是 `SVGA_3D_CMD_SETCLIPPLANE`（且 body 少 4 字节）。现按规范改为 `SVGA_3D_CMD_SETSCISSORRECT` = **1064**（20 字节 body：`cid` + `SVGA3dRect`）。
- **GB 顶点缓冲只有单个 192 字节槽，异步 FIFO 下每帧 quad 互相覆盖**：guest 提交 draw N 后立即为 draw N+1 重写同一段 MOB，设备执行 draw N 时读到的是最后一次写入的顶点（同一帧内所有 quad 都会按最后一个 quad 的几何/UV/颜色绘制，且同步执行的模拟器测不出来）。现升级为 **128 槽环形缓冲**（`SVGA3D_BUFFER` 表面 24576 字节 = 128×192 B，6 页 MOB、PT64_1），`DRAW_PRIMITIVES` 的 4 个 vertex decl 用 `array.offset = vb_off + {0,16,32,40}` 指向本槽，绕回前先 `svga3d_emit_fence_wait()` 排空；新增 `g_s3d_inflight` 位图保护正在被 GPU 引用的纹理 / RT / 已上传表面在 fence 之前不被 guest 覆写（上传前先 drain），`READBACK_GB_IMAGE` 之后补一条同区域 `UPDATE_GB_IMAGE` 满足 readback / update 配对规则。
- **更正 v26A451b 说明中的“D3D9 半像素偏移”**：v26A451b 发布说明里提到的“在正交顶点常量中应用 D3D9 半像素中心偏移”被写成 `-(w+1)/w` / `+(h+1)/h`，等价于把每个 quad 整体向左上平移 1 像素（右下 1 列 / 1 行永远画不到）。本驱动顶点给的是整数像素边界，正确映射是 `ndc_x = 2x/w - 1`、`ndc_y = 1 - 2y/h`，本次已改为该映射 —— **v26A451b 发布说明中“D3D9 半像素偏移”的描述由本条取代**。
- **legacy DMA suffix 补齐**：`SVGA_3D_CMD_SURFACE_DMA` 补上与 vmwgfx / Mesa 一致的尾随 `SVGA3dCmdSurfaceDMASuffix`（`suffixSize=12`、`maximumOffset = (h-1)*pitch + row_bytes`（相对 guestPtr base，BUFFER 表面末行按字节宽度计）、`flags=0`；body 64 → 76 字节 / 21 words）；`SVGA3D_BUFFER` 表面的 width 上限放宽到 64 KiB；STDU present 改用绑定表面自身的宽高。
- **现场 DMA 日志排查结论**：`0x1a63000` 处先后出现的 16 KB / 4 KB 两次分配**不是泄露也不是重叠** —— 16 KB 是 `svga3d_mask_init()` 的 64×64 圆角掩码图集临时像素缓冲（上传后立即 `dma_free`），随后自检 pattern（4 KB）复用了同一页，设备从不引用该临时缓冲（数据已拷入图集表面自己的 MOB）。
- **自检判据未放宽**：5 个自检阶段的阈值 / 判据与 2D 安全回退路径与 v26A451b 逐字一致；`scripts/test_svga3d.c` 升级为严格的真机语义模型（GB 设备忽略 1062 并计数、按 VS 常量 + viewport 真实执行 `dp4` 变换、VB/GB 上传 clobber 检测、逐条 3D 命令 id / body 长度校验、scissor rect / cid 校验、环形缓冲绕回必须 fence），并新增 `test_svga3d_protocol_ids`、`test_pixel_exact_transform`、`test_gb_vb_ring_wrap` 用例。

---

### 二、Core 2 Quad Q9450 真机开机 `#UD` 与早期无日志修复

现场：Core 2 Quad Q9450（G41 P5QPL-AM）一开机即崩溃弹窗 `#UD: Invalid / Undefined Opcode`，且 `E:\log` 下没有任何日志。

- **根因**：`kernel/core/random.c` 的 `read_tscp()` 无条件内联 `RDTSCP`，被 `random_init()`（kmain 步骤 11b）与 `hash_key()` 直接调用；Q9450（45 nm Yorkfield）没有 `CPUID.80000001H:EDX[27]`（RDTSCP 自 Nehalem 才有）→ 开机即 `#UD`。时间线与“无日志”完全吻合：帧缓冲初始化（步骤 10）已完成所以能画出 Mac 炸弹弹窗，而 `log_disk_init()` 在步骤 18，因此磁盘日志必然为空。
- **同类隐患一并清理**：`random_fill_locked()` 原先只要 CPU 有 RDRAND 就会调用 `rdseed64()`，在有 RDRAND 而无 RDSEED 的 CPU（如 Ivy Bridge）上同样会 `#UD`；现 `g_has_rdseed` 独立门控。
- **修复**：
  - `include/cpu.h` / `arch/x86_64/cpu.c`：新增 `has_rdtscp` / `has_rdrand` / `has_rdseed` 探测，并在 `[CPU] Features:` 日志中输出这三项；
  - `kernel/core/random.c`：`read_tscp()` 仅在 `has_rdtscp` 时执行 RDTSCP，否则回退 `lfence; rdtsc`；RDRAND / RDSEED 分别按探测结果门控；
  - **`CS: 0x0000` 的原因**：不是异常 stub 压栈或 trap frame 偏移问题 —— 核对 `interrupts.asm` 压栈顺序与 `trap_frame_t`（含 stub `[rsp+18*8]` 即 CS）完全一致；真实原因是 panic 弹窗对 `hex64_to_str()` 生成的 18 字符（`"0x"` + 16 hex）只取前 6 字符，`CS=0x0008` 被截成了 `0x0000`（Err 同理）。现改为按低 4 / 8 位格式化，弹窗显示 `CS: 0x0008` 并新增 `OP @RIP:` 指令字节行；
  - **早期崩溃日志补齐**：新增 `log_dump_recent()`（panic 前先快照再经串口重放最后 16 行启动日志，避免环形缓冲自覆盖）；panic 串口 dump 扩充为完整 GPR（R8–R15）、RFLAGS/SS/CR0/CR2/CR3/CR4、RIP 处 16 字节指令（经内核 PML4 + 虚实转换逐页校验后安全读取）、24 字故障栈扫描（标注落在内核镜像内的返回地址）；所有读取都带映射保护，不会在早期 panic 时引发二次异常。
- **现场 RIP `0xFFFFFFFF80006BE4` 的说明**：仓库现有 v26A451b `kernel.elf` 中该偏移落在 `kmutex_unlock` 的 `lock xaddl`（Core 2 合法），同文件 `rdtscp` 位于 `0x6d1d / 0x6f05 / 0x6f79`（`random.c`）；真机镜像的链接布局比本地构建早约 `0x139` 字节。早期启动路径上唯一在 Core 2 上非法的指令就是 `random.c` 的 RDTSCP，且崩溃时机（帧缓冲之后、磁盘日志之前）与所在模块一致。
- **指令集（ISA）审计**：内核 `-march=core2 -mgeneral-regs-only`、PDV 同款，用户态 / PXE SDK / libc / libcxx / mimalloc / browser 全部 `-march=core2`；全仓不存在 `-march=native` / `-mavx*` / `-mpopcnt` / `-msse4*` / `-mbmi*` / `-mlzcnt` / `-mrdrnd`。RDRAND / RDSEED / XSAVE / XGETBV 均按 CPUID 门控（Core 2 走 `FXSAVE64/FXRSTOR64` 路径），x2APIC 仅在 `IA32_APIC_BASE.bit10` 已置位时启用，CPUID 叶 `0x07 / 0x0B / 0x0D / 0x15 / 0x16` 均按 `max_basic_leaf` 门控；PAT / EFER / STAR / LSTAR / FMASK / GS_BASE 等 MSR 均为 Core 2 合法。**Makefile 的 ISA 编译选项无需改动。**

---

### 三、硬盘模式启动 `E:\APPS\browser.pxe` 立即 `#UD`（Live 模式正常）

现场（同一 VM）：硬盘模式从 `E:\APPS\browser.pxe` 启动后 `[TRAP] #UD RIP=0x8e44e0 RSP=0x7fffffefff78`；Live 模式从 `D:\APPS\browser.pxe` 启动同一文件正常；`about.pxe`、`cpanel.pxe` 从 `E:` 启动也正常。

- **根因：FAT32 驱动 `fat_read()` / `fat_seek()` 的簇边界推进缺陷，导致 >256 KB 大文件随机读整体错位。**
  - `fat_read()` 的簇链推进是“惰性”的：读到簇末退出时留下 `cluster_offset == bytes_per_cluster`，而 `current_cluster` 仍指向刚读完的那个簇；
  - `fat_seek()` 的向前优化用 `cur_cluster_idx = current_offset / bytes_per_cluster` 与 `current_cluster` 配对，句柄正好停在簇边界时 `current_cluster` 比真实位置落后 1 个簇，`steps = target_idx - cur_idx` 就会落到 `C(target_idx-1)`（早一个簇）；
  - PXE 加载器（`kernel/process/pxe.c`）是随机访问模式：读 ehdr → 每段先读 phdr（小偏移，触发回退 seek）→ 再按 64 KB 块从大偏移读段数据；`vfs_stream_read_locked()` 的 256 KB 预读窗口在 FAT + 硬盘上正好是簇大小整数倍，窗口末尾句柄必然落在簇边界，于是之后每一次“向前 seek”都固定少 1 个簇，误差按 256 KB 窗口累积。
- **后果与现场逐项对上**：CRC32 校验是顺序读（无 seek）所以通过 —— E: 落盘文件本身完好、安装器写入无损坏；但 ELF 装载时**代码段 / RW 段内容被整体错位替换**，而重定位表经“向后 seek”（从 first_cluster 完整走链）读取仍然正确，于是 `__init_array[0]` 被正确定成 `0x8e0240`，`_start` 第一条 `call *%rax` 跳进被错位替换的垃圾代码很快 `#UD`（`RSP = 初始 RSP - 8` 正好对应那次 `call` 只压栈 8 字节）。`browser.pxe` 8.3 MB、段大，必然触发；`about/notepad/sysinfo/vplayer` 在模型下 0 次错位，`cpanel` 仅 1 次且落在启动未执行的代码段尾部，所以能启动；ISO9660 的 `iso_read_extent` 完全按 offset 无状态读，所以 `D:` 永远正确。
- **证据（以真实 `browser.pxe` 跑同一访问序列建模）**：修复前 256 KB 预读下 18 次错位（64 KB 回退路径 75 次），在 4 KB 簇 + 64 KB 预读 与 8 KB 簇 + 128 KB 预读组合下，运行时 `0x8e44e0` 处字节恰为 `FF FF`（非法操作码，与现场 `#UD` 完全吻合），VA `0x8e0240` 变成 `49 f7 d0 …`；修复后所有簇大小（512 B / 1 K / 2 K / 4 K / 8 K / 16 K）× 预读窗口（64 K / 128 K / 256 K / 512 K）组合 0 次错位，VA `0x8e0240` 恢复 `55 48 89 e5 67 e8 36 a4 03 00 5d e9`、VA `0x8e44e0` 恢复 `86 80 00 00 00 7f 89 4c`；随机 seek / read 压测 17,046 次操作：修复前 41 次读错 → 修复后 0 次。
- **修复**：`fs/fat.c` —— `fat_read()` 结束时补齐未决的簇推进，`fat_seek()` 向前优化修正簇边界滞后，保证不变量 `current_cluster == cluster(current_offset / bytes_per_cluster)`；`fs/exfat.c` 同源缺陷（`exfat_read()` / `exfat_seek()`）一并修复。
- **已排除项**：`fat_read` 单次 `block_read` ≤ 64 扇区（32 KB）、AHCI 单 PRDT 项 ≤ 256 KB 连续 DMA、ATA PIO 每批 ≤ 128 扇区且 >0x0FFFFFFF 自动切 LBA48、安装器 64 KB 分块写入 + 尺寸校验且 E: 文件 CRC32 通过 —— 问题不在 AHCI / ATA / 安装器 / 落盘。

---

### 四、浏览器在百度页面点击链接 `#PF`（`CR2=0x1f5b`）修复

现场：点击链接后 `[TRAP] #PF err=0x4 RIP=0x700fd3 CR2=0x0000000000001f5b`（TID 6 子线程），两次复现 RIP / CR2 完全一致。

- **根因（偏移可唯一反推）**：`CR2 = 0x1f5b = sizeof(JSString) 0x28 (40) + 0x1f33 (start = 7987)`。本仓库 QuickJS 在未定义 `NDEBUG` 时开启 `ENABLE_DUMPS`，`struct JSString` 末尾含 `list_head link`，故 `sizeof(JSString) = 40`，紧随其后的 `JSStringSlice{ JSString *parent; uint32_t start; }` 起点即 `+0x28`；`strv()` 的 SLICE 分支返回 `(char *)&slice->parent[1] + slice->start`，当 `parent == NULL` 时就等于 `0x28 + start`。`JS_ToCStringLen2()` 的字节扫描读 `src[0]` 即在 `0x1f5b` 触发用户态读缺页（`err=0x4`）；`0x1f33` 为奇数也印证来自 8-bit 父串。
- **QuickJS 字符串生命周期缺陷**：
  - `__JS_NewAtom()` 会把 SLICE / INDIRECT 字符串原地收养成 atom，而 `JS_FreeAtomStruct()` 只 `js_free_rt(p)`，既不释放也不解引用 slice 的 parent，也不释放 INDIRECT 的字节码缓冲；
  - `js_sub_string()` 允许对 INDIRECT（如 RegExp 字节码串）或 atom 建立 slice，此时 `strv()` 用 `&parent[1] + start` 会算到父串结构体 / 外部缓冲而不是字符串数据；
  - `strv()` / `js_free_string()` / `js_free_string0()` 对 `slice->parent == NULL` 与 NULL 串无保护（`js_free_string(NULL)` 会直接 `--JS_REF_COUNT(NULL)`）；
  - `JS_ConcatString2()` 会对非 NORMAL 串做原地追加（slice 块头后是 slice 结构而非字节）。
  - 触发场景与日志吻合：点击链接后 tab 线程载入新页面并增量执行页面脚本（DOM 绑定把 JS 值转 UTF-8 走 `JS_ToCStringLen2`），旧页面 JS realm 刚被 `tab_js_destroy` 销毁、堆块复用，一旦 slice 的 parent 引用丢失即以固定 CR2 崩溃。
- **修复（`apps/browser/third_party/quickjs/quickjs.c`）**：
  - `__JS_NewAtom()` 收养前把 SLICE / INDIRECT 字符串**扁平化为 `JS_STRING_KIND_NORMAL`**；`JS_FreeAtomStruct()` 安全释放 slice / INDIRECT 载荷；
  - `js_sub_string()` 仅当父串为 flat 且非 atom 的 NORMAL 串时才建 slice（嵌套 slice 仍一级重挂），否则走复制路径；
  - `strv()` / `js_free_string()` / `js_free_string0()` 补齐 NULL 与损坏 slice 兜底；`JS_ToCStringLen2()` / `JS_ToCStringLenUTF16()` 把 `parent == NULL` 的损坏 slice 视为空串，不再按 `str->len` 从 0 基址扫描；`JS_ConcatString2()` 原地追加仅限 NORMAL。
- **同一路径上复现并修复的第二个真实缺陷（DOM 生命周期）**：`apps/browser/js/dom_bindings.c` 中 `textContent = ""` / `innerHTML` / `DocumentFragment.replaceChildren` 会把旧子节点直接 **destroy 并作废 wrapper**，而 DOM 语义是**分离（detach）** —— JS 仍持有引用时必须可用（jQuery 的 `buildFragment` 正是先保存 `childNodes` 再清空容器、随后逐个 `appendChild`）；`Node.normalize()` 更是在 destroy 文本节点后**不作废 wrapper**（`wrapper->node` 悬垂 = UAF）。现全部改为 `lxb_dom_node_remove()` 分离并保留 wrapper（仅内部临时 fragment 仍 destroy）。在真实页面序列（`https://www.baidu.com/` 跳转页 → `http://www.baidu.com/` → 鼠标点击“新闻” → 执行 `news.baidu.com` 的 jQuery 1.8.3 + 400 KB 模块包等 13 个脚本）上，修复前稳定出现 `TypeError: Illegal invocation: Node called on a detached/destroyed node`，修复后该报错消失、整套脚本跑通。
- **`apps/browser/renderer/tab_thread.c`**：`tab_on_navigate()` 对 `nav->target` 判空并用括号明确 `||` / `&&` 优先级（原式 `||` 右侧会整体求值 `target[0]`，`target` 为 NULL 时直接崩溃）。
- **回归单测**：新增 `tests/browser/js/test_string_dom.c`（20 项断言，已加入 `tests/browser/js/run_all.sh` 默认用例列表），覆盖大 rope 在偏移 7987 处切片、嵌套 / 连续切片、slice 参与 `replace` / `split` / `JSON` / `RegExp` / 编码 / `upper` / `normalize`、slice 作属性键（触发 atom 收养）、Symbol 描述，以及 `textContent` / `innerHTML` / `replaceChildren` / `Node.normalize` 的 detach 语义与 jQuery `buildFragment` 序列。反向验证：把 `dom_bindings.c` 还原为 v26A451b 版本，该单测立即出现 5 项 FAIL。

---

### 五、“浏览”文件对话框打开后仅闪现一帧即消失

- **精确根因**：`sdk/libpxe/runtime_r3.c` 的 `pxe_win_wait_event()` 实现为 `do { rc = WIN_POLL_EV(..., block=1); } while (rc == 0);` —— 它**永不返回 0**，只在有事件（`rc > 0`）或出错（`rc < 0`）时返回（内核 `arch/x86_64/syscall.c` 同样仅 `rc > 0` 才拷事件）。而 `pxe_file_dialog_run()` 的模态循环写的是 `if (pxe_win_wait_event(st->win_id, &ev) != 0) break;`（全仓唯一一处误用，其余 7 处调用统一为 `rc < 0` 出错退出 / `rc == 0` 无事件继续 / `rc > 0` 才处理事件）。于是窗口创建后 WM 推送的**首个 `PXE_EV_REDRAW`** 一到（`rc = 1`）就 `break`：首帧已经 present 过（“闪一下”），随即 `pxe_win_destroy()` 并返回 0（“就没了”）。
- **叠加隐患**：`pxe_event_t ev` 未初始化（`rc == 0` 分支会读到栈垃圾，若恰为 `PXE_EV_CLOSE` / `PXE_KEY_ESC` 也会立即置 `done`）；模态窗是在父窗口 mouse-down 回调里创建的，开窗那次点击可能被转发进模态循环误触 OK / 取消；`initial_path` 不可列时 `cur_dir` 为空、路径栏与“上级”按钮失效。
- **修复（仅 `sdk/libpxe/file_dialog.c`，未改内核 WM 与 `wait_event` 语义）**：
  - 模态循环改为契约一致的三态：`rc < 0` 计数重试（`pxe_sleep_ms(10)`，连续 100 次失败才认为窗口已销毁并退出，绝不因一次瞬时错误拆窗）；`rc == 0` 或 `PXE_EV_NONE` 继续等待；`rc > 0` 正常处理，每轮 `memset(&ev, 0)`；
  - 窗口创建后先用 `pxe_win_poll_event()` 排空新窗已排队事件（≤64 条），丢弃初始 REDRAW 与来自开启点击的残留按压；
  - 新增“开窗点击隔离”：`MOUSE_UP` / 无左键的移动，或 150 ms 宽限到期后才置 `input_armed`，未 armed 前的 `PXE_EV_MOUSE_DOWN` 一律忽略；
  - 重绘同时接受 `ACTIVATE` / `STATE_CHANGE`；起始目录加载失败时回退系统盘根目录、再退首个已挂载盘符。
- **回归单测**：新增 `apps/cpanel/tests/test_file_dialog_host.c`（链接真实 `sdk/libpxe/file_dialog.c` + 假 libpxe 运行时，脚本化事件序列），6 项断言全部通过：3× `REDRAW` + `rc==0` 保持开窗直到真实 Cancel（`present=4, waits=15`）、5 次瞬时错误仍存活、开窗点击落 OK / Cancel 均被忽略、99 次连续失败才退出、起始目录不可列时回退根目录。反向验证：用 v26A451b 的 `file_dialog.c` 跑同一单测得到 5 项 FAIL（首项即 `created=1 destroyed=1 present=1 waits=1`，正好复现“闪一下就没”）。

---

### 六、CPU 检测把 13/14 代 ES 误判为 Core 2 Quad (Yorkfield-6M)

现场：`Family 6 / Model 7 / Stepping 0 / Ext.Family 6 / Ext.Model B7`、品牌串 `Genuine Intel(R) 0000`、4 核 / L2 2048 KB 的 13/14 代 Raptor Lake 工程样品，被 libcpuid 识别成 `Core 2 Quad (Yorkfield-6M)` / `45 nm`。

- **根因**：libcpuid 的 `score()` 只在字段相等时加分、**不匹配零惩罚**；`x86.model` 是基础 model 的低 4 位（Raptor Lake = 7），`x86.ext_model` 是完整 model（`0xB7 = 183`）。Yorkfield 行 `{6, 7, -1, -1, 23, 4, 2048, {"Core(TM)2 Quad Q8###",8}}` 的 `ext_model = 23 (0x17) ≠ 183`，却靠 family(2) + model(2) + ncores(2) + l2cache(1) 拿到 **7 分**；而 `ext_model` 正确命中的 Raptor Lake 行因品牌串 `Genuine Intel(R) 0000` 全不命中只得 family + model + ext_model = **6 分** → 7 > 6，跨代回退到 45 nm。表中又没有“无品牌通用微架构”回退行，Alder / Meteor / Arrow Lake 等 ES 同理。此外表数据还有两处死行：Yonah 6 行写了 `ext_family = 14`（Yonah 实为 6）；Arrow Lake-H/HX（`0xC5`）与 Arrow Lake-U（`0xB5`）共 8 行写了 `model = 6`，而 `0xC5` / `0xB5` 的低半字节是 **5**。
- **修复**：
  - `apps/cpuz/libcpuid/libcpuid_util.c` / `.h`：新增 `match_cpu_codename_ex(..., int strict_identity)`。严格模式下，行里显式写了 `family` / `model` / `ext_family` / `ext_model` 且与 CPU 不符即淘汰（跨代误判在结构上不再可能）；行带品牌 pattern 但品牌串不命中时扣掉其 brand 分数，避免无品牌 ES 靠 ncores / l2cache 巧合压过同 `ext_model` 的通用行。AMD / Centaur 仍走原非严格路径，识别逻辑零改动；
  - `apps/cpuz/libcpuid/recog_intel.c`：`cpudb_intel[]` 顶部新增 **62 条无品牌通用微架构行**（覆盖表中出现的全部 62 个 Family 6 `ext_model`：Penryn / Nehalem / Westmere / Sandy / Ivy / Haswell / Broadwell / Skylake / Kaby-Coffee / Comet / Ice / Tiger / Rocket / Alder / **Raptor Lake → Intel 7** / Sapphire / Emerald / Meteor / Granite / Arrow / Lunar / Atom 等）；修正 Yonah 6 行与 Arrow Lake-H/U 8 行共 **14 条死行**（`ext_family 14 → -1`、`model 6 → 5`）；`cpuid_identify_intel()` 改调 `match_cpu_codename_ex(cpudb_intel, COUNT_OF(cpudb_intel), data, 1)`；
  - `recog_amd.c` / `recog_centaur.c` 仅导出 `cpudb_*_count` 供主机单测使用；
  - `apps/cpuz/cpuz.c`：Topology 组标签列宽 58 → 70，修复 `Environment` 与 `VMware` 叠字（`EnvironmeVMware`）。
- **回归单测**：新增 `apps/cpuz/tests/test_cpuid_host.c`（42 项断言）：首条即截图同签名用例（F6 M7 S0 EF6 EM183 / 4 核 / L2 2048 / brand `Genuine Intel(R) 0000`）→ `Raptor Lake / Intel 7`；Alder / Meteor / Arrow Lake-S / Arrow Lake-H、Skylake / Coffee Lake / Rocket Lake / Penryn 等 ES 均落到各自微架构；25 款真实零售 CPU 结果不变；老 CPU 无回归（Q9450 → `Core 2 Quad (Yorkfield) / 45 nm`、Q6600 → `Kentsfield`、E8400 → `Wolfdale`、PIII 600 → `Katmai / 0.25 µm`、P4 2.40GHz → `Northwood / 0.13 µm`、J4125 / J1900 / Xeon Gold 6430）；AMD Ryzen 9 5950X 与 Zhaoxin KX-6000 走原路径结果不变。

---

### 七、版本号与发布要件

- `include/version.h`：`OS_BUILD` = `26A451c`、`OS_BUILD_DATE` = `2026-12-20 09:25:00 UTC`、`OS_FULL_STRING` = `Pixel Neko OS (Darwin 26A451c - Codename Snow Neko)`。
- `Makefile`：`PIXEL_NEKO_BUILD_SUFFIX` 由 `b` 提升为 `c`。（`make` 的 `version` 目标会用 `26A${PIXEL_NEKO_BUILD_NUMBER}${PIXEL_NEKO_BUILD_SUFFIX}` 重新生成 `include/version.h`；若不同步，CI 构建出的版本会退回 `26A451b`。）
- `boot/limine.conf` / `boot/limine-installed.conf` 的 `interface_branding`，以及 `apps/install/install.c` 中安装界面兜底版本串同步更新为 `26A451c`。
- 新增本发布说明 `docs/release-v26A451c.md`（GitHub Actions `publish` 阶段按 `docs/release-v${VERSION}.md` 自动创建 Pre-release 的说明文件）。

---

### 八、验证结果（合并后主工作区实跑）

| 检查项 | 命令 | 结果 |
| :--- | :--- | :--- |
| SVGA3D 驱动逻辑 | `gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Isdk/ddk/include -Idrivers/pdv/vmwgfx -Iscripts scripts/test_svga3d.c` | **通过**，`SVGA3D driver logic tests passed (2509 checks)`（v26A451b 为 1925） |
| NV43 驱动逻辑 | `gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Isdk/ddk/include scripts/test_nv43.c` | **通过**，`NV43 driver logic tests passed`（CI 的 ASan/UBSan 变体在本机 cygwin gcc 缺 `libasan`/`libubsan`，未能在本机执行） |
| 内核 A2–A6 主机逻辑 | `bash scripts/test_kernel_a2a6.sh` | **通过**，5/5（`test_kernel_abi`、`test_dns_parse`、`test_time_logic`、`test_mkpxe`、`test_vm_logic` 全 OK） |
| 许可证合规 | `python scripts/license_scan.py` | **通过**，`[result] OK: no GPL/LGPL/AGPL/MPL/SSPL/CC-BY-SA/EUPL issue detected` |
| 字体子集与哈希 | `python scripts/subset_fonts.py --check --strict-hash` | **通过**，`[check] OK: all font assets and OFL texts are present and loadable` |
| WPT 清单 | `python scripts/wpt_run.py --list` | **通过**，清单正常列出 |
| 浏览器 UI 外壳 | `gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -Iapps/browser/ui apps/browser/ui/test_ui.c …`（CI 同命令） | **通过**，`ALL UI SHELL TESTS PASSED` |
| 浏览器网络服务 | `make -C tests/browser run` | **通过**，6 组 0 失败（url 95 / cookie 393 / security 326 / storage 131 / cache 156 / backend 196 checks） |
| 渲染器与 tab 线程 | `CLEAN=1 bash scripts/tests/run_renderer_selftest.sh` | **通过**，`SELFTEST_RESULT pages=20 failures=0`、`INTERACTION_RESULT passed=44 failed=0`、`TAB_THREAD_SMOKE_OK` |
| JavaScript 平台 | `bash tests/browser/js/run_all.sh --clean` | **通过**，`test_smoke 15`、`test_quickjs 91`、`test_dom 271`、`test_event_loop 89`、`test_string_dom 20`，全部 0 失败 |
| 文件对话框回归 | `gcc -std=gnu11 -O1 -Wall -Wextra -Isdk/include apps/cpanel/tests/test_file_dialog_host.c sdk/libpxe/file_dialog.c` | **通过**，`test_file_dialog_host: all 6 checks passed` |
| CPU 检测回归 | `gcc -std=gnu11 -O1 -Wall -Wextra -Iapps/cpuz/libcpuid apps/cpuz/tests/test_cpuid_host.c apps/cpuz/libcpuid/*.c` | **通过**，`test_cpuid_host: all 42 checks passed` |
| 修改源码编译与告警 | gcc 16.2 / clang 23 以 Ring 0（`-march=core2 -mcmodel=kernel -mgeneral-regs-only -Wall -Wextra`）与 PXE（`--target=x86_64-unknown-elf -march=core2 -msse2`）同款选项 `-fsyntax-only` | **0 error**；修改行无新增告警（`random.c`、`vmwgfx.c` 的少量告警为 v26A451b 既有，`quickjs.c` 属于以 `-w` 编译的 third_party） |

> 说明：`scripts/tests/run_renderer_selftest.sh` 在本机复跑时，首次因 `build/renderer_host/obj` 中残留的旧对象（该构建脚本不做头文件依赖跟踪）出现渲染失败；以 `CLEAN=1` 全量重编后即 `pages=20 failures=0`。该失败与本次改动无关：`renderer_selftest.exe` 链接的目标文件不含任何本次修改的源文件（QuickJS / DOM 绑定均不在其编译列表内）。

---

**Pixel Neko OS** 由 **Virtual_Desktop** 创作并以 **MIT License** 发布；内置游戏及早期网络栈部分初始代码由 [TairitsuTeK](https://github.com/TairitsuTeK) 贡献。
